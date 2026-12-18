#pragma once

#include "../PluginProcessor.h"
#include "FlexLookAndFeel.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace flexwarp {

/**
 * Interactive GarageBand Flex / Ableton Warp-style waveform canvas:
 *  - Clean two-card start screen before target audio is loaded:
 *      Slot 1: Audio to Quantize (drop or click to browse)
 *      Slot 2: Reference Track (Optional — drop, click, or just use Click)
 *      (Dropping 2 files at once loads both automatically!)
 *  - Musical bar / beat / grid ruler with draggable playhead & Beat 1 anchor
 *  - Reference Track display (Split Lane, Ghost Overlay, or slim optional drop strip)
 *  - Main warped waveform with stretch heat-tint (blue = lengthened, orange = shortened)
 *  - Confidence-filtered transient ticks & draggable Warp Markers
 */
class WaveformTimeline : public juce::Component,
                         public juce::FileDragAndDropTarget {
public:
    enum class ReferenceDisplayMode {
        SplitLane = 0,
        GhostOverlay = 1
    };

    explicit WaveformTimeline(FlexWarpProcessor& processor);

    // Callbacks wired by editor so clicking empty drop zones opens native file pickers
    std::function<void()> onRequestLoadTarget;
    std::function<void()> onRequestLoadReference;

    void setReferenceDisplayMode(ReferenceDisplayMode mode);
    ReferenceDisplayMode getReferenceDisplayMode() const noexcept { return refDisplayMode; }
    void setSnapToGrid(bool shouldSnap) noexcept { snapToGrid = shouldSnap; }
    bool isSnapToGrid() const noexcept { return snapToGrid; }
    void setShowRefDropHint(bool show) { showRefDropHint = show; repaint(); }
    void resetZoom();

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // FileDragAndDropTarget
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    static constexpr int kRulerHeight = 28;
    static constexpr int kMarkerHeaderH = 18;
    static constexpr int kRefHintHeight = 32;

    juce::Rectangle<int> getRulerBounds() const;
    juce::Rectangle<int> getRefLaneBounds() const;
    juce::Rectangle<int> getRefHintBounds() const;
    juce::Rectangle<int> getMainLaneBounds() const;

    // Start screen two-card geometry (used when no target audio is loaded yet)
    std::pair<juce::Rectangle<int>, juce::Rectangle<int>> getStartDropCardBounds() const;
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

    FlexWarpProcessor& processor;
    ReferenceDisplayMode refDisplayMode = ReferenceDisplayMode::SplitLane;
    bool snapToGrid = true;
    bool showRefDropHint = true;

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
    int hoveredStartCard = 0; // 0 = none, 1 = target card, 2 = ref card, 3 = ref hint bar
    double panAnchorViewStart = 0.0;
    float panAnchorMouseX = 0.0f;
    int64_t loopDragAnchorSample = 0;

    bool fileDragHovering = false;
    bool fileDragOverRef = false;
    int fileDragFileCount = 0;
};

} // namespace flexwarp
