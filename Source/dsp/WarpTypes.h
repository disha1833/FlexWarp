#pragma once

#include <cstdint>
#include <cmath>
#include <vector>

namespace flexwarp {

enum class DetectionMode : int {
    GuitarPolyphonic = 0, // ComplexFlux + NINOS2 spectral sparsity (flowing acoustic/electric guitar, piano, chords)
    DrumsPercussive  = 1, // SuperFlux + High-Frequency Content (drums, percussion)
    Monophonic       = 2  // ComplexFlux + Complex Domain phase (vocals, bass, lead instruments)
};

enum class GridDivision : int {
    Quarter          = 0, // 1/4
    Eighth           = 1, // 1/8
    Sixteenth        = 2, // 1/16
    ThirtySecond     = 3, // 1/32
    EighthTriplet    = 4, // 1/8T
    SixteenthTriplet = 5  // 1/16T
};

inline double getBeatsPerGridDivision(GridDivision div) {
    switch (div) {
        case GridDivision::Quarter:          return 1.0;
        case GridDivision::Eighth:           return 0.5;
        case GridDivision::Sixteenth:        return 0.25;
        case GridDivision::ThirtySecond:     return 0.125;
        case GridDivision::EighthTriplet:    return 1.0 / 3.0;
        case GridDivision::SixteenthTriplet: return 1.0 / 6.0;
        default:                             return 0.25;
    }
}

struct TransientCandidate {
    int64_t samplePos = 0;            // Exact backtracked onset start in source samples
    int64_t attackEndSample = 0;      // End of protected attack transient
    int64_t estimatedOffsetSample = 0;// Estimated note decay / offset sample
    float confidence = 0.0f;          // Normalized salience [0.0 .. 1.0] for real-time Sensitivity slider
};

struct WarpMarker {
    int64_t id = 0;
    int64_t sourceSample = 0;         // Original position in source audio
    int64_t targetSample = 0;         // Quantized / moved position in warped timeline
    int64_t attackSamples = 1058;     // Protected attack window length (~24 ms at 44.1 kHz)
    bool isManual = false;
    bool isAnchor = false;            // Boundary or Beat-1 anchor
};

struct WarpSettings {
    // 0.0 = pure elastic stretch when shortening; 1.0 = pure slice-and-crossfade trim when shortening
    // Default 0.55 = natural hybrid: gentle elastic tighten + phase-aligned tail splice
    float shortenBlend = 0.55f;

    // Maximum natural elastic compression ratio before switching the remainder to crossfade trim
    float maxNaturalCompressRatio = 0.88f;

    // Default/fallback attack protection window in milliseconds (refined per-note by detector)
    float attackProtectMs = 24.0f;

    // Crossfade length in milliseconds for phase-aligned splices & attack joins
    float crossfadeMs = 12.0f;

    // Keep attack transients untouched at 1.0x speed
    bool preserveAttack = true;
};

struct QuantizeSettings {
    double bpm = 120.0;
    bool syncToHost = false;
    GridDivision grid = GridDivision::Sixteenth;
    float strength = 1.0f;            // 0.0 .. 1.0 (0% to 100% pull toward grid)
    float swing = 0.0f;               // 0.0 .. 0.66 (delays off-beat subdivisions)
    int64_t beatOneOffsetSample = 0;  // "Set 1.1.1 Here" anchor in timeline samples
};

// Snap a sample position to the active musical grid (supporting Beat 1 offset, strength, and swing)
inline int64_t quantizeSampleToGrid(int64_t samplePos,
                                    double sampleRate,
                                    const QuantizeSettings& q) {
    if (sampleRate <= 0.0 || q.bpm <= 0.0)
        return samplePos;

    const double samplesPerBeat = (60.0 / q.bpm) * sampleRate;
    const double beatsPerStep = getBeatsPerGridDivision(q.grid);
    const double samplesPerStep = samplesPerBeat * beatsPerStep;
    if (samplesPerStep < 1.0)
        return samplePos;

    const double relative = static_cast<double>(samplePos - q.beatOneOffsetSample);
    const double stepFloat = relative / samplesPerStep;
    const int64_t nearestStep = static_cast<int64_t>(std::llround(stepFloat));

    double targetStep = static_cast<double>(nearestStep);
    // Apply swing to odd-numbered grid steps (off-beats)
    if (q.swing > 0.0001f && (std::abs(nearestStep) % 2 == 1)) {
        targetStep += static_cast<double>(q.swing) * 0.5;
    }

    const double gridSample = static_cast<double>(q.beatOneOffsetSample) + targetStep * samplesPerStep;
    const double blended = static_cast<double>(samplePos) +
                           static_cast<double>(q.strength) * (gridSample - static_cast<double>(samplePos));
    return std::max<int64_t>(0, static_cast<int64_t>(std::llround(blended)));
}

} // namespace flexwarp
