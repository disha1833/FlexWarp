#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>
#include <cmath>

namespace flexwarp {

namespace {
constexpr int kMaxUndoHistory = 64;

inline float softLimitCeiling(float x) noexcept {
    const float ax = std::abs(x);
    // Transparent below -0.2 dBFS so hot recordings are never coloured; only catches stray overs.
    if (ax <= 0.977f)
        return x;
    const float excess = ax - 0.977f;
    const float limited = 0.977f + 0.022f * std::tanh(excess * 45.0f);
    return (x >= 0.0f) ? limited : -limited;
}
} // namespace

FlexWarpProcessor::FlexWarpProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                         .withInput("Reference In (Sidechain)", juce::AudioChannelSet::stereo(), false)),
      juce::Thread("FlexWarpWorker"),
      apvts(*this, nullptr, "PARAMETERS", createParameterLayout()) {

    formatManager.registerBasicFormats();

    apvts.addParameterListener("detectionMode", this);
    apvts.addParameterListener("sensitivity", this);
    apvts.addParameterListener("shortenBlend", this);
    apvts.addParameterListener("preserveAttack", this);
    apvts.addParameterListener("timeSignature", this);
    apvts.addParameterListener("detectTempo", this);
    apvts.addParameterListener("humanize", this);

    // Run offline analysis & segment warping at low priority so FL Studio's audio thread is never starved
    startThread(juce::Thread::Priority::low);
}

FlexWarpProcessor::~FlexWarpProcessor() {
    aliveFlag->store(false, std::memory_order_release);
    keepAliveTimer.stopTimer();
    apvts.removeParameterListener("detectionMode", this);
    apvts.removeParameterListener("sensitivity", this);
    apvts.removeParameterListener("shortenBlend", this);
    apvts.removeParameterListener("preserveAttack", this);
    apvts.removeParameterListener("timeSignature", this);
    apvts.removeParameterListener("detectTempo", this);
    apvts.removeParameterListener("humanize", this);
    signalThreadShouldExit();
    notify();
    stopThread(4000);
}

juce::AudioProcessorValueTreeState::ParameterLayout FlexWarpProcessor::createParameterLayout() {
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("bpm", 1), "Manual BPM",
        juce::NormalisableRange<float>(30.0f, 300.0f, 0.05f), 120.0f));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("syncToHost", 1), "Sync to DAW BPM", false));

    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID("timeSignature", 1), "Time Signature",
        juce::StringArray { "4/4", "3/4", "6/8", "2/4", "5/4", "7/8", "12/8" }, 0));

    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID("gridDivision", 1), "Grid",
        juce::StringArray { "1/4", "1/8", "1/16", "1/32", "1/8T", "1/16T" }, 2));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("detectTempo", 1), "Detect BPM", true));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("humanize", 1), "Humanize",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.0f));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("swing", 1), "Swing",
        juce::NormalisableRange<float>(0.0f, 0.66f, 0.01f), 0.0f));

    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID("detectionMode", 1), "Detection Mode",
        juce::StringArray { "Guitar / Poly", "Drums", "Monophonic" }, 0));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sensitivity", 1), "Sensitivity",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.55f));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("shortenBlend", 1), "Shorten Blend",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.55f));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("preserveAttack", 1), "Protect Attack", true));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("clickEnabled", 1), "Click", false));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("clickVolume", 1), "Click Vol",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.65f));

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("refVolume", 1), "Ref Vol",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.70f));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("refMuted", 1), "Ref Mute", false));

    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("bypassWarp", 1), "Original A/B", false));

    // Automatable keep-alive parameter pulsed while internal transport/recording is active
    // so hosts with aggressive Smart Disable (like FL Studio Fruity Wrapper) never suspend playback.
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("transportWake", 1), "Transport Keep-Alive",
        juce::NormalisableRange<float>(0.0f, 1.0f, 0.001f), 0.25f));

    return { params.begin(), params.end() };
}

void FlexWarpProcessor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/) {
    currentSampleRate.store(std::max(8000.0, sampleRate), std::memory_order_relaxed);
    metronome.prepare(sampleRate);
    smoothPlayGain = 0.0f;
    swapSmoothRemaining = 0;
    lastOutSample[0] = lastOutSample[1] = 0.0f;
    targetRecRing.clear();
    refRecRing.clear();
    targetRecFifo.reset();
    refRecFifo.reset();
}

void FlexWarpProcessor::releaseResources() {}

