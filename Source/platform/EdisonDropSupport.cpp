#include "EdisonDropSupport.h"

#if JUCE_WINDOWS

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace flexwarp {

namespace {

bool isSupportedAudioExt(const juce::File& f) {
    const auto ext = f.getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac" || ext == ".mp3" || ext == ".ogg";
}

DWORD pickAllowedEffect(DWORD allowed) noexcept {
    if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
    if (allowed & DROPEFFECT_MOVE) return DROPEFFECT_MOVE;
    if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
    return DROPEFFECT_COPY;
}

bool extractFilesFromHDrop(HDROP hDrop, juce::StringArray& outFiles) {
    if (hDrop == nullptr)
        return false;
    const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
    if (count == 0)
        return false;

    for (UINT i = 0; i < count; ++i) {
        const UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
        if (len == 0)
            continue;
        std::vector<wchar_t> buf(len + 1, 0);
        if (DragQueryFileW(hDrop, i, buf.data(), len + 1) > 0) {
            juce::File f(juce::String(buf.data()));
            if (f.existsAsFile() && isSupportedAudioExt(f))
                outFiles.add(f.getFullPathName());
        }
    }
    return !outFiles.isEmpty();
}

bool extractWavFromHGlobal(HGLOBAL hGlobal, juce::MemoryBlock& outBytes) {
    if (hGlobal == nullptr)
        return false;
    const SIZE_T sz = GlobalSize(hGlobal);
    if (sz < 44)
        return false;
    const void* ptr = GlobalLock(hGlobal);
    if (ptr == nullptr)
        return false;
    outBytes.replaceAll(ptr, sz);
    GlobalUnlock(hGlobal);
    return true;
}

class FlexWarpOleDropTarget final : public IDropTarget {
public:
    FlexWarpOleDropTarget(HWND targetHwnd,
                          juce::Component* targetComp,
                          EdisonDropSupport::Callbacks cb)
        : hwnd(targetHwnd),
          component(targetComp),
          callbacks(std::move(cb)) {
        cfFileContents = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
        cfFileDescW    = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
    }

    void invalidate() noexcept {
        alive.store(false, std::memory_order_release);
        component = nullptr;
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppvObject = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const auto next = refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0)
            delete this;
        return static_cast<ULONG>(next);
    }

    // IDropTarget
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pDataObject, DWORD /*grfKeyState*/,
                                        POINTL pt, DWORD* pdwEffect) override {
        if (!alive.load(std::memory_order_acquire) || pDataObject == nullptr || pdwEffect == nullptr)
            return S_FALSE;

        hasAcceptableFormat = checkDataObjectHasAudio(pDataObject);
        cachedFileCount = probeFileCountSafe(pDataObject);

        if (!hasAcceptableFormat) {
            *pdwEffect = DROPEFFECT_NONE;
            return S_OK;
        }

        *pdwEffect = pickAllowedEffect(*pdwEffect);
        notifyHover(true, pt);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD /*grfKeyState*/, POINTL pt, DWORD* pdwEffect) override {
        if (!alive.load(std::memory_order_acquire) || pdwEffect == nullptr)
            return S_FALSE;

        if (!hasAcceptableFormat) {
            *pdwEffect = DROPEFFECT_NONE;
            return S_OK;
        }

        *pdwEffect = pickAllowedEffect(*pdwEffect);
        notifyHover(true, pt);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        hasAcceptableFormat = false;
        cachedFileCount = 0;
        notifyHover(false, { 0, 0 });
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObject, DWORD /*grfKeyState*/,
                                   POINTL pt, DWORD* pdwEffect) override {
        hasAcceptableFormat = false;
        cachedFileCount = 0;
        notifyHover(false, pt);

        if (!alive.load(std::memory_order_acquire) || pDataObject == nullptr || pdwEffect == nullptr)
            return S_FALSE;

        const auto localPos = screenToComponentLocal(pt);
        bool handled = false;

        // 1. Standard CF_HDROP (Windows Explorer, FL Studio Browser, AND FL Studio Edison drag button!)
        {
            FORMATETC fmt { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM med {};
            if (SUCCEEDED(pDataObject->GetData(&fmt, &med))) {
                if (med.tymed == TYMED_HGLOBAL && med.hGlobal != nullptr) {
                    if (auto* hDrop = static_cast<HDROP>(GlobalLock(med.hGlobal))) {
                        juce::StringArray files;
                        if (extractFilesFromHDrop(hDrop, files)) {
                            handled = true;
                            if (callbacks.onFilesDropped)
                                callbacks.onFilesDropped(files, localPos);
                        }
                        GlobalUnlock(med.hGlobal);
                    }
                }
                ReleaseStgMedium(&med);
            }
        }

        // 2. Raw CF_WAVE memory block (Edison audio data directly in memory)
        if (!handled) {
            FORMATETC fmt { CF_WAVE, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM med {};
            if (SUCCEEDED(pDataObject->GetData(&fmt, &med))) {
                if (med.tymed == TYMED_HGLOBAL && med.hGlobal != nullptr) {
                    juce::MemoryBlock wavBytes;
                    if (extractWavFromHGlobal(med.hGlobal, wavBytes)) {
                        handled = true;
                        if (callbacks.onWaveMemoryDropped)
                            callbacks.onWaveMemoryDropped(wavBytes, "Edison Audio", localPos);
                    }
                }
                ReleaseStgMedium(&med);
            }
        }

        // 3. Virtual FileContents (IStream or HGLOBAL)
        if (!handled && cfFileContents != 0) {
            FORMATETC fmt { cfFileContents, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM | TYMED_HGLOBAL };
            STGMEDIUM med {};
            if (SUCCEEDED(pDataObject->GetData(&fmt, &med))) {
                juce::MemoryBlock bytes;
                if (med.tymed == TYMED_HGLOBAL && med.hGlobal != nullptr) {
                    extractWavFromHGlobal(med.hGlobal, bytes);
                } else if (med.tymed == TYMED_ISTREAM && med.pstm != nullptr) {
                    char chunk[16384];
                    ULONG readBytes = 0;
                    while (SUCCEEDED(med.pstm->Read(chunk, sizeof(chunk), &readBytes)) && readBytes > 0)
                        bytes.append(chunk, readBytes);
                }
                ReleaseStgMedium(&med);
                if (bytes.getSize() >= 44) {
                    handled = true;
                    if (callbacks.onWaveMemoryDropped)
                        callbacks.onWaveMemoryDropped(bytes, "Edison Sample", localPos);
                }
            }
        }

        // 4. Plain Unicode file path text fallback
        if (!handled) {
            FORMATETC fmt { CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM med {};
            if (SUCCEEDED(pDataObject->GetData(&fmt, &med))) {
                if (med.tymed == TYMED_HGLOBAL && med.hGlobal != nullptr) {
                    if (const auto* wText = static_cast<const wchar_t*>(GlobalLock(med.hGlobal))) {
                        juce::File f(juce::String(wText).trim().unquoted());
                        if (f.existsAsFile() && isSupportedAudioExt(f)) {
                            handled = true;
                            if (callbacks.onFilesDropped)
                                callbacks.onFilesDropped({ f.getFullPathName() }, localPos);
                        }
                        GlobalUnlock(med.hGlobal);
                    }
                }
                ReleaseStgMedium(&med);
            }
        }

        *pdwEffect = handled ? pickAllowedEffect(*pdwEffect) : DROPEFFECT_NONE;
        return S_OK;
    }

private:
    bool checkDataObjectHasAudio(IDataObject* pDataObject) const {
        auto hasFmt = [&](CLIPFORMAT cf, DWORD tymed) {
            if (cf == 0) return false;
            FORMATETC f { cf, nullptr, DVASPECT_CONTENT, (cf == cfFileContents ? 0 : -1), tymed };
            return pDataObject->QueryGetData(&f) == S_OK;
        };
        return hasFmt(CF_HDROP, TYMED_HGLOBAL)
            || hasFmt(CF_WAVE, TYMED_HGLOBAL)
            || hasFmt(cfFileDescW, TYMED_HGLOBAL)
            || hasFmt(cfFileContents, TYMED_ISTREAM | TYMED_HGLOBAL)
            || hasFmt(CF_UNICODETEXT, TYMED_HGLOBAL);
    }

    int probeFileCountSafe(IDataObject*) const {
        // Never call GetData() during DragEnter: FL Studio Edison uses delayed rendering
        // and only materializes the dragged sample when Drop() is invoked.
        return 1;
    }

    juce::Point<int> screenToComponentLocal(POINTL pt) const {
        if (component == nullptr)
            return {};
        POINT p { pt.x, pt.y };
        if (hwnd != nullptr)
            ScreenToClient(hwnd, &p);
        float scale = 1.0f;
        if (const auto* disp = juce::Desktop::getInstance().getDisplays().getDisplayForPoint({ pt.x, pt.y }))
            scale = std::max(0.5f, static_cast<float>(disp->scale));
        const auto peerLocal = juce::Point<int>(static_cast<int>(std::lround(p.x / scale)),
                                                static_cast<int>(std::lround(p.y / scale)));
        if (auto* top = component->getTopLevelComponent())
            return component->getLocalPoint(top, peerLocal);
        return peerLocal;
    }

    void notifyHover(bool active, POINTL pt) const {
        if (callbacks.onDragHover)
            callbacks.onDragHover(active, screenToComponentLocal(pt), cachedFileCount);
    }

    std::atomic<long> refCount { 1 };
    std::atomic<bool> alive { true };
    HWND hwnd = nullptr;
    juce::Component* component = nullptr;
    EdisonDropSupport::Callbacks callbacks;
    CLIPFORMAT cfFileContents = 0;
    CLIPFORMAT cfFileDescW = 0;
    bool hasAcceptableFormat = false;
    int cachedFileCount = 0;
};

} // namespace

struct EdisonDropSupport::Impl {
    HWND attachedHwnd = nullptr;
    FlexWarpOleDropTarget* dropTarget = nullptr;

    void detach() {
        if (dropTarget != nullptr) {
            dropTarget->invalidate();
            if (attachedHwnd != nullptr && IsWindow(attachedHwnd))
                RevokeDragDrop(attachedHwnd);
            dropTarget->Release();
            dropTarget = nullptr;
        }
        attachedHwnd = nullptr;
    }
};

EdisonDropSupport::EdisonDropSupport() : impl(std::make_unique<Impl>()) {}
EdisonDropSupport::~EdisonDropSupport() { detach(); }

void EdisonDropSupport::attachToComponent(juce::Component* targetComponent, Callbacks callbacks) {
    if (targetComponent == nullptr)
        return;

    auto* peer = targetComponent->getPeer();
    if (peer == nullptr)
        return;

    HWND hwnd = static_cast<HWND>(peer->getNativeHandle());
    if (hwnd == nullptr || !IsWindow(hwnd))
        return;

    if (impl->attachedHwnd == hwnd && impl->dropTarget != nullptr)
        return;

    detach();

    // Replace JUCE's default FileDropTarget on this plugin HWND with our Edison-compatible IDropTarget
    RevokeDragDrop(hwnd);
    auto* target = new FlexWarpOleDropTarget(hwnd, targetComponent, std::move(callbacks));
    if (SUCCEEDED(RegisterDragDrop(hwnd, target))) {
        impl->attachedHwnd = hwnd;
        impl->dropTarget = target;
    } else {
        target->Release();
    }
}

void EdisonDropSupport::detach() {
    if (impl)
        impl->detach();
}

bool EdisonDropSupport::readAudioFromSystemClipboard(juce::File& outFile,
                                                     juce::MemoryBlock& outWavBytes,
                                                     juce::String& outName) {
    outFile = juce::File();
    outWavBytes.reset();
    outName.clear();

    if (!OpenClipboard(nullptr))
        return false;

    bool found = false;

    // 1. Edison Ctrl+C puts standard Windows CF_WAVE right on the clipboard!
    if (IsClipboardFormatAvailable(CF_WAVE)) {
        if (HANDLE hData = GetClipboardData(CF_WAVE)) {
            if (extractWavFromHGlobal(static_cast<HGLOBAL>(hData), outWavBytes)) {
                outName = "Edison Clipboard";
                found = true;
            }
        }
    }

    // 2. Copied audio file(s) from Explorer / FL Browser (CF_HDROP)
    if (!found && IsClipboardFormatAvailable(CF_HDROP)) {
        if (HANDLE hData = GetClipboardData(CF_HDROP)) {
            if (auto* hDrop = static_cast<HDROP>(GlobalLock(static_cast<HGLOBAL>(hData)))) {
                juce::StringArray files;
                if (extractFilesFromHDrop(hDrop, files) && !files.isEmpty()) {
                    outFile = juce::File(files[0]);
                    outName = outFile.getFileNameWithoutExtension();
                    found = true;
                }
                GlobalUnlock(static_cast<HGLOBAL>(hData));
            }
        }
    }

    // 3. File path string fallback
    if (!found && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto* wText = static_cast<const wchar_t*>(GlobalLock(static_cast<HGLOBAL>(hData)))) {
                juce::File f(juce::String(wText).trim().unquoted());
                if (f.existsAsFile() && isSupportedAudioExt(f)) {
                    outFile = f;
                    outName = f.getFileNameWithoutExtension();
                    found = true;
                }
                GlobalUnlock(static_cast<HGLOBAL>(hData));
            }
        }
    }

    CloseClipboard();
    return found;
}

} // namespace flexwarp

#else

namespace flexwarp {

struct EdisonDropSupport::Impl {};

EdisonDropSupport::EdisonDropSupport() : impl(std::make_unique<Impl>()) {}
EdisonDropSupport::~EdisonDropSupport() = default;
void EdisonDropSupport::attachToComponent(juce::Component*, Callbacks) {}
void EdisonDropSupport::detach() {}

bool EdisonDropSupport::readAudioFromSystemClipboard(juce::File& outFile,
                                                     juce::MemoryBlock& outWavBytes,
                                                     juce::String& outName) {
    outFile = juce::File();
    outWavBytes.reset();
    outName.clear();
    const auto clipText = juce::SystemClipboard::getTextFromClipboard().trim().unquoted();
    juce::File f(clipText);
    if (f.existsAsFile()) {
        outFile = f;
        outName = f.getFileNameWithoutExtension();
        return true;
    }
    return false;
}

} // namespace flexwarp

#endif
