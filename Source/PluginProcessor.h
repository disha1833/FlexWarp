#pragma once

#include "dsp/WarpTypes.h"
#include "dsp/TransientDetector.h"
#include "dsp/AsymmetricWarpEngine.h"
#include "dsp/MetronomeClick.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace flexwarp {

struct ImmutableAudioClip {
    juce::AudioBuffer<float> buffer;
    double sampleRate = 44100.0;
    juce::String name;
    juce::String filePath;
    uint64_t versionId = 0;
};

class FlexWarpProcessor : public juce::AudioProcessor,
                          private juce::Thread,
                          private juce::AudioProcessorValueTreeState::Listener {
public:
    FlexWarpProcessor();
    ~FlexWarpProcessor() override;

    // AudioProcessor overrides
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    using AudioProcessor::processBlock;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "FlexWarp"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }

    // Report infinite tail (Vst::kInfiniteTail) so FL Studio Smart Disable never suspends
    // internal clip/click playback when the mixer track input is silent.
    double getTailLengthSeconds() const override { return std::numeric_limits<double>::infinity(); }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    const juce::String getProgramName(int) override { return "Default"; }
    void setCurrentProgram(int) override {}
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // APVTS access
    juce::AudioProcessorValueTreeState& getAPVTS() { return apvts; }
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    // Audio clip & Reference track API (call from UI thread)
    bool loadTargetFile(const juce::File& file);
    bool loadReferenceFile(const juce::File& file);
    bool loadTargetFromMemory(const juce::MemoryBlock& audioBytes, const juce::String& displayName);
    bool loadReferenceFromMemory(const juce::MemoryBlock& audioBytes, const juce::String& displayName);
    void clearReferenceTrack();

    void startRecording(bool alsoRecordSidechainRef);
    void stopRecording();
    bool isRecording() const noexcept { return recordingActive.load(std::memory_order_relaxed); }

    // Internal transport & audition controls
    void togglePlay();
    void stopTransport();
    void seekToSample(int64_t samplePos);
    void setLoopEnabled(bool enabled) noexcept { loopEnabled.store(enabled, std::memory_order_relaxed); }
    bool isLoopEnabled() const noexcept { return loopEnabled.load(std::memory_order_relaxed); }
    void setLoopRegion(int64_t startSample, int64_t endSample);
    std::pair<int64_t, int64_t> getLoopRegion() const;
    void setFollowHostTransport(bool follow) noexcept { followHost.store(follow, std::memory_order_relaxed); }
    bool isFollowingHostTransport() const noexcept { return followHost.load(std::memory_order_relaxed); }
    bool isPlaying() const noexcept {
        return internalPlaying.load(std::memory_order_relaxed)
            || (followHost.load(std::memory_order_relaxed) && hostPlaying.load(std::memory_order_relaxed));
    }
    int64_t getPlayheadSample() const noexcept { return playheadSample.load(std::memory_order_relaxed); }

    // BPM & Grid helpers
    double getEffectiveBpm() const noexcept;
    double getHostBpm() const noexcept { return lastHostBpm.load(std::memory_order_relaxed); }
    double getEstimatedBpm() const noexcept { return estimatedBpm.load(std::memory_order_relaxed); }
    float getTempoConfidence() const noexcept { return tempoConfidence.load(std::memory_order_relaxed); }
    void setManualBpm(double newBpm);
    void setBeatOneOffset(int64_t samplePos);
    int64_t getBeatOneOffset() const noexcept { return beatOneOffsetSample.load(std::memory_order_relaxed); }
    QuantizeSettings getQuantizeSettings() const;
    WarpSettings getWarpSettings() const;

    // Marker editing & quantization (thread-safe UI API)
    std::vector<TransientCandidate> getAllCandidates() const;
    std::vector<TransientCandidate> getVisibleCandidates() const;
    std::vector<WarpMarker> getWarpMarkers() const;

    int64_t addOrPromoteMarkerAtSource(int64_t sourceSample);
    void beginMarkerDrag();
    void moveMarkerTarget(int64_t markerId, int64_t newTargetSample);
    void endMarkerDrag();
    void removeMarker(int64_t markerId);
    void quantizeMarker(int64_t markerId);
    void quantizeAllVisibleTransients();
    void resetMarkersToSource();
    void clearAllMarkers();

    void undo();
    void redo();
    bool canUndo() const noexcept { return canUndoAtomic.load(std::memory_order_relaxed); }
    bool canRedo() const noexcept { return canRedoAtomic.load(std::memory_order_relaxed); }

    // Reference & Target snapshots for UI rendering
    std::shared_ptr<const ImmutableAudioClip> getTargetClipSnapshot() const;
    std::shared_ptr<const ImmutableAudioClip> getWarpedClipSnapshot() const;
    std::shared_ptr<const ImmutableAudioClip> getReferenceClipSnapshot() const;
    bool hasTargetClip() const noexcept { return hasTargetAtomic.load(std::memory_order_relaxed); }
    bool hasReferenceClip() const noexcept { return hasRefAtomic.load(std::memory_order_relaxed); }

    // Export / Drag-to-DAW
    bool exportQuantizedWav(const juce::File& targetFile) const;
    juce::File prepareDragToDawWav() const;

    // Lock-free telemetry for UI status bar (never acquires mutexes at 30fps!)
    float getCpuLoadPercent() const noexcept { return cpuLoadPercent.load(std::memory_order_relaxed); }
    int getVisibleCandidateCountFast() const noexcept { return cachedVisibleCount.load(std::memory_order_relaxed); }
    int getWarpMarkerCountFast() const noexcept { return cachedMarkerCount.load(std::memory_order_relaxed); }
    AsymmetricWarpEngine::RenderStats getLastRenderStats() const;
    bool isBackgroundBusy() const noexcept { return workerBusy.load(std::memory_order_relaxed); }
    uint64_t getUiChangeCounter() const noexcept { return uiChangeCounter.load(std::memory_order_relaxed); }
    double getCurrentSampleRateSafe() const noexcept { return currentSampleRate.load(std::memory_order_relaxed); }

