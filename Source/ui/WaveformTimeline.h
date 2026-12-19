#pragma once

#include "../PluginProcessor.h"
#include "FlexLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace flexwarp {

/**
 * High-performance GarageBand Flex / Ableton Warp-style waveform canvas:
 *  - Clean two-card start screen before target audio is loaded:
 *      Slot 1: Audio to Quantize (drag from Explorer / FL Browser / Edison, Ctrl+V, or click)
 *      Slot 2: Reference Track (Optional - drop, click, or just use Click)
 *  - Cached static bitmap layer (grid + stretch tints + single-Path waveforms + markers)
 *    so live playback only blits 1 cached image + 1 red playhead line (<0.1 ms/frame!)
 */
class WaveformTimeline : public juce::Component,
                         public juce::FileDragAndDropTarget {
public:
    enum class ReferenceDisplayMode {
        SplitLane = 0,
        GhostOverlay = 1
    };

    explicit WaveformTimeline(FlexWarpProcessor& processor);

    std::function<void()> onRequestLoadTarget;
    std::function<void()> onRequestLoadReference;
    std::function<void()> onRequestPasteEdison;

    void setReferenceDisplayMode(ReferenceDisplayMode mode);
    ReferenceDisplayMode getReferenceDisplayMode() const noexcept { return refDisplayMode; }
    void setSnapToGrid(bool shouldSnap) noexcept { snapToGrid = shouldSnap; }
    bool isSnapToGrid() const noexcept { return snapToGrid; }
    void setShowRefDropHint(bool show) { showRefDropHint = show; invalidateCache(); repaint(); }
    void invalidateCache() noexcept { cacheDirty = true; }
    void resetZoom();

    // External Windows OLE (Edison) drag-and-drop entry points
    void handleExternalDragHover(bool active, juce::Point<int> localPos, int fileCount);
    void handleExternalFilesDropped(const juce::StringArray& files, juce::Point<int> localPos);
    void handleExternalWaveMemoryDropped(const juce::MemoryBlock& wavBytes,
                                         const juce::String& name,
                                         juce::Point<int> localPos);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // FileDragAndDropTarget (Linux/macOS + JUCE fallback)
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    static constexpr int kRulerHeight = 28;
    static constexpr int kMarkerHeaderH = 18;
    static constexpr int kRefHintHeight = 32;

    struct CacheKey {
        int width = 0;
        int height = 0;
        uint64_t uiCounter = 0;
        int64_t viewStartQ = 0;
        int64_t viewLenQ = 0;
        int refMode = 0;
        bool bypass = false;
        int bpmQ = 0;
        int timeSig = 0;
        int grid = 0;
        int swingQ = 0;
        int sensQ = 0;
        int64_t beat1 = 0;
        bool showRefHint = true;
        bool loopOn = false;
        int64_t loopStart = 0;
        int64_t loopEnd = 0;
        int64_t activeHoverMarker = -1;
        int activeHoverCand = -1;
        int activeHoverCard = 0;

        bool operator==(const CacheKey& o) const noexcept {
            return width == o.width && height == o.height && uiCounter == o.uiCounter &&
                   viewStartQ == o.viewStartQ && viewLenQ == o.viewLenQ &&
                   refMode == o.refMode && bypass == o.bypass &&
                   bpmQ == o.bpmQ && timeSig == o.timeSig && grid == o.grid &&
                   swingQ == o.swingQ && sensQ == o.sensQ &&
                   beat1 == o.beat1 && showRefHint == o.showRefHint &&
                   loopOn == o.loopOn && loopStart == o.loopStart && loopEnd == o.loopEnd &&
                   activeHoverMarker == o.activeHoverMarker && activeHoverCand == o.activeHoverCand &&
                   activeHoverCard == o.activeHoverCard;
        }
    };

    CacheKey buildCurrentCacheKey() const;
    void rebuildStaticLayerCache(const CacheKey& key);

    juce::Rectangle<int> getRulerBounds() const;
    juce::Rectangle<int> getRefLaneBounds() const;
    juce::Rectangle<int> getRefHintBounds() const;
    juce::Rectangle<int> getMainLaneBounds() const;

    std::pair<juce::Rectangle<int>, juce::Rectangle<int>> getStartDropCardBounds() const;
    juce::Rectangle<int> getStartPasteButtonBounds() const;
    void drawStartDropScreen(juce::Graphics& g) const;

    int64_t getTimelineTotalSamples() const;
    double sampleToX(int64_t sample) const;
    int64_t xToSample(float x) const;
    int64_t mapSourceToWarpedSample(int64_t sourceSample, const std::vector<WarpMarker>& markers) const;
    int64_t mapWarpedToSourceSample(int64_t warpedSample, const std::vector<WarpMarker>& markers) const;

    void drawGridAndRuler(juce::Graphics& g, juce::Rectangle<int> ruler, juce::Rectangle<int> body);
    void drawWaveformBuffer(juce::Graphics& g,
                            const juce::AudioBuffer<float>& buf,
                            juce::Rectangle<int> area,
                            juce::Colour waveColour,
                            float alpha) const;
    void drawStretchHeatTints(juce::Graphics& g,
                              juce::Rectangle<int> mainArea,
                              const std::vector<WarpMarker>& markers) const;
    void drawTransientsAndMarkers(juce::Graphics& g,
                                  juce::Rectangle<int> mainArea,
                                  const std::vector<TransientCandidate>& visibleCands,
                                  const std::vector<WarpMarker>& markers) const;

    int64_t findHitMarkerId(float x, const std::vector<WarpMarker>& markers, float tolPx = 8.0f) const;
    int findHitCandidateIdx(float x,
                            const std::vector<TransientCandidate>& cands,
                            const std::vector<WarpMarker>& markers,
                            float tolPx = 7.0f) const;
    void showContextMenu(juce::Point<int> pos, int64_t clickedWarpedSample, int64_t hitMarkerId);
    bool isDropTargetReference(juce::Point<int> localPos) const;

    FlexWarpProcessor& processor;
    ReferenceDisplayMode refDisplayMode = ReferenceDisplayMode::SplitLane;
    bool snapToGrid = true;
    bool showRefDropHint = true;

    // Static layer bitmap cache (makes playback paint >100x faster on Windows Direct2D!)
    juce::Image staticLayerCache;
    CacheKey lastCacheKey;
    bool cacheDirty = true;

    // Viewport state in samples
    double viewStartSample = 0.0;
    double viewLengthSamples = 44100.0 * 8.0;
    bool autoFitPending = true;
    uint64_t lastTargetVersion = 0;

    // Interaction state
    enum class DragAction { None, Marker, RulerSeek, LoopSelect, Pan };
    DragAction dragAction = DragAction::None;
    int64_t draggedMarkerId = -1;
    int64_t hoveredMarkerId = -1;
    int hoveredCandidateIdx = -1;
    int hoveredStartCard = 0; // 0 = none, 1 = target card, 2 = ref card, 3 = ref hint bar, 4 = paste Edison button
    double panAnchorViewStart = 0.0;
    float panAnchorMouseX = 0.0f;
    int64_t loopDragAnchorSample = 0;

    bool fileDragHovering = false;
    bool fileDragOverRef = false;
    int fileDragFileCount = 0;
};

} // namespace flexwarp