bool FlexWarpProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto mainOut = layouts.getMainOutputChannelSet();
    const auto mainIn  = layouts.getMainInputChannelSet();
    if (mainOut != juce::AudioChannelSet::mono() && mainOut != juce::AudioChannelSet::stereo())
        return false;
    if (mainIn != mainOut)
        return false;

    if (layouts.inputBuses.size() > 1) {
        const auto sc = layouts.getChannelSet(true, 1);
        if (!sc.isDisabled() && sc != juce::AudioChannelSet::mono() && sc != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

void FlexWarpProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    juce::ScopedNoDenormals noDenormals;
    const double blockStartMs = juce::Time::getMillisecondCounterHiRes();

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const auto mainInBus  = getBusBuffer(buffer, true, 0);
    auto mainOutBus       = getBusBuffer(buffer, false, 0);
    const bool hasSidechain = (getBusCount(true) > 1 && getBus(true, 1)->isEnabled());
    const auto scBus = hasSidechain ? getBusBuffer(buffer, true, 1) : juce::AudioBuffer<float>();

    const int outCh = mainOutBus.getNumChannels();
    const double sr = currentSampleRate.load(std::memory_order_relaxed);

    // 1. Capture live audio into lock-free ring buffers if recording
    if (recordingActive.load(std::memory_order_relaxed)) {
        const auto scope = targetRecFifo.write(numSamples);
        auto copyIntoRing = [](juce::AudioBuffer<float>& ring, int ringStart, int count,
                               const juce::AudioBuffer<float>& src, int srcStart) {
            const int srcCh = src.getNumChannels();
            for (int c = 0; c < 2; ++c) {
                const int useCh = std::min(c, std::max(0, srcCh - 1));
                if (srcCh > 0)
                    ring.copyFrom(c, ringStart, src, useCh, srcStart, count);
                else
                    ring.clear(c, ringStart, count);
            }
        };
        if (scope.blockSize1 > 0)
            copyIntoRing(targetRecRing, scope.startIndex1, scope.blockSize1, mainInBus, 0);
        if (scope.blockSize2 > 0)
            copyIntoRing(targetRecRing, scope.startIndex2, scope.blockSize2, mainInBus, scope.blockSize1);

        if (recordingSidechain.load(std::memory_order_relaxed) && hasSidechain && scBus.getNumChannels() > 0) {
            const auto scScope = refRecFifo.write(numSamples);
            if (scScope.blockSize1 > 0)
                copyIntoRing(refRecRing, scScope.startIndex1, scScope.blockSize1, scBus, 0);
            if (scScope.blockSize2 > 0)
                copyIntoRing(refRecRing, scScope.startIndex2, scScope.blockSize2, scBus, scScope.blockSize1);
        }
    }

    // 2. Read DAW PlayHead info (BPM & host transport)
    bool dawIsPlaying = false;
    int64_t dawSamplePos = -1;
    if (auto* ph = getPlayHead()) {
        if (auto posInfo = ph->getPosition()) {
            if (auto hostBpm = posInfo->getBpm()) {
                if (*hostBpm >= 20.0 && *hostBpm <= 400.0)
                    lastHostBpm.store(*hostBpm, std::memory_order_relaxed);
            }
            dawIsPlaying = posInfo->getIsPlaying();
            if (auto ts = posInfo->getTimeInSamples())
                dawSamplePos = *ts;
        }
    }
    hostPlaying.store(dawIsPlaying, std::memory_order_relaxed);

    // 3. Grab immutable clip pointers safely.
    //    Because old clips are retained in `retiredClips` by the background worker for >= 500 ms,
    //    these local shared_ptrs NEVER drop the refcount to 0 on the real-time audio thread!
    std::shared_ptr<const ImmutableAudioClip> activeClip;
    std::shared_ptr<const ImmutableAudioClip> refClip;
    const bool bypass = apvts.getRawParameterValue("bypassWarp")->load() > 0.5f;
    {
        const juce::SpinLock::ScopedLockType sl(clipSwapLock);
        activeClip = bypass ? targetClip : (warpedClip ? warpedClip : targetClip);
        refClip = referenceClip;
    }

    const bool useDawPlay = dawIsPlaying && followHost.load(std::memory_order_relaxed);
    const bool useIntPlay = internalPlaying.load(std::memory_order_relaxed);
    const bool shouldPlay = useDawPlay || useIntPlay;

    const bool clickOn   = apvts.getRawParameterValue("clickEnabled")->load() > 0.5f;
    const float clickVol = apvts.getRawParameterValue("clickVolume")->load();
    const bool refMuted  = apvts.getRawParameterValue("refMuted")->load() > 0.5f;
    const float refVol   = refMuted ? 0.0f : apvts.getRawParameterValue("refVolume")->load();
    const double effBpm  = getEffectiveBpm();
    const int64_t beat1  = beatOneOffsetSample.load(std::memory_order_relaxed);
    const auto tsSpec    = getTimeSigSpec(static_cast<TimeSignature>(
        static_cast<int>(apvts.getRawParameterValue("timeSignature")->load())));

    // Smooth 5 ms gain ramp step for click-free play/pause/stop transitions
    const float rampStep = 1.0f / std::max(16.0f, static_cast<float>(0.005 * sr));

    // If a newly rendered warped clip swapped in mid-playback, trigger a 6 ms anti-click blend
    if (activeClip && activeClip->versionId != lastRenderedVersion) {
        if (lastRenderedVersion != 0 && smoothPlayGain > 0.01f) {
            swapSmoothTotal = std::max(32, static_cast<int>(0.006 * sr));
            swapSmoothRemaining = swapSmoothTotal;
            swapStartSample[0] = lastOutSample[0];
            swapStartSample[1] = lastOutSample[1];
        }
        lastRenderedVersion = activeClip->versionId;
    }

    if (activeClip != nullptr && !recordingActive.load(std::memory_order_relaxed)) {
        mainOutBus.clear();

        if (shouldPlay || smoothPlayGain > 1e-4f) {
            int64_t cursor = (useDawPlay && dawSamplePos >= 0)
                                 ? dawSamplePos
                                 : playheadSample.load(std::memory_order_relaxed);

            const int64_t clipLen = activeClip->buffer.getNumSamples();
            const int clipCh = activeClip->buffer.getNumChannels();
            const float* clipPtr0 = clipCh > 0 ? activeClip->buffer.getReadPointer(0) : nullptr;
            const float* clipPtr1 = clipCh > 1 ? activeClip->buffer.getReadPointer(1) : clipPtr0;

            const int64_t refLen = refClip ? refClip->buffer.getNumSamples() : 0;
            const int refCh = refClip ? refClip->buffer.getNumChannels() : 0;
            const float* refPtr0 = (refVol > 0.0001f && refCh > 0) ? refClip->buffer.getReadPointer(0) : nullptr;
            const float* refPtr1 = (refVol > 0.0001f && refCh > 1) ? refClip->buffer.getReadPointer(1) : refPtr0;

            const bool doLoop = loopEnabled.load(std::memory_order_relaxed) && !useDawPlay;
            const int64_t lStart = loopStartSample.load(std::memory_order_relaxed);
            const int64_t lEnd   = loopEndSample.load(std::memory_order_relaxed);
            const bool validLoop = doLoop && (lEnd > lStart + 64);

            float* out0 = outCh > 0 ? mainOutBus.getWritePointer(0) : nullptr;
            float* out1 = outCh > 1 ? mainOutBus.getWritePointer(1) : nullptr;
            const int64_t maxEnd = std::max(clipLen, refLen);

            for (int i = 0; i < numSamples; ++i) {
                if (shouldPlay)
                    smoothPlayGain = std::min(1.0f, smoothPlayGain + rampStep);
                else
                    smoothPlayGain = std::max(0.0f, smoothPlayGain - rampStep);

                if (smoothPlayGain <= 1e-5f && !shouldPlay)
                    break;

                if (validLoop && cursor >= lEnd) {
                    cursor = lStart;
                    metronome.reset();
                }

                const float clickSample = shouldPlay
                                              ? metronome.processSample(cursor, effBpm, beat1, tsSpec.numerator,
                                                                        clickOn, clickVol, tsSpec.beatUnitInQuarters)
                                              : 0.0f;

                float s0 = clickSample;
                float s1 = clickSample;

                if (cursor >= 0 && cursor < clipLen && clipPtr0 != nullptr) {
                    s0 += clipPtr0[cursor];
                    s1 += clipPtr1[cursor];
                }
                if (cursor >= 0 && cursor < refLen && refPtr0 != nullptr) {
                    s0 += refVol * refPtr0[cursor];
                    s1 += refVol * refPtr1[cursor];
                }

                s0 *= smoothPlayGain;
                s1 *= smoothPlayGain;

                if (swapSmoothRemaining > 0) {
                    const float t = 1.0f - static_cast<float>(swapSmoothRemaining) / static_cast<float>(swapSmoothTotal);
                    s0 = swapStartSample[0] * (1.0f - t) + s0 * t;
                    s1 = swapStartSample[1] * (1.0f - t) + s1 * t;
                    --swapSmoothRemaining;
                }

                // Inaudible -140 dBFS keep-alive pulse while actively playing so FL Studio's
                // Smart Disable never suspends playback during quiet rests in guitar tracks.
                const float keepAlive = ((++keepAliveTick & 1u) != 0u) ? 1e-7f : -1e-7f;
                s0 = softLimitCeiling(s0) + keepAlive;
                s1 = softLimitCeiling(s1) + keepAlive;

                if (out0 != nullptr) out0[i] = s0;
                if (out1 != nullptr) out1[i] = s1;
                lastOutSample[0] = s0;
                lastOutSample[1] = s1;

                if (shouldPlay) {
                    ++cursor;
                    if (!useDawPlay && !validLoop && cursor >= maxEnd) {
                        internalPlaying.store(false, std::memory_order_relaxed);
                        cursor = 0;
                        break;
                    }
                }
            }

            playheadSample.store(cursor, std::memory_order_relaxed);
        } else {
            metronome.reset();
            lastOutSample[0] = lastOutSample[1] = 0.0f;
        }
    } else if (clickOn && shouldPlay) {
        int64_t cursor = (useDawPlay && dawSamplePos >= 0) ? dawSamplePos : playheadSample.load(std::memory_order_relaxed);
        float* out0 = outCh > 0 ? mainOutBus.getWritePointer(0) : nullptr;
        float* out1 = outCh > 1 ? mainOutBus.getWritePointer(1) : nullptr;
        for (int i = 0; i < numSamples; ++i) {
            const float clickSample = metronome.processSample(cursor, effBpm, beat1, tsSpec.numerator,
                                                              true, clickVol, tsSpec.beatUnitInQuarters);
            if (out0 != nullptr) out0[i] = softLimitCeiling(out0[i] + clickSample);
            if (out1 != nullptr) out1[i] = softLimitCeiling(out1[i] + clickSample);
            ++cursor;
        }
        playheadSample.store(cursor, std::memory_order_relaxed);
    }

    // 4. Rolling CPU load telemetry
    const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - blockStartMs;
    const double budgetMs = (static_cast<double>(numSamples) / std::max(8000.0, sr)) * 1000.0;
    const float instantPct = static_cast<float>(std::clamp((elapsedMs / std::max(0.01, budgetMs)) * 100.0, 0.0, 100.0));
    const float prevPct = cpuLoadPercent.load(std::memory_order_relaxed);
    cpuLoadPercent.store(prevPct * 0.92f + instantPct * 0.08f, std::memory_order_relaxed);
}

void FlexWarpProcessor::retireOldClipLocked(std::shared_ptr<const ImmutableAudioClip> oldClip) {
    if (oldClip != nullptr)
        retiredClips.push_back({ std::move(oldClip), juce::Time::getMillisecondCounterHiRes() });
}

void FlexWarpProcessor::sweepRetiredClips() {
    const double now = juce::Time::getMillisecondCounterHiRes();
    std::vector<std::shared_ptr<const ImmutableAudioClip>> toFreeOutsideLock;
    {
        const juce::SpinLock::ScopedLockType sl(clipSwapLock);
        auto it = retiredClips.begin();
        while (it != retiredClips.end()) {
            if ((now - it->retiredAtMs) > 600.0 && it->clip.use_count() == 1) {
                toFreeOutsideLock.push_back(std::move(it->clip));
                it = retiredClips.erase(it);
            } else {
                ++it;
            }
        }
    }
    // `toFreeOutsideLock` destroys old multi-MB buffers safely here on the background thread!
}

std::shared_ptr<ImmutableAudioClip> FlexWarpProcessor::readAndResampleFromReader(
    std::unique_ptr<juce::AudioFormatReader> reader,
    const juce::String& name,
    const juce::String& filePath,
    uint64_t verId) const {

    if (!reader || reader->lengthInSamples <= 0)
        return nullptr;

    const int srcCh = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    const int srcLen = static_cast<int>(std::min<int64_t>(reader->lengthInSamples, 44100LL * 60LL * 15LL));
    juce::AudioBuffer<float> rawBuf(srcCh, srcLen);
    reader->read(&rawBuf, 0, srcLen, 0, true, srcCh > 1);

    const double targetSr = currentSampleRate.load(std::memory_order_relaxed);
    const double srcSr = reader->sampleRate > 0.0 ? reader->sampleRate : targetSr;

    auto clip = std::make_shared<ImmutableAudioClip>();
    clip->name = name.isEmpty() ? "Audio Clip" : name;
    clip->filePath = filePath;
    clip->sampleRate = targetSr;
    clip->versionId = verId;

    if (std::abs(srcSr - targetSr) < 1.0) {
        clip->buffer = std::move(rawBuf);
    } else {
        const double ratio = srcSr / targetSr;
        const int dstLen = std::max(1, static_cast<int>(std::llround(static_cast<double>(srcLen) / ratio)));
        clip->buffer.setSize(srcCh, dstLen);
        for (int c = 0; c < srcCh; ++c) {
            juce::LagrangeInterpolator interp;
            interp.reset();
            interp.process(ratio, rawBuf.getReadPointer(c), clip->buffer.getWritePointer(c), dstLen);
        }
    }
    return clip;
}

void FlexWarpProcessor::installTargetClip(std::shared_ptr<ImmutableAudioClip> clip) {
    {
        const juce::SpinLock::ScopedLockType sl(clipSwapLock);
        retireOldClipLocked(std::move(targetClip));
        retireOldClipLocked(std::move(warpedClip));
        targetClip = clip;
        warpedClip = clip;
    }
    {
        std::lock_guard<std::mutex> lg(stateMutex);
        warpMarkers.clear();
        allCandidates.clear();
        undoStack.clear();
        redoStack.clear();
        updateAtomicCountsLocked();
    }

    hasTargetAtomic.store(true, std::memory_order_relaxed);
    estimatedBpm.store(0.0, std::memory_order_relaxed);
    tempoConfidence.store(0.0f, std::memory_order_relaxed);
    playheadSample.store(0, std::memory_order_relaxed);
    beatOneOffsetSample.store(0, std::memory_order_relaxed);
    loopStartSample.store(0, std::memory_order_relaxed);
    loopEndSample.store(clip->buffer.getNumSamples(), std::memory_order_relaxed);

    scheduleAnalyzeAndRender(true, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::installReferenceClip(std::shared_ptr<ImmutableAudioClip> clip) {
    {
        const juce::SpinLock::ScopedLockType sl(clipSwapLock);
        retireOldClipLocked(std::move(referenceClip));
        referenceClip = std::move(clip);
    }
    hasRefAtomic.store(true, std::memory_order_relaxed);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    notify();
}

bool FlexWarpProcessor::loadTargetFile(const juce::File& file) {
    const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    auto clip = readAndResampleFromReader(std::move(reader), file.getFileNameWithoutExtension(), file.getFullPathName(), verId);
    if (!clip)
        return false;

    installTargetClip(std::move(clip));
    return true;
}

bool FlexWarpProcessor::loadReferenceFile(const juce::File& file) {
    const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    auto clip = readAndResampleFromReader(std::move(reader), file.getFileNameWithoutExtension(), file.getFullPathName(), verId);
    if (!clip)
        return false;

    installReferenceClip(std::move(clip));
    return true;
}

bool FlexWarpProcessor::loadTargetFromMemory(const juce::MemoryBlock& audioBytes, const juce::String& displayName) {
    if (audioBytes.getSize() < 44)
        return false;
    auto stream = std::make_unique<juce::MemoryInputStream>(audioBytes, true);
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(std::move(stream)));
    const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
    auto clip = readAndResampleFromReader(std::move(reader), displayName, {}, verId);
    if (!clip)
        return false;

    installTargetClip(std::move(clip));
    return true;
}

bool FlexWarpProcessor::loadReferenceFromMemory(const juce::MemoryBlock& audioBytes, const juce::String& displayName) {
    if (audioBytes.getSize() < 44)
        return false;
    auto stream = std::make_unique<juce::MemoryInputStream>(audioBytes, true);
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(std::move(stream)));
    const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
    auto clip = readAndResampleFromReader(std::move(reader), displayName, {}, verId);
    if (!clip)
        return false;

    installReferenceClip(std::move(clip));
    return true;
}

void FlexWarpProcessor::clearReferenceTrack() {
    {
        const juce::SpinLock::ScopedLockType sl(clipSwapLock);
        retireOldClipLocked(std::move(referenceClip));
        referenceClip.reset();
    }
    hasRefAtomic.store(false, std::memory_order_relaxed);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    notify();
}

void FlexWarpProcessor::startRecording(bool alsoRecordSidechainRef) {
    recAccumTargetL.clear();
    recAccumTargetR.clear();
    recAccumRefL.clear();
    recAccumRefR.clear();
    recSidechainHadSignal = false;
    targetRecFifo.reset();
    refRecFifo.reset();
    recordingSidechain.store(alsoRecordSidechainRef, std::memory_order_relaxed);
    recordingActive.store(true, std::memory_order_relaxed);
    updateKeepAliveTimerState();
    notify();
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::stopRecording() {
    if (!recordingActive.exchange(false, std::memory_order_relaxed))
        return;

    updateKeepAliveTimerState();
    flushRecordingFifos();

    const int n = static_cast<int>(recAccumTargetL.size());
    if (n > 256) {
        const double sr = currentSampleRate.load(std::memory_order_relaxed);
        const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
        auto clip = std::make_shared<ImmutableAudioClip>();
        clip->buffer.setSize(2, n);
        clip->buffer.copyFrom(0, 0, recAccumTargetL.data(), n);
        clip->buffer.copyFrom(1, 0, recAccumTargetR.data(), n);
        clip->sampleRate = sr;
        clip->name = "Recorded Take";
        clip->versionId = verId;
        installTargetClip(std::move(clip));
    }

    const int refN = static_cast<int>(recAccumRefL.size());
    if (refN > 256 && recSidechainHadSignal) {
        const double sr = currentSampleRate.load(std::memory_order_relaxed);
        const uint64_t verId = clipVersionCounter.fetch_add(1) + 1;
        auto rclip = std::make_shared<ImmutableAudioClip>();
        rclip->buffer.setSize(2, refN);
        rclip->buffer.copyFrom(0, 0, recAccumRefL.data(), refN);
        rclip->buffer.copyFrom(1, 0, recAccumRefR.data(), refN);
        rclip->sampleRate = sr;
        rclip->name = "Sidechain Reference";
        rclip->versionId = verId;
        installReferenceClip(std::move(rclip));
    }

    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::flushRecordingFifos() {
    auto drain = [](juce::AbstractFifo& fifo, const juce::AudioBuffer<float>& ring,
                    std::vector<float>& dstL, std::vector<float>& dstR, bool* hadSignal) {
        const int ready = fifo.getNumReady();
        if (ready <= 0)
            return;
        const auto scope = fifo.read(ready);
        auto appendBlock = [&](int startIdx, int count) {
            const float* l = ring.getReadPointer(0) + startIdx;
            const float* r = ring.getReadPointer(1) + startIdx;
            dstL.insert(dstL.end(), l, l + count);
            dstR.insert(dstR.end(), r, r + count);
            if (hadSignal && !(*hadSignal)) {
                for (int i = 0; i < count; ++i) {
                    if (std::abs(l[i]) > 1e-4f || std::abs(r[i]) > 1e-4f) {
                        *hadSignal = true;
                        break;
                    }
                }
            }
        };
        if (scope.blockSize1 > 0) appendBlock(scope.startIndex1, scope.blockSize1);
        if (scope.blockSize2 > 0) appendBlock(scope.startIndex2, scope.blockSize2);
    };

    drain(targetRecFifo, targetRecRing, recAccumTargetL, recAccumTargetR, nullptr);
    if (recordingSidechain.load(std::memory_order_relaxed))
        drain(refRecFifo, refRecRing, recAccumRefL, recAccumRefR, &recSidechainHadSignal);
}

void FlexWarpProcessor::sendHostWakePulse() {
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr)
        return;

    auto doPulse = [this]() {
        if (auto* p = apvts.getParameter("transportWake")) {
            const bool next = !wakeToggle.exchange(!wakeToggle.load(std::memory_order_relaxed), std::memory_order_relaxed);
            const float val = next ? 0.75f : 0.25f;
            p->beginChangeGesture();
            p->setValueNotifyingHost(val);
            p->endChangeGesture();
        }
    };

    if (mm->isThisTheMessageThread()) {
        doPulse();
    } else {
        auto alive = aliveFlag;
        juce::MessageManager::callAsync([this, alive, doPulse]() {
            if (alive->load(std::memory_order_acquire))
                doPulse();
        });
    }
}

void FlexWarpProcessor::updateKeepAliveTimerState() {
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr)
        return;

    auto syncTimer = [this]() {
        const bool active = internalPlaying.load(std::memory_order_relaxed)
                         || recordingActive.load(std::memory_order_relaxed);
        sendHostWakePulse();
        if (active) {
            if (!keepAliveTimer.isTimerRunning())
                keepAliveTimer.startTimer(900);
        } else {
            keepAliveTimer.stopTimer();
        }
    };

    if (mm->isThisTheMessageThread()) {
        syncTimer();
    } else {
        auto alive = aliveFlag;
        juce::MessageManager::callAsync([this, alive, syncTimer]() {
            if (alive->load(std::memory_order_acquire))
                syncTimer();
        });
    }
}

void FlexWarpProcessor::keepAliveTickOnMessageThread() {
    const bool active = internalPlaying.load(std::memory_order_relaxed)
                     || recordingActive.load(std::memory_order_relaxed);
    if (active) {
        sendHostWakePulse();
    } else {
        keepAliveTimer.stopTimer();
    }
}

void FlexWarpProcessor::togglePlay() {
    const bool next = !internalPlaying.load(std::memory_order_relaxed);
    if (next)
        metronome.reset();
    internalPlaying.store(next, std::memory_order_relaxed);
    updateKeepAliveTimerState();
}

void FlexWarpProcessor::stopTransport() {
    internalPlaying.store(false, std::memory_order_relaxed);
    playheadSample.store(loopEnabled.load() ? loopStartSample.load() : 0, std::memory_order_relaxed);
    metronome.reset();
    updateKeepAliveTimerState();
}

void FlexWarpProcessor::seekToSample(int64_t samplePos) {
    playheadSample.store(std::max<int64_t>(0, samplePos), std::memory_order_relaxed);
    metronome.reset();
    if (internalPlaying.load(std::memory_order_relaxed))
        sendHostWakePulse();
}

void FlexWarpProcessor::setLoopRegion(int64_t startSample, int64_t endSample) {
    if (endSample < startSample)
        std::swap(startSample, endSample);
    loopStartSample.store(std::max<int64_t>(0, startSample), std::memory_order_relaxed);
    loopEndSample.store(std::max<int64_t>(startSample + 64, endSample), std::memory_order_relaxed);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

std::pair<int64_t, int64_t> FlexWarpProcessor::getLoopRegion() const {
    return { loopStartSample.load(std::memory_order_relaxed),
             loopEndSample.load(std::memory_order_relaxed) };
}

double FlexWarpProcessor::getEffectiveBpm() const noexcept {
    const bool sync = apvts.getRawParameterValue("syncToHost")->load() > 0.5f;
    if (sync)
        return std::clamp(lastHostBpm.load(std::memory_order_relaxed), 30.0, 300.0);
    return std::clamp(static_cast<double>(apvts.getRawParameterValue("bpm")->load()), 30.0, 300.0);
}

void FlexWarpProcessor::setManualBpm(double newBpm) {
    const float clamped = static_cast<float>(std::clamp(newBpm, 30.0, 300.0));
    if (auto* p = apvts.getParameter("bpm"))
        p->setValueNotifyingHost(p->convertTo0to1(clamped));
    if (auto* sp = apvts.getParameter("syncToHost"))
        sp->setValueNotifyingHost(0.0f);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::setBeatOneOffset(int64_t samplePos) {
    beatOneOffsetSample.store(std::max<int64_t>(0, samplePos), std::memory_order_relaxed);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

QuantizeSettings FlexWarpProcessor::getQuantizeSettings() const {
    QuantizeSettings q;
    q.bpm = getEffectiveBpm();
    q.syncToHost = apvts.getRawParameterValue("syncToHost")->load() > 0.5f;
    q.timeSig = static_cast<TimeSignature>(static_cast<int>(apvts.getRawParameterValue("timeSignature")->load()));
    q.grid = static_cast<GridDivision>(static_cast<int>(apvts.getRawParameterValue("gridDivision")->load()));
    q.strength = 1.0f - apvts.getRawParameterValue("humanize")->load();
    q.swing = apvts.getRawParameterValue("swing")->load();
    q.beatOneOffsetSample = beatOneOffsetSample.load(std::memory_order_relaxed);
    return q;
}

WarpSettings FlexWarpProcessor::getWarpSettings() const {
    WarpSettings w;
    w.shortenBlend = apvts.getRawParameterValue("shortenBlend")->load();
    w.preserveAttack = apvts.getRawParameterValue("preserveAttack")->load() > 0.5f;
    return w;
}

std::vector<TransientCandidate> FlexWarpProcessor::getAllCandidates() const {
    std::lock_guard<std::mutex> lg(stateMutex);
    return allCandidates;
}

std::vector<TransientCandidate> FlexWarpProcessor::getVisibleCandidates() const {
    const float sens = apvts.getRawParameterValue("sensitivity")->load();
    std::lock_guard<std::mutex> lg(stateMutex);
    return TransientDetector::filterBySensitivity(allCandidates, sens);
}

std::vector<WarpMarker> FlexWarpProcessor::getWarpMarkers() const {
    std::lock_guard<std::mutex> lg(stateMutex);
    return warpMarkers;
}

void FlexWarpProcessor::updateAtomicCountsLocked() {
    const float sens = apvts.getRawParameterValue("sensitivity")->load();
    const auto vis = TransientDetector::filterBySensitivity(allCandidates, sens);
    cachedVisibleCount.store(static_cast<int>(vis.size()), std::memory_order_relaxed);
    cachedMarkerCount.store(static_cast<int>(warpMarkers.size()), std::memory_order_relaxed);
    canUndoAtomic.store(!undoStack.empty(), std::memory_order_relaxed);
    canRedoAtomic.store(!redoStack.empty(), std::memory_order_relaxed);
}

void FlexWarpProcessor::pushUndoSnapshotLocked() {
    undoStack.push_back(warpMarkers);
    if (static_cast<int>(undoStack.size()) > kMaxUndoHistory)
        undoStack.erase(undoStack.begin());
    redoStack.clear();
    canUndoAtomic.store(!undoStack.empty(), std::memory_order_relaxed);
    canRedoAtomic.store(false, std::memory_order_relaxed);
}

int64_t FlexWarpProcessor::addOrPromoteMarkerAtSource(int64_t sourceSample) {
    auto clip = getTargetClipSnapshot();
    if (!clip)
        return -1;

    const int64_t totalLen = clip->buffer.getNumSamples();
    sourceSample = std::clamp<int64_t>(sourceSample, 0, std::max<int64_t>(0, totalLen - 1));

    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const int64_t defaultAttack = static_cast<int64_t>(std::llround(0.024 * sr));
    const int64_t snapTol = static_cast<int64_t>(std::llround(0.015 * sr));

    std::lock_guard<std::mutex> lg(stateMutex);

    for (const auto& m : warpMarkers) {
        if (std::abs(m.sourceSample - sourceSample) < snapTol / 2)
            return m.id;
    }

    pushUndoSnapshotLocked();

    int64_t attackLen = defaultAttack;
    for (const auto& c : allCandidates) {
        if (std::abs(c.samplePos - sourceSample) <= snapTol) {
            sourceSample = c.samplePos;
            attackLen = std::max<int64_t>(static_cast<int64_t>(0.012 * sr), c.attackEndSample - c.samplePos);
            break;
        }
    }

    int64_t targetSample = sourceSample;
    if (!warpMarkers.empty()) {
        std::sort(warpMarkers.begin(), warpMarkers.end(),
                  [](const WarpMarker& a, const WarpMarker& b) { return a.sourceSample < b.sourceSample; });
        int64_t prevSrc = 0, prevDst = 0;
        bool placed = false;
        for (const auto& m : warpMarkers) {
            if (sourceSample < m.sourceSample) {
                const double frac = static_cast<double>(sourceSample - prevSrc) /
                                    static_cast<double>(std::max<int64_t>(1, m.sourceSample - prevSrc));
                targetSample = prevDst + static_cast<int64_t>(std::llround(frac * static_cast<double>(m.targetSample - prevDst)));
                placed = true;
                break;
            }
            prevSrc = m.sourceSample;
            prevDst = m.targetSample;
        }
        if (!placed)
            targetSample = prevDst + (sourceSample - prevSrc);
    }

    WarpMarker nm;
    nm.id = nextMarkerId++;
    nm.sourceSample = sourceSample;
    nm.targetSample = std::max<int64_t>(0, targetSample);
    nm.attackSamples = attackLen;
    nm.isManual = true;

    warpMarkers.push_back(nm);
    std::sort(warpMarkers.begin(), warpMarkers.end(),
              [](const WarpMarker& a, const WarpMarker& b) { return a.sourceSample < b.sourceSample; });
    updateAtomicCountsLocked();

    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    return nm.id;
}

void FlexWarpProcessor::beginMarkerDrag() {
    std::lock_guard<std::mutex> lg(stateMutex);
    pushUndoSnapshotLocked();
}

void FlexWarpProcessor::moveMarkerTarget(int64_t markerId, int64_t newTargetSample) {
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const int64_t minGap = std::max<int64_t>(64, static_cast<int64_t>(std::llround(0.015 * sr)));

    std::lock_guard<std::mutex> lg(stateMutex);
    for (size_t i = 0; i < warpMarkers.size(); ++i) {
        if (warpMarkers[i].id == markerId) {
            const int64_t lo = (i > 0) ? (warpMarkers[i - 1].targetSample + minGap) : 0;
            const int64_t hi = (i + 1 < warpMarkers.size())
                                   ? (warpMarkers[i + 1].targetSample - minGap)
                                   : std::max<int64_t>(newTargetSample, lo + minGap);
            const int64_t clamped = std::clamp(newTargetSample, lo, std::max(lo, hi));
            if (warpMarkers[i].targetSample != clamped) {
                warpMarkers[i].targetSample = clamped;
                warpMarkers[i].isManual = true;
                // Coalesce rapid mouse drags (45 ms) so worker never gets flooded mid-drag!
                scheduleAnalyzeAndRender(false, 45.0);
                uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
    }
}

void FlexWarpProcessor::endMarkerDrag() {
    // Flush any debounced render immediately on mouse release
    if (pendingRender.load(std::memory_order_acquire)) {
        renderNotBeforeMs.store(0.0, std::memory_order_release);
        notify();
    }
}

void FlexWarpProcessor::removeMarker(int64_t markerId) {
    std::lock_guard<std::mutex> lg(stateMutex);
    auto it = std::find_if(warpMarkers.begin(), warpMarkers.end(),
                           [markerId](const WarpMarker& m) { return m.id == markerId; });
    if (it != warpMarkers.end()) {
        pushUndoSnapshotLocked();
        warpMarkers.erase(it);
        updateAtomicCountsLocked();
        scheduleAnalyzeAndRender(false, 0.0);
        uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    }
}

void FlexWarpProcessor::quantizeMarker(int64_t markerId) {
    const auto q = getQuantizeSettings();
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lg(stateMutex);
    for (size_t i = 0; i < warpMarkers.size(); ++i) {
        if (warpMarkers[i].id == markerId) {
            pushUndoSnapshotLocked();
            const int64_t snapped = quantizeSampleToGrid(warpMarkers[i].sourceSample, sr, q);
            const int64_t minGap = std::max<int64_t>(64, static_cast<int64_t>(std::llround(0.015 * sr)));
            const int64_t lo = (i > 0) ? (warpMarkers[i - 1].targetSample + minGap) : 0;
            const int64_t hi = (i + 1 < warpMarkers.size()) ? (warpMarkers[i + 1].targetSample - minGap) : snapped;
            warpMarkers[i].targetSample = std::clamp(snapped, lo, std::max(lo, hi));
            scheduleAnalyzeAndRender(false, 0.0);
            uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

void FlexWarpProcessor::quantizeAllVisibleTransients() {
    auto clip = getTargetClipSnapshot();
    if (!clip)
        return;

    const auto q = getQuantizeSettings();
    const float sens = apvts.getRawParameterValue("sensitivity")->load();
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const int64_t minGap = std::max<int64_t>(64, static_cast<int64_t>(std::llround(0.025 * sr)));

    std::lock_guard<std::mutex> lg(stateMutex);
    const auto visible = TransientDetector::filterBySensitivity(allCandidates, sens);
    if (visible.empty() && warpMarkers.empty())
        return;

    pushUndoSnapshotLocked();

    std::vector<WarpMarker> merged;
    merged.reserve(visible.size() + warpMarkers.size());

    for (const auto& m : warpMarkers) {
        if (m.isManual)
            merged.push_back(m);
    }

    for (const auto& c : visible) {
        bool exists = false;
        for (const auto& m : merged) {
            if (std::abs(m.sourceSample - c.samplePos) < minGap) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            WarpMarker wm;
            wm.id = nextMarkerId++;
            wm.sourceSample = c.samplePos;
            wm.targetSample = c.samplePos;
            wm.attackSamples = std::max<int64_t>(static_cast<int64_t>(0.012 * sr), c.attackEndSample - c.samplePos);
            wm.isManual = false;
            merged.push_back(wm);
        }
    }

    std::sort(merged.begin(), merged.end(),
              [](const WarpMarker& a, const WarpMarker& b) { return a.sourceSample < b.sourceSample; });

    int64_t prevDst = -minGap;
    for (auto& m : merged) {
        int64_t snapped = quantizeSampleToGrid(m.sourceSample, sr, q);
        if (snapped < prevDst + minGap)
            snapped = prevDst + minGap;
        m.targetSample = snapped;
        prevDst = snapped;
    }

    warpMarkers = std::move(merged);
    updateAtomicCountsLocked();
    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::resetMarkersToSource() {
    std::lock_guard<std::mutex> lg(stateMutex);
    if (warpMarkers.empty())
        return;
    pushUndoSnapshotLocked();
    for (auto& m : warpMarkers)
        m.targetSample = m.sourceSample;
    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::clearAllMarkers() {
    std::lock_guard<std::mutex> lg(stateMutex);
    if (warpMarkers.empty())
        return;
    pushUndoSnapshotLocked();
    warpMarkers.clear();
    updateAtomicCountsLocked();
    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::undo() {
    std::lock_guard<std::mutex> lg(stateMutex);
    if (undoStack.empty())
        return;
    redoStack.push_back(warpMarkers);
    warpMarkers = std::move(undoStack.back());
    undoStack.pop_back();
    updateAtomicCountsLocked();
    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::redo() {
    std::lock_guard<std::mutex> lg(stateMutex);
    if (redoStack.empty())
        return;
    undoStack.push_back(warpMarkers);
    warpMarkers = std::move(redoStack.back());
    redoStack.pop_back();
    updateAtomicCountsLocked();
    scheduleAnalyzeAndRender(false, 0.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

std::shared_ptr<const ImmutableAudioClip> FlexWarpProcessor::getTargetClipSnapshot() const {
    const juce::SpinLock::ScopedLockType sl(clipSwapLock);
    return targetClip;
}

std::shared_ptr<const ImmutableAudioClip> FlexWarpProcessor::getWarpedClipSnapshot() const {
    const juce::SpinLock::ScopedLockType sl(clipSwapLock);
    return warpedClip;
}

std::shared_ptr<const ImmutableAudioClip> FlexWarpProcessor::getReferenceClipSnapshot() const {
    const juce::SpinLock::ScopedLockType sl(clipSwapLock);
    return referenceClip;
}

AsymmetricWarpEngine::RenderStats FlexWarpProcessor::getLastRenderStats() const {
    std::lock_guard<std::mutex> lg(stateMutex);
    return lastRenderStats;
}

bool FlexWarpProcessor::exportQuantizedWav(const juce::File& targetFile) const {
    auto clip = getWarpedClipSnapshot();
    if (!clip || clip->buffer.getNumSamples() <= 0)
        return false;

    if (targetFile.existsAsFile())
        targetFile.deleteFile();

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> stream(targetFile.createOutputStream());
    if (!stream)
        return false;

    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.get(), clip->sampleRate,
                            static_cast<unsigned int>(clip->buffer.getNumChannels()),
                            24, {}, 0));
    if (!writer)
        return false;

    stream.release();
    return writer->writeFromAudioSampleBuffer(clip->buffer, 0, clip->buffer.getNumSamples());
}

juce::File FlexWarpProcessor::prepareDragToDawWav() const {
    auto clip = getWarpedClipSnapshot();
    if (!clip || clip->buffer.getNumSamples() <= 0)
        return {};

    const auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("FlexWarpExports");
    tempDir.createDirectory();

    const juce::String safeName = clip->name.retainCharacters("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_- ");
    const auto outFile = tempDir.getChildFile((safeName.isEmpty() ? "FlexWarp_Quantized" : safeName) + "_quantized.wav");
    if (exportQuantizedWav(outFile))
        return outFile;
    return {};
}

void FlexWarpProcessor::parameterChanged(const juce::String& parameterID, float newValue) {
    if (parameterID == "detectionMode") {
        scheduleAnalyzeAndRender(true, 0.0);
    } else if (parameterID == "shortenBlend" || parameterID == "preserveAttack") {
        scheduleAnalyzeAndRender(false, 45.0);
    } else if (parameterID == "sensitivity") {
        {
            std::lock_guard<std::mutex> lg(stateMutex);
            updateAtomicCountsLocked();
        }
        uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    } else if (parameterID == "humanize") {
        reapplyGridToAutoMarkers();
    } else if (parameterID == "timeSignature") {
        uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
    } else if (parameterID == "detectTempo") {
        if (newValue > 0.5f) {
            if (hasTargetAtomic.load(std::memory_order_relaxed))
                scheduleAnalyzeAndRender(true, 0.0);
        } else {
            estimatedBpm.store(0.0, std::memory_order_relaxed);
            tempoConfidence.store(0.0f, std::memory_order_relaxed);
            uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void FlexWarpProcessor::reapplyGridToAutoMarkers() {
    const auto q = getQuantizeSettings();
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const int64_t minGap = std::max<int64_t>(64, static_cast<int64_t>(std::llround(0.025 * sr)));
    {
        std::lock_guard<std::mutex> lg(stateMutex);
        bool any = false;
        for (const auto& m : warpMarkers)
            any = any || !m.isManual;
        if (!any)
            return;
        std::sort(warpMarkers.begin(), warpMarkers.end(),
                  [](const WarpMarker& a, const WarpMarker& b) { return a.sourceSample < b.sourceSample; });
        int64_t prevDst = -minGap;
        for (auto& m : warpMarkers) {
            if (!m.isManual) {
                int64_t snapped = quantizeSampleToGrid(m.sourceSample, sr, q);
                if (snapped < prevDst + minGap)
                    snapped = prevDst + minGap;
                m.targetSample = snapped;
            }
            prevDst = m.targetSample;
        }
    }
    scheduleAnalyzeAndRender(false, 45.0);
    uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
}

void FlexWarpProcessor::scheduleAnalyzeAndRender(bool needsReanalysis, double delayMs) {
    if (needsReanalysis)
        pendingAnalysis.store(true, std::memory_order_release);
    pendingRender.store(true, std::memory_order_release);
    renderNotBeforeMs.store(delayMs > 0.0 ? (juce::Time::getMillisecondCounterHiRes() + delayMs) : 0.0,
                            std::memory_order_release);
    notify();
}

void FlexWarpProcessor::run() {
    while (!threadShouldExit()) {
        sweepRetiredClips();

        if (recordingActive.load(std::memory_order_relaxed)) {
            flushRecordingFifos();
            wait(12);
            continue;
        }

        const bool wantAnalyze = pendingAnalysis.load(std::memory_order_acquire);
        const bool wantRender  = pendingRender.load(std::memory_order_acquire);

        if (!wantAnalyze && !wantRender) {
            wait(120);
            continue;
        }

        const double notBefore = renderNotBeforeMs.load(std::memory_order_acquire);
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (!wantAnalyze && notBefore > now) {
            wait(static_cast<int>(std::clamp(notBefore - now, 5.0, 50.0)));
            continue;
        }

        const bool doAnalyze = pendingAnalysis.exchange(false, std::memory_order_acq_rel);
        const bool doRender  = pendingRender.exchange(false, std::memory_order_acq_rel);

        auto src = getTargetClipSnapshot();
        if (!src || src->buffer.getNumSamples() <= 0)
            continue;

        workerBusy.store(true, std::memory_order_relaxed);

        if (doAnalyze) {
            const auto mode = static_cast<DetectionMode>(
                static_cast<int>(apvts.getRawParameterValue("detectionMode")->load()));
            const bool doDetectTempo = apvts.getRawParameterValue("detectTempo")->load() > 0.5f;
            auto analysis = transientDetector.analyze(src->buffer, src->sampleRate, mode, doDetectTempo);
            {
                std::lock_guard<std::mutex> lg(stateMutex);
                allCandidates = std::move(analysis.candidates);
                updateAtomicCountsLocked();
            }
            // Advisory only: expose detected BPM for display without touching Manual BPM or grid
            estimatedBpm.store(doDetectTempo ? analysis.estimatedBpm : 0.0, std::memory_order_relaxed);
            tempoConfidence.store(doDetectTempo ? analysis.tempoConfidence : 0.0f, std::memory_order_relaxed);
            uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
        }

        if (doRender || doAnalyze) {
            std::vector<WarpMarker> markersCopy;
            {
                std::lock_guard<std::mutex> lg(stateMutex);
                markersCopy = warpMarkers;
            }
            const auto settings = getWarpSettings();

            AsymmetricWarpEngine::RenderStats stats;
            auto renderedBuf = warpEngine.render(src->buffer, src->sampleRate, markersCopy,
                                                 settings, src->versionId, &stats);

            auto newWarped = std::make_shared<ImmutableAudioClip>();
            newWarped->buffer = std::move(renderedBuf);
            newWarped->sampleRate = src->sampleRate;
            newWarped->name = src->name;
            newWarped->filePath = src->filePath;
            newWarped->versionId = clipVersionCounter.fetch_add(1) + 1;

            {
                const juce::SpinLock::ScopedLockType sl(clipSwapLock);
                retireOldClipLocked(std::move(warpedClip));
                warpedClip = std::move(newWarped);
            }
            {
                std::lock_guard<std::mutex> lg(stateMutex);
                lastRenderStats = stats;
            }
            uiChangeCounter.fetch_add(1, std::memory_order_relaxed);
        }

        workerBusy.store(false, std::memory_order_relaxed);
    }
}

void FlexWarpProcessor::getStateInformation(juce::MemoryBlock& destData) {
    auto state = apvts.copyState();
    state.setProperty("beatOneOffsetSample", static_cast<juce::int64>(beatOneOffsetSample.load()), nullptr);
    state.setProperty("followHost", followHost.load(), nullptr);
    state.setProperty("loopEnabled", loopEnabled.load(), nullptr);

    if (auto src = getTargetClipSnapshot(); src && src->filePath.isNotEmpty())
        state.setProperty("targetFilePath", src->filePath, nullptr);
    if (auto ref = getReferenceClipSnapshot(); ref && ref->filePath.isNotEmpty())
        state.setProperty("referenceFilePath", ref->filePath, nullptr);

    juce::ValueTree markersNode("WarpMarkers");
    {
        std::lock_guard<std::mutex> lg(stateMutex);
        for (const auto& m : warpMarkers) {
            juce::ValueTree mn("M");
            mn.setProperty("id", static_cast<juce::int64>(m.id), nullptr);
            mn.setProperty("src", static_cast<juce::int64>(m.sourceSample), nullptr);
            mn.setProperty("dst", static_cast<juce::int64>(m.targetSample), nullptr);
            mn.setProperty("atk", static_cast<juce::int64>(m.attackSamples), nullptr);
            mn.setProperty("man", m.isManual, nullptr);
            markersNode.addChild(mn, -1, nullptr);
        }
    }
    state.addChild(markersNode, -1, nullptr);

    if (auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void FlexWarpProcessor::setStateInformation(const void* data, int sizeInBytes) {
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (!xml || !xml->hasTagName(apvts.state.getType()))
        return;

    auto state = juce::ValueTree::fromXml(*xml);
    const juce::String targetPath = state.getProperty("targetFilePath").toString();
    const juce::String refPath    = state.getProperty("referenceFilePath").toString();
    const int64_t savedBeat1      = static_cast<int64_t>(static_cast<juce::int64>(state.getProperty("beatOneOffsetSample", 0)));
    followHost.store(static_cast<bool>(state.getProperty("followHost", false)));
    loopEnabled.store(static_cast<bool>(state.getProperty("loopEnabled", false)));

    std::vector<WarpMarker> restoredMarkers;
    auto markersNode = state.getChildWithName("WarpMarkers");
    if (markersNode.isValid()) {
        for (int i = 0; i < markersNode.getNumChildren(); ++i) {
            auto mn = markersNode.getChild(i);
            WarpMarker m;
            m.id            = static_cast<int64_t>(static_cast<juce::int64>(mn.getProperty("id", i + 1)));
            m.sourceSample  = static_cast<int64_t>(static_cast<juce::int64>(mn.getProperty("src", 0)));
            m.targetSample  = static_cast<int64_t>(static_cast<juce::int64>(mn.getProperty("dst", 0)));
            m.attackSamples = static_cast<int64_t>(static_cast<juce::int64>(mn.getProperty("atk", 1058)));
            m.isManual      = static_cast<bool>(mn.getProperty("man", false));
            restoredMarkers.push_back(m);
        }
        state.removeChild(markersNode, nullptr);
    }

    apvts.replaceState(state);

    if (targetPath.isNotEmpty() && juce::File(targetPath).existsAsFile())
        loadTargetFile(juce::File(targetPath));
    if (refPath.isNotEmpty() && juce::File(refPath).existsAsFile())
        loadReferenceFile(juce::File(refPath));

    beatOneOffsetSample.store(savedBeat1);

    if (!restoredMarkers.empty()) {
        std::lock_guard<std::mutex> lg(stateMutex);
        warpMarkers = std::move(restoredMarkers);
        for (const auto& m : warpMarkers)
            nextMarkerId = std::max(nextMarkerId, m.id + 1);
        updateAtomicCountsLocked();
        scheduleAnalyzeAndRender(false, 0.0);
    }
}

juce::AudioProcessorEditor* FlexWarpProcessor::createEditor() {
    return new FlexWarpEditor(*this);
}

} // namespace flexwarp

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new flexwarp::FlexWarpProcessor();
}
