#pragma once

#include "dsp/WarpTypes.h"
#include "dsp/TransientDetector.h"
#include "dsp/AsymmetricWarpEngine.h"
#include "dsp/MetronomeClick.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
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
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // APVTS access
    juce::AudioProcessorValueTreeState& getAPVTS() { return apvts; }
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    // Audio clip & Reference track API (call from UI thread)
    bool loadTargetFile(const juce::File& file);
    bool loadReferenceFile(const juce::File& file);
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
    bool isPlaying() const noexcept { return internalPlaying.load(std::memory_order_relaxed) || hostPlaying.load(std::memory_order_relaxed); }
    int64_t getPlayheadSample() const noexcept { return playheadSample.load(std::memory_order_relaxed); }

    // BPM & Grid helpers
    double getEffectiveBpm() const noexcept;
    double getHostBpm() const noexcept { return lastHostBpm.load(std::memory_order_relaxed); }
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
    void removeMarker(int64_t markerId);
    void quantizeMarker(int64_t markerId);
    void quantizeAllVisibleTransients();
    void resetMarkersToSource();
    void clearAllMarkers();

    void undo();
    void redo();
    bool canUndo() const;
    bool canRedo() const;

    // Reference & Target snapshots for UI rendering
    std::shared_ptr<const ImmutableAudioClip> getTargetClipSnapshot() const;
    std::shared_ptr<const ImmutableAudioClip> getWarpedClipSnapshot() const;
    std::shared_ptr<const ImmutableAudioClip> getReferenceClipSnapshot() const;

    // Export / Drag-to-DAW
    bool exportQuantizedWav(const juce::File& targetFile) const;
    juce::File prepareDragToDawWav() const;

    // Live diagnostics for UI status bar
    float getCpuLoadPercent() const noexcept { return cpuLoadPercent.load(std::memory_order_relaxed); }
    AsymmetricWarpEngine::RenderStats getLastRenderStats() const;
    bool isBackgroundBusy() const noexcept { return workerBusy.load(std::memory_order_relaxed); }
    uint64_t getUiChangeCounter() const noexcept { return uiChangeCounter.load(std::memory_order_relaxed); }
    double getCurrentSampleRateSafe() const noexcept { return currentSampleRate.load(std::memory_order_relaxed); }

private:
    void run() override; // Background analysis & segment rendering worker
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    std::shared_ptr<ImmutableAudioClip> readAndResampleFile(const juce::File& file, uint64_t verId) const;
    void pushUndoSnapshotLocked();
    void scheduleAnalyzeAndRender(bool needsReanalysis);
    void flushRecordingFifos();

    juce::AudioProcessorValueTreeState apvts;
    mutable juce::AudioFormatManager formatManager;

    // Audio thread snapshots protected by lightweight SpinLock (pointer copy only)
    mutable juce::SpinLock clipSwapLock;
    std::shared_ptr<const ImmutableAudioClip> targetClip;
    std::shared_ptr<const ImmutableAudioClip> warpedClip;
    std::shared_ptr<const ImmutableAudioClip> referenceClip;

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
    std::atomic<bool> workerBusy { false };
    std::atomic<uint64_t> clipVersionCounter { 1 };
    std::atomic<uint64_t> uiChangeCounter { 1 };

    // Transport, BPM & Metronome
    MetronomeClick metronome;
    std::atomic<double> currentSampleRate { 44100.0 };
    std::atomic<double> lastHostBpm { 120.0 };
    std::atomic<int64_t> beatOneOffsetSample { 0 };
    std::atomic<int64_t> playheadSample { 0 };
    std::atomic<bool> internalPlaying { false };
    std::atomic<bool> hostPlaying { false };
    std::atomic<bool> followHost { true };
    std::atomic<bool> loopEnabled { false };
    std::atomic<int64_t> loopStartSample { 0 };
    std::atomic<int64_t> loopEndSample { 0 };
    std::atomic<float> cpuLoadPercent { 0.0f };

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