private:
    struct RetiredClip {
        std::shared_ptr<const ImmutableAudioClip> clip;
        double retiredAtMs = 0.0;
    };

    struct KeepAliveTimer : public juce::Timer {
        FlexWarpProcessor& owner;
        explicit KeepAliveTimer(FlexWarpProcessor& p) : owner(p) {}
        void timerCallback() override { owner.keepAliveTickOnMessageThread(); }
    };

    void run() override; // Low-priority background analysis & segment rendering worker
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void sendHostWakePulse();
    void reapplyGridToAutoMarkers();
    void updateKeepAliveTimerState();
    void keepAliveTickOnMessageThread();

    std::shared_ptr<ImmutableAudioClip> readAndResampleFromReader(std::unique_ptr<juce::AudioFormatReader> reader,
                                                                  const juce::String& name,
                                                                  const juce::String& filePath,
                                                                  uint64_t verId) const;
    void installTargetClip(std::shared_ptr<ImmutableAudioClip> clip);
    void installReferenceClip(std::shared_ptr<ImmutableAudioClip> clip);
    void retireOldClipLocked(std::shared_ptr<const ImmutableAudioClip> oldClip);
    void sweepRetiredClips();

    void pushUndoSnapshotLocked();
    void updateAtomicCountsLocked();
    void scheduleAnalyzeAndRender(bool needsReanalysis, double delayMs = 0.0);
    void flushRecordingFifos();

    juce::AudioProcessorValueTreeState apvts;
    mutable juce::AudioFormatManager formatManager;

    // Audio thread snapshots protected by lightweight SpinLock (pointer copy only;
    // old clips are kept alive in retiredClips so the audio thread NEVER runs free())
    mutable juce::SpinLock clipSwapLock;
    std::shared_ptr<const ImmutableAudioClip> targetClip;
    std::shared_ptr<const ImmutableAudioClip> warpedClip;
    std::shared_ptr<const ImmutableAudioClip> referenceClip;
    std::vector<RetiredClip> retiredClips;

    // Mutable state for editor & background worker
    mutable std::mutex stateMutex;
    std::vector<TransientCandidate> allCandidates;
    std::vector<WarpMarker> warpMarkers;
    std::vector<std::vector<WarpMarker>> undoStack;
    std::vector<std::vector<WarpMarker>> redoStack;
    int64_t nextMarkerId = 1;
    AsymmetricWarpEngine::RenderStats lastRenderStats;

    // Background DSP worker
    TransientDetector transientDetector;
    AsymmetricWarpEngine warpEngine;
    std::atomic<bool> pendingAnalysis { false };
    std::atomic<bool> pendingRender { false };
    std::atomic<double> renderNotBeforeMs { 0.0 };
    std::atomic<bool> workerBusy { false };
    std::atomic<uint64_t> clipVersionCounter { 1 };
    std::atomic<uint64_t> uiChangeCounter { 1 };

    // Fast lock-free UI status atomics
    std::atomic<bool> hasTargetAtomic { false };
    std::atomic<bool> hasRefAtomic { false };
    std::atomic<bool> canUndoAtomic { false };
    std::atomic<bool> canRedoAtomic { false };
    std::atomic<int> cachedVisibleCount { 0 };
    std::atomic<int> cachedMarkerCount { 0 };

    // Transport, BPM, Metronome & Anti-Click smoothing
    MetronomeClick metronome;
    std::atomic<double> currentSampleRate { 44100.0 };
    std::atomic<double> lastHostBpm { 120.0 };
    std::atomic<double> estimatedBpm { 0.0 };
    std::atomic<float> tempoConfidence { 0.0f };
    std::atomic<int64_t> beatOneOffsetSample { 0 };
    std::atomic<int64_t> playheadSample { 0 };
    std::atomic<bool> internalPlaying { false };
    std::atomic<bool> hostPlaying { false };
    std::atomic<bool> followHost { false }; // Opt-in so FlexWarp's Play never fights FL's Playlist cursor!
    std::atomic<bool> loopEnabled { false };
    std::atomic<int64_t> loopStartSample { 0 };
    std::atomic<int64_t> loopEndSample { 0 };
    std::atomic<float> cpuLoadPercent { 0.0f };

    // FL Studio Smart Disable keep-alive (sends lightweight VST3 performEdit pulses on Message Thread while playing)
    std::shared_ptr<std::atomic<bool>> aliveFlag { std::make_shared<std::atomic<bool>>(true) };
    std::atomic<bool> wakeToggle { false };
    KeepAliveTimer keepAliveTimer { *this };

    // Audio-thread-only anti-click state
    float smoothPlayGain = 0.0f;
    uint64_t lastRenderedVersion = 0;
    float lastOutSample[2] = { 0.0f, 0.0f };
    int swapSmoothRemaining = 0;
    int swapSmoothTotal = 1;
    float swapStartSample[2] = { 0.0f, 0.0f };
    uint32_t keepAliveTick = 0;

    // Lock-free recording FIFOs (audio thread writes, background thread drains)
    static constexpr int kRecordFifoCapacity = 65536;
    std::atomic<bool> recordingActive { false };
    std::atomic<bool> recordingSidechain { false };
    juce::AbstractFifo targetRecFifo { kRecordFifoCapacity };
    juce::AudioBuffer<float> targetRecRing { 2, kRecordFifoCapacity };
    juce::AbstractFifo refRecFifo { kRecordFifoCapacity };
    juce::AudioBuffer<float> refRecRing { 2, kRecordFifoCapacity };

    std::vector<float> recAccumTargetL, recAccumTargetR;
    std::vector<float> recAccumRefL, recAccumRefR;
    bool recSidechainHadSignal = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FlexWarpProcessor)
};

} // namespace flexwarp
