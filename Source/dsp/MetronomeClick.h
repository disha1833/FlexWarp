#pragma once

#include <cmath>
#include <cstdint>
#include <algorithm>

namespace flexwarp {

/**
 * Sample-accurate built-in metronome click locked directly to the active
 * plugin BPM, Beat-1 offset, and playback sample cursor.
 * Zero external audio assets, zero allocations on the audio thread.
 */
class MetronomeClick {
public:
    void prepare(double newSampleRate) noexcept {
        sampleRate = std::max(8000.0, newSampleRate);
        reset();
    }

    void reset() noexcept {
        activeEnv = 0.0f;
        phase = 0.0;
        lastBeatIndex = INT64_MIN;
    }

    /**
     * Trigger and synthesize one sample of click at timeline sample position `timelineSample`.
     * Returns mono click sample scaled by `volume` (0..1).
     */
    float processSample(int64_t timelineSample,
                        double bpm,
                        int64_t beatOneOffsetSample,
                        int beatsPerBar,
                        bool enabled,
                        float volume) noexcept {
        if (!enabled || volume <= 0.0001f || bpm <= 0.0) {
            activeEnv *= 0.99f;
            return 0.0f;
        }

        const double samplesPerBeat = (60.0 / bpm) * sampleRate;
        if (samplesPerBeat < 64.0)
            return 0.0f;

        const double relSamples = static_cast<double>(timelineSample - beatOneOffsetSample);
        const int64_t beatIndex = static_cast<int64_t>(std::floor(relSamples / samplesPerBeat));

        if (beatIndex != lastBeatIndex) {
            const double beatStartSample = static_cast<double>(beatOneOffsetSample) +
                                           static_cast<double>(beatIndex) * samplesPerBeat;
            const double distFromBeat = static_cast<double>(timelineSample) - beatStartSample;

            // Fire click when crossing into a new beat (within first 3 ms so seeking mid-beat doesn't fire late)
            if (distFromBeat >= 0.0 && distFromBeat < sampleRate * 0.003) {
                const int barMod = std::max(1, beatsPerBar);
                const bool isDownbeat = ((beatIndex % barMod) + barMod) % barMod == 0;
                trigger(isDownbeat);
            }
            lastBeatIndex = beatIndex;
        }

        if (activeEnv < 1e-5f)
            return 0.0f;

        // Crisp woody click: pitched sine ping + short resonant harmonic transient
        const float tone = std::sin(static_cast<float>(phase)) + 0.35f * std::sin(static_cast<float>(phase * 2.17));
        const float out = tone * activeEnv * currentGain * volume;

        phase += phaseInc;
        if (phase >= kTwoPi)
            phase -= kTwoPi;

        activeEnv *= decayCoeff;
        return out;
    }

    // Utility for testing / beat queries
    void trigger(bool downbeat) noexcept {
        const double freq = downbeat ? 1560.0 : 1040.0;
        const double decayMs = downbeat ? 20.0 : 14.0;
        phase = 0.0;
        phaseInc = kTwoPi * freq / sampleRate;
        activeEnv = 1.0f;
        currentGain = downbeat ? 0.52f : 0.34f;
        decayCoeff = static_cast<float>(std::exp(-5.0 / (decayMs * 0.001 * sampleRate)));
    }

private:
    static constexpr double kTwoPi = 6.28318530717958647692;
    double sampleRate = 44100.0;
    double phase = 0.0;
    double phaseInc = 0.0;
    float activeEnv = 0.0f;
    float currentGain = 0.4f;
    float decayCoeff = 0.995f;
    int64_t lastBeatIndex = INT64_MIN;
};

} // namespace flexwarp
