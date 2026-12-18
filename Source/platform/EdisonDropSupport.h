#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>

namespace flexwarp {

/**
 * Windows-native OLE IDropTarget & Clipboard helper designed specifically
 * to work reliably with FL Studio's Edison ("Drag / copy sample / selection"
 * AND Ctrl+C -> Ctrl+V clipboard audio), as well as Windows Explorer / FL Browser.
 *
 * Fixes two known JUCE-on-Windows issues with FL Studio Edison:
 *  1. Uses QueryGetData() during DragEnter instead of calling GetData() prematurely
 *     (Edison uses delayed rendering for dragged samples).
 *  2. Respects the source's allowed *pdwEffect bitmask (DROPEFFECT_MOVE / COPY / LINK)
 *     instead of forcing DROPEFFECT_COPY (which causes OLE to abort with DragLeave).
 *  3. Supports CF_HDROP, CF_WAVE (raw WAV bytes in HGLOBAL), FileContents, and CF_UNICODETEXT.
 */
class EdisonDropSupport {
public:
    struct Callbacks {
        std::function<void(bool active, juce::Point<int> localPos, int fileCount)> onDragHover;
        std::function<void(const juce::StringArray& files, juce::Point<int> localPos)> onFilesDropped;
        std::function<void(const juce::MemoryBlock& wavBytes, const juce::String& name, juce::Point<int> localPos)> onWaveMemoryDropped;
    };

    EdisonDropSupport();
    ~EdisonDropSupport();

    void attachToComponent(juce::Component* targetComponent, Callbacks callbacks);
    void detach();

    // Read audio directly from Windows Clipboard (Edison Ctrl+C puts CF_WAVE or CF_HDROP on clipboard)
    static bool readAudioFromSystemClipboard(juce::File& outFile,
                                             juce::MemoryBlock& outWavBytes,
                                             juce::String& outName);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace flexwarp
