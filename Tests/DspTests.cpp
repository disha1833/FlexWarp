#include "dsp/TransientDetector.h"
#include "dsp/AsymmetricWarpEngine.h"
#include "dsp/MetronomeClick.h"
#include <cmath>
#include <iostream>
#include <random>
#include <vector>

using namespace flexwarp;

namespace {

constexpr double kSr = 44100.0;
constexpr double kTwoPi = 6.28318530717958647692;

// Synthesize a realistic flowing polyphonic finger-picking acoustic guitar phrase:
// - Broadband fingertip/nail pluck burst (12 ms)
// - Rich decaying harmonic overtones (1..6 harmonics) that ring for ~1.8 s
// - Continuous 5.5 Hz pitch vibrato on sustained notes (tests vibrato false-positive rejection!)
juce::AudioBuffer<float> synthesizeFingerstyleGuitar(const std::vector<double>& onsetTimesSec,
                                                     const std::vector<double>& freqsHz,
                                                     const std::vector<float>& gains,
                                                     double totalDurationSec) {
    const int totalSamples = static_cast<int>(std::llround(totalDurationSec * kSr));
    juce::AudioBuffer<float> buf(2, totalSamples);
    buf.clear();

    std::mt19937 rng(1337);
    std::uniform_real_distribution<float> noiseDist(-1.0f, 1.0f);

    for (size_t n = 0; n < onsetTimesSec.size(); ++n) {
        const int startSamp = static_cast<int>(std::llround(onsetTimesSec[n] * kSr));
        const double f0 = freqsHz[n];
        const float g = gains[n];
        const int noteLen = std::min(totalSamples - startSamp, static_cast<int>(1.8 * kSr));

        double phaseAccum = 0.0;
        for (int i = 0; i < noteLen; ++i) {
            const double t = static_cast<double>(i) / kSr;
            // Realistic finger-pluck attack (6 ms rise) + long overlapping exponential ring
            const double env = (1.0 - std::exp(-t / 0.004)) * std::exp(-t / 0.65);

            // Subtle 5.5 Hz guitar vibrato (+-14 cents) kicking in after 80 ms
            const double vibDepth = (t > 0.08) ? 0.008 * std::sin(kTwoPi * 5.5 * t) : 0.0;
            phaseAccum += kTwoPi * (f0 * (1.0 + vibDepth)) / kSr;

            // Harmonic guitar string spectrum (fundamental + overtones with faster high-harmonic damping)
            double tonal = 0.0;
            for (int h = 1; h <= 6; ++h) {
                const double hDecay = std::exp(-t * (0.6 + 0.85 * h));
                const double hAmp = (1.0 / std::pow(static_cast<double>(h), 1.15)) * hDecay;
                tonal += hAmp * std::sin(phaseAccum * static_cast<double>(h));
            }

            // Short broadband nail/string pluck transient (~14 ms)
            const double pluckBurst = (t < 0.018) ? (0.32 * std::exp(-t / 0.0045) * noiseDist(rng)) : 0.0;

            const float sample = static_cast<float>(g * (0.55 * env * tonal + pluckBurst));
            buf.addSample(0, startSamp + i, sample);
            buf.addSample(1, startSamp + i, sample * 0.96f);
        }
    }
    return buf;
}

bool testFingerstyleGuitarDetection() {
    std::cout << "[Test 1] Polyphonic Fingerstyle Guitar (Overlapping Ring + Vibrato)... ";

    // 6-note arpeggio (E2, B2, E3, G#3, B3, E4) with slightly loose human timing & varying dynamics
    const std::vector<double> trueOnsets { 0.25, 0.77, 1.23, 1.78, 2.24, 2.76 };
    const std::vector<double> freqs      { 82.41, 123.47, 164.81, 207.65, 246.94, 329.63 };
    const std::vector<float>  gains      { 0.90f, 0.68f, 0.72f, 0.55f, 0.58f, 0.65f };

    auto guitar = synthesizeFingerstyleGuitar(trueOnsets, freqs, gains, 3.8);

    TransientDetector detector;
    auto res = detector.analyze(guitar, kSr, DetectionMode::GuitarPolyphonic);
    auto visible = TransientDetector::filterBySensitivity(res.candidates, 0.55f);

    int matched = 0;
    double totalErrMs = 0.0;
    for (double truthSec : trueOnsets) {
        double bestErrMs = 1e9;
        for (const auto& c : visible) {
            const double detSec = static_cast<double>(c.samplePos) / kSr;
            bestErrMs = std::min(bestErrMs, std::abs(detSec - truthSec) * 1000.0);
        }
        if (bestErrMs <= 28.0) {
            ++matched;
            totalErrMs += bestErrMs;
        }
    }

    const int falsePositives = std::max(0, static_cast<int>(visible.size()) - matched);
    const double meanErrMs = matched > 0 ? totalErrMs / matched : 999.0;

    std::cout << "matched " << matched << "/" << trueOnsets.size()
              << ", mean timing error = " << meanErrMs << " ms"
              << ", extra detections = " << falsePositives << "\n";

    if (matched < static_cast<int>(trueOnsets.size()) || falsePositives > 1) {
        std::cerr << "  FAIL: Expected all 6 guitar plucks with <= 1 extra detection!\n";
        return false;
    }
    return true;
}

bool testAsymmetricWarpAndAttackPreservation() {
    std::cout << "[Test 2] Asymmetric Hybrid Warp (Lengthen + Shorten + Attack Preservation)... ";

    const std::vector<double> trueOnsets { 0.25, 0.78, 1.20, 1.82, 2.25 };
    const std::vector<double> freqs      { 110.0, 164.81, 220.0, 277.18, 329.63 };
    const std::vector<float>  gains      { 0.85f, 0.75f, 0.80f, 0.70f, 0.75f };
    auto guitar = synthesizeFingerstyleGuitar(trueOnsets, freqs, gains, 3.2);

    // Build warp markers snapping sloppy hits to crisp 0.50s (120 BPM quarter-note) intervals
    // Seg 1: 0.25->0.78 (0.53s) -> 0.50s (SHORTEN)
    // Seg 2: 0.78->1.20 (0.42s) -> 0.50s (LENGTHEN +19%)
    // Seg 3: 1.20->1.82 (0.62s) -> 0.50s (SHORTEN -19.3%, triggers hybrid elastic+trim!)
    // Seg 4: 1.82->2.25 (0.43s) -> 0.50s (LENGTHEN +16%)
    std::vector<WarpMarker> markers;
    const std::vector<double> targetTimes { 0.25, 0.75, 1.25, 1.75, 2.25 };
    for (size_t i = 0; i < trueOnsets.size(); ++i) {
        WarpMarker m;
        m.id = static_cast<int64_t>(i + 1);
        m.sourceSample = static_cast<int64_t>(std::llround(trueOnsets[i] * kSr));
        m.targetSample = static_cast<int64_t>(std::llround(targetTimes[i] * kSr));
        m.attackSamples = static_cast<int64_t>(std::llround(0.022 * kSr)); // 22 ms protected attack
        markers.push_back(m);
    }

    WarpSettings settings;
    settings.shortenBlend = 0.55f;
    settings.preserveAttack = true;

    // Verify shorten blend math
    const float rPureElastic = AsymmetricWarpEngine::computeShortenElasticRatio(0.70f, 0.0f, 0.88f);
    const float rHybrid      = AsymmetricWarpEngine::computeShortenElasticRatio(0.70f, 0.55f, 0.88f);
    const float rPureTrim    = AsymmetricWarpEngine::computeShortenElasticRatio(0.70f, 1.0f, 0.88f);
    if (std::abs(rPureElastic - 0.70f) > 0.001f || rHybrid < 0.88f || rHybrid > 0.92f || std::abs(rPureTrim - 1.0f) > 0.001f) {
        std::cerr << "  FAIL: computeShortenElasticRatio mismatch (" << rPureElastic << ", " << rHybrid << ", " << rPureTrim << ")\n";
        return false;
    }

    AsymmetricWarpEngine engine;
    AsymmetricWarpEngine::RenderStats coldStats;
    auto warped = engine.render(guitar, kSr, markers, settings, 1, &coldStats);

    if (warped.getNumSamples() <= 0 || warped.getNumChannels() != 2) {
        std::cerr << "  FAIL: Empty warped buffer!\n";
        return false;
    }

    // Check NaNs/Infs & max amplitude
    float maxAbs = 0.0f;
    for (int c = 0; c < 2; ++c) {
        const float* ptr = warped.getReadPointer(c);
        for (int i = 0; i < warped.getNumSamples(); ++i) {
            if (!std::isfinite(ptr[i])) {
                std::cerr << "  FAIL: Non-finite sample at " << i << "\n";
                return false;
            }
            maxAbs = std::max(maxAbs, std::abs(ptr[i]));
        }
    }

    // Verify protected attack windows (first 16 ms after each marker) are preserved untouched!
    const int checkSamples = static_cast<int>(0.016 * kSr);
    double minAttackCorr = 1.0;
    for (size_t mIdx = 0; mIdx < markers.size(); ++mIdx) {
        const int64_t src0 = markers[mIdx].sourceSample;
        const int64_t dst0 = markers[mIdx].targetSample;
        double dot = 0.0, nA = 1e-12, nB = 1e-12;
        for (int i = 0; i < checkSamples; ++i) {
            const float a = guitar.getSample(0, static_cast<int>(src0 + i));
            const float b = warped.getSample(0, static_cast<int>(dst0 + i));
            dot += static_cast<double>(a) * static_cast<double>(b);
            nA  += static_cast<double>(a) * static_cast<double>(a);
            nB  += static_cast<double>(b) * static_cast<double>(b);
        }
        const double corr = dot / std::sqrt(nA * nB);
        minAttackCorr = std::min(minAttackCorr, corr);
    }

    // Test incremental segment cache: move ONLY marker #2 (index 2) and re-render!
    markers[2].targetSample += static_cast<int64_t>(0.015 * kSr);
    AsymmetricWarpEngine::RenderStats warmStats;
    auto warped2 = engine.render(guitar, kSr, markers, settings, 1, &warmStats);

    std::cout << "OK (min attack corr = " << minAttackCorr
              << ", peak = " << maxAbs
              << ", cold = " << coldStats.renderTimeMs << " ms [" << coldStats.renderedSegments << " segs]"
              << ", warm 1-marker drag = " << warmStats.renderTimeMs << " ms ["
              << warmStats.renderedSegments << " rendered, " << warmStats.cachedSegments << " cached])\n";

    if (minAttackCorr < 0.995) {
        std::cerr << "  FAIL: Attack window was altered (corr=" << minAttackCorr << ")\n";
        return false;
    }
    if (warmStats.renderedSegments != 2 || warmStats.cachedSegments != warmStats.totalSegments - 2) {
        std::cerr << "  FAIL: Segment caching did not reuse unchanged segments!\n";
        return false;
    }
    return true;
}

bool testMetronomeClickAccuracy() {
    std::cout << "[Test 3] Sample-Accurate Built-in Metronome Click... ";

    MetronomeClick click;
    click.prepare(kSr);

    const double bpm = 120.0; // 22050 samples per beat at 44.1 kHz
    const int64_t beatOneOffset = 1000;
    const int totalSamples = static_cast<int>(kSr * 2.1);

    std::vector<int> triggerSamples;
    std::vector<float> triggerPeaks;
    int cooldown = 0;

    for (int i = 0; i < totalSamples; ++i) {
        const float s = click.processSample(i, bpm, beatOneOffset, 4, true, 1.0f);
        if (cooldown > 0) {
            --cooldown;
        } else if (std::abs(s) > 0.05f) {
            triggerSamples.push_back(i);
            // Measure peak over next 100 samples
            float pk = std::abs(s);
            for (int k = 1; k < 100 && (i + k) < totalSamples; ++k) {
                pk = std::max(pk, std::abs(click.processSample(i + k, bpm, beatOneOffset, 4, true, 1.0f)));
            }
            triggerPeaks.push_back(pk);
            i += 99;
            cooldown = 5000;
        }
    }

    const std::vector<int> expected { 1000, 23050, 45100, 67150, 89200 };
    if (triggerSamples.size() != expected.size()) {
        std::cerr << "  FAIL: Expected " << expected.size() << " clicks, got " << triggerSamples.size() << "\n";
        return false;
    }

    int maxSampleErr = 0;
    for (size_t i = 0; i < expected.size(); ++i)
        maxSampleErr = std::max(maxSampleErr, std::abs(triggerSamples[i] - expected[i]));

    const bool downbeatAccented = (triggerPeaks[0] > triggerPeaks[1] * 1.25f) &&
                                  (triggerPeaks[4] > triggerPeaks[1] * 1.25f);

    std::cout << "OK (" << triggerSamples.size() << " beats, max err = " << maxSampleErr
              << " samples, downbeat accented = " << (downbeatAccented ? "yes" : "no") << ")\n";

    return maxSampleErr <= 4 && downbeatAccented;
}

bool testQuantizeGridMath() {
    std::cout << "[Test 4] Manual BPM Grid & Swing Quantization Math... ";

    QuantizeSettings q;
    q.bpm = 100.0; // 0.6s per beat -> 26460 samples/beat -> 6615 samples per 1/16
    q.grid = GridDivision::Sixteenth;
    q.strength = 1.0f;
    q.swing = 0.0f;
    q.beatOneOffsetSample = 500;

    const int64_t nearStep2 = 500 + 2 * 6615 + 310;
    const int64_t snapped = quantizeSampleToGrid(nearStep2, kSr, q);
    if (snapped != 500 + 2 * 6615) {
        std::cerr << "  FAIL: Expected " << (500 + 2 * 6615) << ", got " << snapped << "\n";
        return false;
    }

    // Half strength pulls halfway
    q.strength = 0.5f;
    const int64_t halfSnapped = quantizeSampleToGrid(nearStep2, kSr, q);
    if (std::abs(halfSnapped - (500 + 2 * 6615 + 155)) > 1) {
        std::cerr << "  FAIL: Half-strength snap error (" << halfSnapped << ")\n";
        return false;
    }

    // Swing delays odd steps
    q.strength = 1.0f;
    q.swing = 0.4f;
    const int64_t oddStep = quantizeSampleToGrid(500 + 6615, kSr, q);
    if (oddStep <= 500 + 6615 + 1000) {
        std::cerr << "  FAIL: Swing did not delay odd subdivision!\n";
        return false;
    }

    std::cout << "OK\n";
    return true;
}

bool testTempoDetectionAndSensitivityRange() {
    std::cout << "[Test 5] Advisory Tempo Estimation & Sensitivity Slider Spread... ";

    // 120 BPM phrase (0.50s beats) with mixed strong accents and softer ghost plucks
    std::vector<double> onsets;
    std::vector<double> freqs;
    std::vector<float>  gains;
    const double baseFreqs[4] = { 110.0, 164.81, 220.0, 329.63 };
    for (int i = 0; i < 12; ++i) {
        onsets.push_back(0.25 + 0.50 * static_cast<double>(i));
        freqs.push_back(baseFreqs[i % 4]);
        // Alternate strong downbeats (0.95) and much softer inner plucks (0.28..0.65)
        gains.push_back((i % 4 == 0) ? 0.95f : ((i % 2 == 0) ? 0.62f : 0.28f));
    }

    auto phrase = synthesizeFingerstyleGuitar(onsets, freqs, gains, 6.8);

    TransientDetector detector;
    auto resOn  = detector.analyze(phrase, kSr, DetectionMode::GuitarPolyphonic, true);
    auto resOff = detector.analyze(phrase, kSr, DetectionMode::GuitarPolyphonic, false);

    // Tempo detector must be switchable OFF (returns 0.0) and accurate when ON (~120 BPM)
    if (resOff.estimatedBpm != 0.0) {
        std::cerr << "  FAIL: Expected 0.0 BPM when detectTempo=false, got " << resOff.estimatedBpm << "\n";
        return false;
    }
    const double bpmErr = std::abs(resOn.estimatedBpm - 120.0);
    if (bpmErr > 4.0) {
        std::cerr << "  FAIL: Expected ~120 BPM, got " << resOn.estimatedBpm << "\n";
        return false;
    }

    // Sensitivity filtering must respond smoothly and monotonically across 0.10 -> 0.55 -> 0.95
    const auto lowSens  = TransientDetector::filterBySensitivity(resOn.candidates, 0.10f);
    const auto midSens  = TransientDetector::filterBySensitivity(resOn.candidates, 0.55f);
    const auto highSens = TransientDetector::filterBySensitivity(resOn.candidates, 0.95f);

    std::cout << "OK (est = " << resOn.estimatedBpm << " BPM, sens 10%/55%/95% -> "
              << lowSens.size() << "/" << midSens.size() << "/" << highSens.size() << " transients)\n";

    if (!(lowSens.size() < midSens.size() && midSens.size() <= highSens.size() && lowSens.size() < highSens.size())) {
        std::cerr << "  FAIL: Sensitivity slider did not smoothly vary transient count!\n";
        return false;
    }
    return true;
}

bool testTimeSignatureClicks() {
    std::cout << "[Test 6] Time Signature Metronome Click (3/4 & 6/8)... ";

    auto collectClicks = [](TimeSignature ts, double bpm, double durationSec) {
        MetronomeClick click;
        click.prepare(kSr);
        const auto spec = getTimeSigSpec(ts);
        const int total = static_cast<int>(kSr * durationSec);
        std::vector<std::pair<int, float>> hits;
        int cooldown = 0;
        for (int i = 0; i < total; ++i) {
            const float s = click.processSample(i, bpm, 0, spec.numerator, true, 1.0f, spec.beatUnitInQuarters);
            if (cooldown > 0) {
                --cooldown;
            } else if (std::abs(s) > 0.05f) {
                float pk = std::abs(s);
                for (int k = 1; k < 100 && (i + k) < total; ++k)
                    pk = std::max(pk, std::abs(click.processSample(i + k, bpm, 0, spec.numerator, true, 1.0f, spec.beatUnitInQuarters)));
                hits.push_back({ i, pk });
                i += 99;
                cooldown = 3000;
            }
        }
        return hits;
    };

    // 3/4 at 120 BPM (0.5s/beat): downbeats on hit 0 and hit 3
    const auto hits34 = collectClicks(TimeSignature::ThreeFour, 120.0, 2.1);
    if (hits34.size() < 4 || !(hits34[0].second > hits34[1].second * 1.25f && hits34[3].second > hits34[1].second * 1.25f)) {
        std::cerr << "  FAIL: 3/4 downbeat accent check failed (hits=" << hits34.size() << ")\n";
        return false;
    }

    // 6/8 at 120 BPM (0.25s per eighth-note beat): beat 0 = downbeat, beat 3 = secondary accent, beat 6 = downbeat
    const auto hits68 = collectClicks(TimeSignature::SixEight, 120.0, 1.85);
    if (hits68.size() < 7) {
        std::cerr << "  FAIL: 6/8 expected >= 7 eighth-note clicks, got " << hits68.size() << "\n";
        return false;
    }
    const bool accent68Ok = (hits68[0].second > hits68[1].second * 1.25f) &&
                            (hits68[3].second > hits68[1].second * 1.10f) &&
                            (hits68[6].second > hits68[1].second * 1.25f);
    if (!accent68Ok) {
        std::cerr << "  FAIL: 6/8 compound accent hierarchy failed!\n";
        return false;
    }

    std::cout << "OK (3/4 hits=" << hits34.size() << ", 6/8 hits=" << hits68.size() << ")\n";
    return true;
}

bool testClickFreeSeams() {
    std::cout << "[Test 7] Click-free note seams after quantize... ";

    const std::vector<double> trueOnsets { 0.25, 0.78, 1.20, 1.82, 2.25 };
    const std::vector<double> freqs      { 110.0, 164.81, 220.0, 277.18, 329.63 };
    const std::vector<float>  gains      { 0.85f, 0.75f, 0.80f, 0.70f, 0.75f };
    auto guitar = synthesizeFingerstyleGuitar(trueOnsets, freqs, gains, 3.2);

    std::vector<WarpMarker> markers;
    const std::vector<double> targetTimes { 0.25, 0.75, 1.25, 1.75, 2.25 };
    for (size_t i = 0; i < trueOnsets.size(); ++i) {
        WarpMarker m;
        m.id = static_cast<int64_t>(i + 1);
        m.sourceSample = static_cast<int64_t>(std::llround(trueOnsets[i] * kSr));
        m.targetSample = static_cast<int64_t>(std::llround(targetTimes[i] * kSr));
        m.attackSamples = static_cast<int64_t>(std::llround(0.022 * kSr));
        markers.push_back(m);
    }

    WarpSettings settings;
    AsymmetricWarpEngine engine;
    auto warped = engine.render(guitar, kSr, markers, settings, 7, nullptr);

    float srcMaxStep = 0.0f;
    for (int i = 1; i < guitar.getNumSamples(); ++i)
        srcMaxStep = std::max(srcMaxStep, std::abs(guitar.getSample(0, i) - guitar.getSample(0, i - 1)));

    const int win = static_cast<int>(0.008 * kSr);
    const int preWin = static_cast<int>(0.045 * kSr);
    float worstStep = 0.0f;
    float worstSeamErr = 0.0f;
    float worstPreD2 = 0.0f;
    float srcPreD2 = 0.0f;
    for (size_t m = 1; m < markers.size(); ++m) {
        const int d0 = static_cast<int>(markers[m].targetSample);
        const int s0 = static_cast<int>(markers[m].sourceSample);
        for (int i = d0 - win; i < d0 + win; ++i)
            worstStep = std::max(worstStep, std::abs(warped.getSample(0, i) - warped.getSample(0, i - 1)));
        for (int i = d0 - preWin + 2; i < d0; ++i)
            worstPreD2 = std::max(worstPreD2, std::abs(warped.getSample(0, i) - 2.0f * warped.getSample(0, i - 1) + warped.getSample(0, i - 2)));
        for (int i = s0 - preWin + 2; i < s0; ++i)
            srcPreD2 = std::max(srcPreD2, std::abs(guitar.getSample(0, i) - 2.0f * guitar.getSample(0, i - 1) + guitar.getSample(0, i - 2)));
        worstSeamErr = std::max(worstSeamErr, std::abs(warped.getSample(0, d0 - 1) - guitar.getSample(0, s0 - 1)));
    }

    float srcPeak = 0.0f, outPeak = 0.0f;
    for (int i = 0; i < guitar.getNumSamples(); ++i) srcPeak = std::max(srcPeak, std::abs(guitar.getSample(0, i)));
    for (int i = 0; i < warped.getNumSamples(); ++i) outPeak = std::max(outPeak, std::abs(warped.getSample(0, i)));
    std::cout << "peak src/out = " << srcPeak << "/" << outPeak << ", ";
    if (outPeak > srcPeak * 1.001f + 1e-4f) { std::cerr << "  FAIL: output louder than source (clipping risk)!\n"; return false; }
    std::cout << "worst step near seams = " << worstStep << " (source max step " << srcMaxStep
              << "), pre-45ms d2 = " << worstPreD2 << " (src " << srcPreD2
              << "), pre-onset seam error = " << worstSeamErr << "\n";
    if (worstSeamErr > 1e-4f) {
        std::cerr << "  FAIL: seam not continuous with original pre-onset audio!\n";
        return false;
    }
    if (worstStep > srcMaxStep * 1.5f + 1e-4f) {
        std::cerr << "  FAIL: step larger than the source material = audible click!\n";
        return false;
    }
    if (worstPreD2 > std::max(0.025f, srcPreD2 * 4.0f)) {
        std::cerr << "  FAIL: pre-transient 2nd-diff tick detected in [-45ms..0ms]!\n";
        return false;
    }
    return true;
}

} // namespace

int main() {
    std::cout << "=== FlexWarp DSP Verification Suite ===\n";
    bool ok = true;
    ok &= testFingerstyleGuitarDetection();
    ok &= testAsymmetricWarpAndAttackPreservation();
    ok &= testMetronomeClickAccuracy();
    ok &= testQuantizeGridMath();
    ok &= testTempoDetectionAndSensitivityRange();
    ok &= testTimeSignatureClicks();
    ok &= testClickFreeSeams();

    if (ok) {
        std::cout << "=== ALL TESTS PASSED ===\n";
        return 0;
    }
    std::cerr << "=== SOME TESTS FAILED ===\n";
    return 1;
}
