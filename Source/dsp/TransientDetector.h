#pragma once

#include "WarpTypes.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>

namespace flexwarp {

/**
 * Smart multi-feature transient, note-boundary, and advisory tempo detector
 * designed for flowing polyphonic instruments (especially finger-picking guitar),
 * percussive drums, and monophonic lines.
 */
class TransientDetector {
public:
    struct AnalysisResult {
        std::vector<TransientCandidate> candidates; // Sorted by samplePos
        std::vector<float> onsetStrengthCurve;      // ODF curve (~172 fps at 44.1 kHz)
        int hopSize = 256;
        double estimatedBpm = 0.0;                  // Advisory tempo estimate (0 if inconclusive)
        float tempoConfidence = 0.0f;               // [0..1]
    };

    TransientDetector() = default;

    AnalysisResult analyze(const juce::AudioBuffer<float>& buffer,
                           double sampleRate,
                           DetectionMode mode,
                           bool detectTempo = true) const;

    // Filter pre-computed candidates instantaneously using the Sensitivity slider (0.0 = fewest, 1.0 = most)
    static std::vector<TransientCandidate> filterBySensitivity(
        const std::vector<TransientCandidate>& allCandidates,
        float sensitivity);

    // Estimate track BPM from an onset strength curve (advisory only - never auto-applied!)
    static double estimateTempoBpm(const std::vector<float>& odf,
                                   double sampleRate,
                                   int hopSize,
                                   float* outConfidence = nullptr);
};

} // namespace flexwarp
