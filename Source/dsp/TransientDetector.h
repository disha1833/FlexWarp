#pragma once

#include "WarpTypes.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>

namespace flexwarp {

/**
 * Smart multi-feature transient & note-boundary detector designed for
 * flowing polyphonic instruments (especially finger-picking guitar),
 * percussive drums, and monophonic lines.
 *
 * Combines:
 *  - SuperFlux / ComplexFlux (log-frequency quarter-tone filterbank +
 *    3-bin frequency max-filter vibrato suppression + Local Group Delay
 *    tremolo suppression)
 *  - NINOS2 (Normalized Identification of Note Onsets via Spectral Sparsity
 *    with top-6% harmonic peak trimming, catching new guitar plucks underneath
 *    already-ringing strings)
 *  - Complex-Domain phase deviation (soft legato pitch transitions)
 *  - High-Frequency Content (crisp percussive mode)
 *  - Onset backtracking (exact pluck start), attack-window sizing, and note offset estimation
 */
class TransientDetector {
public:
    struct AnalysisResult {
        std::vector<TransientCandidate> candidates; // Sorted by samplePos
        std::vector<float> onsetStrengthCurve;      // Downsampled ODF for optional UI visualization
        int hopSize = 256;
    };

    TransientDetector() = default;

    AnalysisResult analyze(const juce::AudioBuffer<float>& buffer,
                           double sampleRate,
                           DetectionMode mode) const;

    // Filter pre-computed candidates instantaneously using the Sensitivity slider (0.0 = fewest, 1.0 = most)
    static std::vector<TransientCandidate> filterBySensitivity(
        const std::vector<TransientCandidate>& allCandidates,
        float sensitivity);
};

} // namespace flexwarp
