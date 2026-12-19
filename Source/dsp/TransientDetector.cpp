#include "TransientDetector.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>

namespace flexwarp {

namespace {

constexpr int kFftOrder = 11;              // 2048-point FFT (~46 ms at 44.1 kHz)
constexpr int kFftSize  = 1 << kFftOrder;
constexpr int kNumBins  = kFftSize / 2 + 1;
constexpr int kHopSize  = 256;             // ~5.8 ms frame hop (~172 fps)
constexpr float kTwoPi  = 6.28318530717958647692f;
constexpr float kPi     = 3.14159265358979323846f;

inline float wrapPhase(float p) {
    while (p >  kPi) p -= kTwoPi;
    while (p < -kPi) p += kTwoPi;
    return p;
}

struct FilterBand {
    int startBin = 0;
    int endBin = 0;
    std::vector<float> weights;
};

// Build quarter-tone (24 bands/octave) triangular filterbank per Böck & Widmer (SuperFlux)
std::vector<FilterBand> buildLogFilterbank(double sampleRate, float fMin, float fMax, int bandsPerOctave) {
    std::vector<float> centerFreqs;
    const double ratio = std::pow(2.0, 1.0 / static_cast<double>(bandsPerOctave));
    for (double f = fMin; f <= fMax; f *= ratio)
        centerFreqs.push_back(static_cast<float>(f));

    if (centerFreqs.size() < 3)
        return {};

    const double binHz = sampleRate / static_cast<double>(kFftSize);
    std::vector<FilterBand> bank;
    bank.reserve(centerFreqs.size() - 2);

    for (size_t i = 1; i + 1 < centerFreqs.size(); ++i) {
        const double fLeft   = centerFreqs[i - 1];
        const double fCenter = centerFreqs[i];
        const double fRight  = centerFreqs[i + 1];

        int bLeft   = std::clamp(static_cast<int>(std::floor(fLeft / binHz)), 1, kNumBins - 1);
        int bCenter = std::clamp(static_cast<int>(std::llround(fCenter / binHz)), 1, kNumBins - 1);
        int bRight  = std::clamp(static_cast<int>(std::ceil(fRight / binHz)), 1, kNumBins - 1);

        if (bRight <= bLeft)
            bRight = std::min(kNumBins - 1, bLeft + 1);
        if (bCenter < bLeft)
            bCenter = bLeft;
        if (bCenter > bRight)
            bCenter = bRight;

        FilterBand fb;
        fb.startBin = bLeft;
        fb.endBin = bRight;
        fb.weights.resize(static_cast<size_t>(bRight - bLeft + 1), 0.0f);

        float sumW = 0.0f;
        for (int b = bLeft; b <= bRight; ++b) {
            float w = 0.0f;
            if (b == bCenter) {
                w = 1.0f;
            } else if (b < bCenter && bCenter > bLeft) {
                w = static_cast<float>(b - bLeft) / static_cast<float>(bCenter - bLeft);
            } else if (b > bCenter && bRight > bCenter) {
                w = static_cast<float>(bRight - b) / static_cast<float>(bRight - bCenter);
            }
            fb.weights[static_cast<size_t>(b - bLeft)] = w;
            sumW += w;
        }

        if (sumW > 1e-6f) {
            for (auto& w : fb.weights)
                w /= sumW;
            bank.push_back(std::move(fb));
        }
    }
    return bank;
}

void normalizeByPercentile(std::vector<float>& v, float percentile = 0.96f) {
    if (v.empty())
        return;

    std::vector<float> positives;
    positives.reserve(v.size());
    for (float x : v) {
        if (x > 1e-7f)
            positives.push_back(x);
    }
    if (positives.empty())
        return;

    const size_t idx = std::min(positives.size() - 1,
                                static_cast<size_t>(std::floor(percentile * static_cast<float>(positives.size()))));
    std::nth_element(positives.begin(), positives.begin() + static_cast<std::ptrdiff_t>(idx), positives.end());
    const float scale = std::max(positives[idx], 1e-6f);
    for (float& x : v)
        x = std::clamp(x / scale, 0.0f, 3.0f);
}

} // namespace

TransientDetector::AnalysisResult TransientDetector::analyze(const juce::AudioBuffer<float>& buffer,
                                                             double sampleRate,
                                                             DetectionMode mode,
                                                             bool detectTempo) const {
    AnalysisResult result;
    result.hopSize = kHopSize;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    if (numSamples < kFftSize || numChannels == 0 || sampleRate <= 0.0)
        return result;

    // 1. Mono mixdown + peak normalization for consistent thresholds across quiet/loud recordings
    std::vector<float> mono(static_cast<size_t>(numSamples), 0.0f);
    const float invCh = 1.0f / static_cast<float>(numChannels);
    float peakAbs = 0.0f;
    for (int c = 0; c < numChannels; ++c) {
        const float* src = buffer.getReadPointer(c);
        for (int i = 0; i < numSamples; ++i)
            mono[static_cast<size_t>(i)] += src[i] * invCh;
    }
    for (float& s : mono) {
        s = std::isfinite(s) ? s : 0.0f;
        peakAbs = std::max(peakAbs, std::abs(s));
    }
    if (peakAbs < 1e-5f)
        return result;

    const float normGain = 1.0f / peakAbs;
    for (float& s : mono)
        s *= normGain;

    // 2. Build Hann window & quarter-tone log filterbank (24 bands/oct, 65 Hz .. 12 kHz)
    std::vector<float> window(kFftSize);
    for (int i = 0; i < kFftSize; ++i)
        window[static_cast<size_t>(i)] = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));

    const float fMax = std::min(12000.0f, static_cast<float>(sampleRate * 0.45));
    const auto filterbank = buildLogFilterbank(sampleRate, 65.0f, fMax, 24);
    const size_t numBands = filterbank.size();

    // Guitar spectral sparsity range for NINOS2 (~75 Hz .. 8500 Hz)
    const double binHz = sampleRate / static_cast<double>(kFftSize);
    const int ninosStartBin = std::clamp(static_cast<int>(std::floor(75.0 / binHz)), 1, kNumBins - 2);
    const int ninosEndBin   = std::clamp(static_cast<int>(std::ceil(std::min(8500.0, sampleRate * 0.42) / binHz)),
                                         ninosStartBin + 8, kNumBins - 1);
    const int ninosBinCount = ninosEndBin - ninosStartBin + 1;
    const int ninosKeepCount = std::max(4, static_cast<int>(std::floor(0.94 * static_cast<double>(ninosBinCount))));

    // 3. STFT frame extraction
    const int numFrames = (numSamples - kFftSize) / kHopSize + 1;
    if (numFrames < 6)
        return result;

    juce::dsp::FFT fft(kFftOrder);
    std::vector<std::complex<float>> fftIn(kFftSize);
    std::vector<std::complex<float>> fftOut(kFftSize);

    std::vector<std::vector<float>> logBandMag(static_cast<size_t>(numFrames), std::vector<float>(numBands, 0.0f));
    std::vector<std::vector<float>> bandLgdCoherence(static_cast<size_t>(numFrames), std::vector<float>(numBands, 1.0f));
    std::vector<float> ninosRaw(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> hfcRaw(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> complexDomainRaw(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> frameRms(static_cast<size_t>(numFrames), 0.0f);

    std::vector<float> mag(kNumBins, 0.0f);
    std::vector<float> phase(kNumBins, 0.0f);
    std::vector<float> prevMag(kNumBins, 0.0f);
    std::vector<float> prevPhase1(kNumBins, 0.0f);
    std::vector<float> prevPhase2(kNumBins, 0.0f);
    std::vector<float> lgd(kNumBins, 0.0f);
    std::vector<float> prevLgd(kNumBins, 0.0f);
    std::vector<float> ninosScratch(static_cast<size_t>(ninosBinCount), 0.0f);

    const float invFftScale = 1.0f / static_cast<float>(kFftSize);

    for (int t = 0; t < numFrames; ++t) {
        const int start = t * kHopSize;
        double sumSq = 0.0;
        for (int i = 0; i < kFftSize; ++i) {
            const float sample = mono[static_cast<size_t>(start + i)];
            sumSq += static_cast<double>(sample) * static_cast<double>(sample);
            fftIn[static_cast<size_t>(i)] = std::complex<float>(sample * window[static_cast<size_t>(i)], 0.0f);
        }
        frameRms[static_cast<size_t>(t)] = static_cast<float>(std::sqrt(sumSq / static_cast<double>(kFftSize)));

        fft.perform(fftIn.data(), fftOut.data(), false);

        double hfcSum = 0.0;
        double cdSum = 0.0;
        for (int k = 0; k < kNumBins; ++k) {
            const float re = fftOut[static_cast<size_t>(k)].real() * invFftScale;
            const float im = fftOut[static_cast<size_t>(k)].imag() * invFftScale;
            const float m  = std::sqrt(re * re + im * im);
            const float ph = std::atan2(im, re);
            mag[static_cast<size_t>(k)] = m;
            phase[static_cast<size_t>(k)] = ph;

            // High-Frequency Content
            const float freqWeight = static_cast<float>(k) / static_cast<float>(kNumBins);
            hfcSum += static_cast<double>(freqWeight * m * m);

            // Half-wave rectified Complex-Domain deviation (Dixon 2006)
            if (t >= 2) {
                const float predPhase = 2.0f * prevPhase1[static_cast<size_t>(k)] - prevPhase2[static_cast<size_t>(k)];
                const float predRe = prevMag[static_cast<size_t>(k)] * std::cos(predPhase);
                const float predIm = prevMag[static_cast<size_t>(k)] * std::sin(predPhase);
                const float dRe = re - predRe;
                const float dIm = im - predIm;
                if (m >= prevMag[static_cast<size_t>(k)]) {
                    cdSum += std::sqrt(static_cast<double>(dRe * dRe + dIm * dIm));
                }
            }
        }

        hfcRaw[static_cast<size_t>(t)] = std::log1p(static_cast<float>(hfcSum) * 2000.0f);
        complexDomainRaw[static_cast<size_t>(t)] = std::log1p(static_cast<float>(cdSum) * 120.0f);

        // Local Group Delay across frequency bins: -(phi[k+1] - phi[k-1]) / 2
        for (int k = 1; k + 1 < kNumBins; ++k) {
            lgd[static_cast<size_t>(k)] = 0.5f * wrapPhase(phase[static_cast<size_t>(k - 1)] - phase[static_cast<size_t>(k + 1)]);
        }

        // Quarter-tone log-compressed filterbank energies & LGD tremolo weighting
        for (size_t b = 0; b < numBands; ++b) {
            const auto& fb = filterbank[b];
            float bandE = 0.0f;
            float lgdChangeWeighted = 0.0f;
            float magWeightSum = 1e-7f;
            for (int k = fb.startBin; k <= fb.endBin; ++k) {
                const float w = fb.weights[static_cast<size_t>(k - fb.startBin)];
                const float m = mag[static_cast<size_t>(k)];
                bandE += w * m;
                if (t >= 1) {
                    const float lgdDiff = std::abs(wrapPhase(lgd[static_cast<size_t>(k)] - prevLgd[static_cast<size_t>(k)]));
                    lgdChangeWeighted += w * m * lgdDiff;
                    magWeightSum += w * m;
                }
            }
            logBandMag[static_cast<size_t>(t)][b] = std::log1p(120.0f * bandE);
            // When a new attack occurs, phase/LGD shifts sharply across frequency; steady tremolo keeps LGD flat
            const float avgLgdShift = lgdChangeWeighted / magWeightSum;
            bandLgdCoherence[static_cast<size_t>(t)][b] = std::clamp(0.35f + 0.65f * std::min(1.0f, avgLgdShift / 0.85f), 0.35f, 1.0f);
        }

        // NINOS2 Spectral Sparsity (Mounir et al. EUSIPCO 2016 / EURASIP 2021)
        // Drop top 6% dominant harmonic bins so ringing strings don't mask a newly plucked string
        for (int i = 0; i < ninosBinCount; ++i)
            ninosScratch[static_cast<size_t>(i)] = mag[static_cast<size_t>(ninosStartBin + i)];

        std::nth_element(ninosScratch.begin(),
                         ninosScratch.begin() + ninosKeepCount,
                         ninosScratch.end());

        double sum2 = 0.0;
        double sum4 = 0.0;
        for (int i = 0; i < ninosKeepCount; ++i) {
            const double x2 = static_cast<double>(ninosScratch[static_cast<size_t>(i)]) *
                              static_cast<double>(ninosScratch[static_cast<size_t>(i)]);
            sum2 += x2;
            sum4 += x2 * x2;
        }
        if (sum4 > 1e-18 && frameRms[static_cast<size_t>(t)] > 0.002f) {
            const double l2 = std::sqrt(sum2);
            const double l4 = std::pow(sum4, 0.25);
            const double normFactor = std::pow(static_cast<double>(ninosKeepCount), 0.25);
            const double invSparsity = l2 / (normFactor * l4); // High during broadband pluck attack, low during harmonic sustain
            // Gate gently by log energy so quiet room hiss doesn't spike sparsity
            const double energyGate = std::min(1.0, std::log1p(static_cast<double>(frameRms[static_cast<size_t>(t)]) * 40.0) / 2.0);
            ninosRaw[static_cast<size_t>(t)] = static_cast<float>(invSparsity * energyGate);
        }

        prevMag = mag;
        prevPhase2 = prevPhase1;
        prevPhase1 = phase;
        prevLgd = lgd;
    }

    // 4. Compute SuperFlux, ComplexFlux, NINOS2 diff, HFC diff
    std::vector<float> superFlux(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> complexFlux(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> ninosDiff(static_cast<size_t>(numFrames), 0.0f);
    std::vector<float> hfcDiff(static_cast<size_t>(numFrames), 0.0f);

    const int lagFrames = 2; // ~11.6 ms lag for soft string onsets (per Böck & Widmer)
    for (int t = lagFrames; t < numFrames; ++t) {
        float sfSum = 0.0f;
        float cfSum = 0.0f;
        const auto& cur = logBandMag[static_cast<size_t>(t)];
        const auto& ref = logBandMag[static_cast<size_t>(t - lagFrames)];
        const auto& lgdW = bandLgdCoherence[static_cast<size_t>(t)];

        for (size_t b = 0; b < numBands; ++b) {
            // 3-bin frequency max filter for vibrato suppression
            float maxRef = ref[b];
            if (b > 0)
                maxRef = std::max(maxRef, ref[b - 1]);
            if (b + 1 < numBands)
                maxRef = std::max(maxRef, ref[b + 1]);

            const float diff = cur[b] - maxRef;
            if (diff > 0.0f) {
                sfSum += diff;
                cfSum += diff * lgdW[b];
            }
        }
        superFlux[static_cast<size_t>(t)] = sfSum;
        complexFlux[static_cast<size_t>(t)] = cfSum;

        // NINOS2 positive rise (new pluck breaks harmonic sparsity)
        const float ninosBaseline = std::min(ninosRaw[static_cast<size_t>(t - 1)], ninosRaw[static_cast<size_t>(t - 2)]);
        ninosDiff[static_cast<size_t>(t)] = std::max(0.0f, ninosRaw[static_cast<size_t>(t)] - ninosBaseline);

        // HFC positive rise
        hfcDiff[static_cast<size_t>(t)] = std::max(0.0f, hfcRaw[static_cast<size_t>(t)] - hfcRaw[static_cast<size_t>(t - 1)]);
    }

    normalizeByPercentile(superFlux);
    normalizeByPercentile(complexFlux);
    normalizeByPercentile(ninosDiff);
    normalizeByPercentile(hfcDiff);
    normalizeByPercentile(complexDomainRaw);

    // 5. Mode-specific feature fusion
    std::vector<float> odf(static_cast<size_t>(numFrames), 0.0f);
    for (int t = 0; t < numFrames; ++t) {
        const size_t idx = static_cast<size_t>(t);
        switch (mode) {
            case DetectionMode::GuitarPolyphonic:
                odf[idx] = 0.50f * complexFlux[idx] + 0.35f * ninosDiff[idx] + 0.15f * complexDomainRaw[idx];
                break;
            case DetectionMode::DrumsPercussive:
                odf[idx] = 0.45f * superFlux[idx] + 0.40f * hfcDiff[idx] + 0.15f * ninosDiff[idx];
                break;
            case DetectionMode::Monophonic:
                odf[idx] = 0.60f * complexFlux[idx] + 0.25f * complexDomainRaw[idx] + 0.15f * ninosDiff[idx];
                break;
        }
    }

    // Light 3-tap smoothing to remove single-frame jitter
    std::vector<float> odfSmooth(static_cast<size_t>(numFrames), 0.0f);
    for (int t = 1; t + 1 < numFrames; ++t) {
        odfSmooth[static_cast<size_t>(t)] = 0.22f * odf[static_cast<size_t>(t - 1)]
                                          + 0.56f * odf[static_cast<size_t>(t)]
                                          + 0.22f * odf[static_cast<size_t>(t + 1)];
    }
    result.onsetStrengthCurve = odfSmooth;

    // 6. Bidirectional adaptive peak picking (offline = can look both backward AND forward!)
    const int preAvgFrames  = std::max(4, static_cast<int>(std::llround(0.11 * sampleRate / kHopSize)));
    const int postAvgFrames = std::max(4, static_cast<int>(std::llround(0.09 * sampleRate / kHopSize)));
    const int localMaxRad   = std::max(2, static_cast<int>(std::llround(0.032 * sampleRate / kHopSize)));
    const int minSpacing    = std::max(3, static_cast<int>(std::llround(0.048 * sampleRate / kHopSize))); // ~48 ms min IOI

    struct RawPeak {
        int frame = 0;
        float prominence = 0.0f;
    };
    std::vector<RawPeak> rawPeaks;
    std::vector<float> medianScratch;
    medianScratch.reserve(static_cast<size_t>(preAvgFrames + postAvgFrames + 1));

    const float rmsGate = 0.002f;  // ~ -54 dB relative to clip peak
    const float minDelta = 0.022f; // Capture softer ghost/fingerpick notes so Sensitivity slider has wide range

    int lastPeakFrame = -minSpacing;
    for (int t = 2; t + 2 < numFrames; ++t) {
        const float val = odfSmooth[static_cast<size_t>(t)];
        if (val < minDelta)
            continue;

        // Check signal is not dead silence around this frame
        const float localRms = std::max({ frameRms[static_cast<size_t>(t)],
                                          frameRms[static_cast<size_t>(std::min(numFrames - 1, t + 1))],
                                          frameRms[static_cast<size_t>(std::min(numFrames - 1, t + 2))] });
        if (localRms < rmsGate)
            continue;

        // Strictly local maximum within +-localMaxRad
        bool isLocalMax = true;
        const int rLo = std::max(0, t - localMaxRad);
        const int rHi = std::min(numFrames - 1, t + localMaxRad);
        for (int j = rLo; j <= rHi; ++j) {
            if (j == t) continue;
            if (odfSmooth[static_cast<size_t>(j)] > val ||
                (j < t && odfSmooth[static_cast<size_t>(j)] == val)) {
                isLocalMax = false;
                break;
            }
        }
        if (!isLocalMax)
            continue;

        // Adaptive median + mean baseline over bidirectional window
        const int wLo = std::max(0, t - preAvgFrames);
        const int wHi = std::min(numFrames - 1, t + postAvgFrames);
        medianScratch.clear();
        float sum = 0.0f;
        for (int j = wLo; j <= wHi; ++j) {
            const float x = odfSmooth[static_cast<size_t>(j)];
            medianScratch.push_back(x);
            sum += x;
        }
        const float meanVal = sum / static_cast<float>(medianScratch.size());
        const size_t mid = medianScratch.size() / 2;
        std::nth_element(medianScratch.begin(), medianScratch.begin() + static_cast<std::ptrdiff_t>(mid), medianScratch.end());
        const float medianVal = medianScratch[mid];
        const float baseline = 0.65f * medianVal + 0.35f * meanVal;

        const float prominence = val - baseline;
        if (prominence < minDelta)
            continue;

        if (t - lastPeakFrame < minSpacing) {
            if (!rawPeaks.empty() && prominence > rawPeaks.back().prominence) {
                rawPeaks.back() = { t, prominence };
                lastPeakFrame = t;
            }
            continue;
        }

        rawPeaks.push_back({ t, prominence });
        lastPeakFrame = t;
    }

    if (detectTempo) {
        result.estimatedBpm = estimateTempoBpm(odfSmooth, sampleRate, kHopSize, &result.tempoConfidence);
    }

    if (rawPeaks.empty())
        return result;

    // 7. Compute fine-grained RMS envelope (~1.45 ms step) for sample-accurate onset backtracking
    constexpr int kEnvStep = 64;
    const int numEnv = (numSamples + kEnvStep - 1) / kEnvStep;
    std::vector<float> fineEnv(static_cast<size_t>(numEnv), 0.0f);
    for (int e = 0; e < numEnv; ++e) {
        const int s0 = e * kEnvStep;
        const int s1 = std::min(numSamples, s0 + kEnvStep);
        double sq = 0.0;
        for (int i = s0; i < s1; ++i)
            sq += static_cast<double>(mono[static_cast<size_t>(i)]) * static_cast<double>(mono[static_cast<size_t>(i)]);
        fineEnv[static_cast<size_t>(e)] = static_cast<float>(std::sqrt(sq / static_cast<double>(std::max(1, s1 - s0))));
    }

    // Spread confidence smoothly across [0.05 .. 1.0] using prominence + rank blend so the
    // Sensitivity slider visibly reveals/hides markers across its full travel on every recording!
    std::vector<float> sortedProms;
    sortedProms.reserve(rawPeaks.size());
    for (const auto& p : rawPeaks)
        sortedProms.push_back(p.prominence);
    std::sort(sortedProms.begin(), sortedProms.end());

    const size_t pIdx = std::min(sortedProms.size() - 1, static_cast<size_t>(0.96f * static_cast<float>(sortedProms.size())));
    const float maxProm = std::max(sortedProms[pIdx], 0.18f);

    const int backtrackEnvSteps = std::max(3, static_cast<int>(std::llround(0.025 * sampleRate / kEnvStep)));
    const int64_t minAttackSamples = static_cast<int64_t>(std::llround(0.012 * sampleRate));
    const int64_t maxAttackSamples = static_cast<int64_t>(std::llround(0.042 * sampleRate));

    result.candidates.reserve(rawPeaks.size());

    for (const auto& pk : rawPeaks) {
        const int64_t frameCenterSample = static_cast<int64_t>(pk.frame) * kHopSize + kFftSize / 2;
        const int peakEnvIdx = std::clamp(static_cast<int>(frameCenterSample / kEnvStep), 0, numEnv - 1);

        const int crestSearchRad = std::max(2, static_cast<int>(std::llround(0.015 * sampleRate / kEnvStep)));
        int crestIdx = peakEnvIdx;
        float crestVal = fineEnv[static_cast<size_t>(peakEnvIdx)];
        for (int j = std::max(0, peakEnvIdx - crestSearchRad); j <= std::min(numEnv - 1, peakEnvIdx + crestSearchRad); ++j) {
            if (fineEnv[static_cast<size_t>(j)] > crestVal) {
                crestVal = fineEnv[static_cast<size_t>(j)];
                crestIdx = j;
            }
        }

        int startIdx = crestIdx;
        float floorVal = crestVal;
        const int backLimit = std::max(0, crestIdx - backtrackEnvSteps);
        for (int j = crestIdx - 1; j >= backLimit; --j) {
            if (fineEnv[static_cast<size_t>(j)] < floorVal)
                floorVal = fineEnv[static_cast<size_t>(j)];
        }
        const float riseThresh = floorVal + 0.08f * (crestVal - floorVal);
        for (int j = crestIdx; j >= backLimit; --j) {
            if (fineEnv[static_cast<size_t>(j)] <= riseThresh) {
                startIdx = j;
                break;
            }
            if (j > backLimit && fineEnv[static_cast<size_t>(j - 1)] > fineEnv[static_cast<size_t>(j)] * 1.05f
                && fineEnv[static_cast<size_t>(j)] < crestVal * 0.65f) {
                startIdx = j;
                break;
            }
        }

        const int64_t onsetSample = std::clamp<int64_t>(static_cast<int64_t>(startIdx) * kEnvStep - kEnvStep, 0, numSamples - 1);

        int attackEndFrame = pk.frame + 1;
        const float peakNinos = ninosRaw[static_cast<size_t>(pk.frame)];
        const int maxAttackFrames = std::max(2, static_cast<int>(std::llround(0.042 * sampleRate / kHopSize)));
        for (int f = pk.frame + 1; f <= std::min(numFrames - 1, pk.frame + maxAttackFrames); ++f) {
            attackEndFrame = f;
            if (ninosRaw[static_cast<size_t>(f)] < peakNinos * 0.72f)
                break;
        }
        int64_t attackEndSample = static_cast<int64_t>(attackEndFrame) * kHopSize + kFftSize / 2;
        attackEndSample = std::clamp(attackEndSample, onsetSample + minAttackSamples,
                                     std::min<int64_t>(numSamples, onsetSample + maxAttackSamples));

        // Linear prominence + percentile rank blend -> smooth, intuitive Sensitivity response
        const float normProm = std::clamp(pk.prominence / maxProm, 0.0f, 1.0f);
        const auto lb = std::lower_bound(sortedProms.begin(), sortedProms.end(), pk.prominence);
        const float rankFrac = (sortedProms.size() > 1)
                                   ? static_cast<float>(std::distance(sortedProms.begin(), lb)) /
                                         static_cast<float>(sortedProms.size() - 1)
                                   : 1.0f;
        const float confidence = std::clamp(0.70f * normProm + 0.30f * rankFrac, 0.04f, 1.0f);

        TransientCandidate cand;
        cand.samplePos = onsetSample;
        cand.attackEndSample = attackEndSample;
        cand.estimatedOffsetSample = numSamples;
        cand.confidence = confidence;
        result.candidates.push_back(cand);
    }

    const int64_t minSampleGap = static_cast<int64_t>(std::llround(0.035 * sampleRate));
    std::sort(result.candidates.begin(), result.candidates.end(),
              [](const TransientCandidate& a, const TransientCandidate& b) { return a.samplePos < b.samplePos; });

    std::vector<TransientCandidate> deduped;
    deduped.reserve(result.candidates.size());
    for (const auto& c : result.candidates) {
        if (!deduped.empty() && (c.samplePos - deduped.back().samplePos) < minSampleGap) {
            if (c.confidence > deduped.back().confidence)
                deduped.back() = c;
        } else {
            deduped.push_back(c);
        }
    }

    // 8. Estimate note offset (end of note decay) between consecutive candidates
    for (size_t i = 0; i < deduped.size(); ++i) {
        const int64_t startSamp = deduped[i].samplePos;
        const int64_t limitSamp = (i + 1 < deduped.size())
                                      ? deduped[i + 1].samplePos
                                      : static_cast<int64_t>(numSamples);

        const int startE = std::clamp(static_cast<int>(startSamp / kEnvStep), 0, numEnv - 1);
        const int endE   = std::clamp(static_cast<int>(limitSamp / kEnvStep), startE, numEnv - 1);

        float notePeak = 1e-6f;
        int notePeakIdx = startE;
        for (int e = startE; e < std::min(endE, startE + 40); ++e) {
            if (fineEnv[static_cast<size_t>(e)] > notePeak) {
                notePeak = fineEnv[static_cast<size_t>(e)];
                notePeakIdx = e;
            }
        }

        const float offsetThresh = notePeak * 0.08f;
        int64_t offsetSamp = limitSamp;
        int belowCount = 0;
        for (int e = notePeakIdx; e < endE; ++e) {
            if (fineEnv[static_cast<size_t>(e)] < offsetThresh) {
                if (++belowCount >= 6) {
                    offsetSamp = static_cast<int64_t>(e - 5) * kEnvStep;
                    break;
                }
            } else {
                belowCount = 0;
            }
        }
        deduped[i].estimatedOffsetSample = std::clamp(offsetSamp, deduped[i].attackEndSample, limitSamp);
    }

    result.candidates = std::move(deduped);
    return result;
}

double TransientDetector::estimateTempoBpm(const std::vector<float>& odf,
                                           double sampleRate,
                                           int hopSize,
                                           float* outConfidence) {
    if (outConfidence != nullptr)
        *outConfidence = 0.0f;
    if (odf.size() < 40 || sampleRate <= 0.0 || hopSize <= 0)
        return 0.0;

    const double fps = sampleRate / static_cast<double>(hopSize);
    // Search musical BPM range 60 .. 190 BPM
    const int minLag = std::max(2, static_cast<int>(std::floor(fps * 60.0 / 190.0)));
    const int maxLag = std::min(static_cast<int>(odf.size()) / 2 - 1,
                                static_cast<int>(std::ceil(fps * 60.0 / 60.0)));
    if (maxLag <= minLag + 4)
        return 0.0;

    // Mean-centered onset envelope (capped to first ~60 seconds so long files stay < 2 ms)
    const size_t N = std::min<size_t>(odf.size(), static_cast<size_t>(fps * 60.0));
    double mean = 0.0;
    for (size_t i = 0; i < N; ++i)
        mean += static_cast<double>(odf[i]);
    mean /= static_cast<double>(N);

    std::vector<double> x(N, 0.0);
    double energy = 1e-12;
    for (size_t i = 0; i < N; ++i) {
        const double v = std::max(0.0, static_cast<double>(odf[i]) - mean * 0.7);
        x[i] = v;
        energy += v * v;
    }

    // Unbiased autocorrelation across [1 .. maxLag*2]
    const int acfMax = std::min(static_cast<int>(N) - 1, maxLag * 2 + 2);
    std::vector<double> acf(static_cast<size_t>(acfMax + 1), 0.0);
    for (int lag = minLag / 2; lag <= acfMax; ++lag) {
        if (lag <= 0) continue;
        double sum = 0.0;
        const size_t limit = N - static_cast<size_t>(lag);
        for (size_t i = 0; i < limit; ++i)
            sum += x[i] * x[i + static_cast<size_t>(lag)];
        acf[static_cast<size_t>(lag)] = sum / (static_cast<double>(limit) * (energy / static_cast<double>(N)));
    }

    // Comb-reinforced tempo salience with gentle perceptual prior around 115 BPM
    double bestScore = -1.0;
    int bestLag = minLag;
    double scoreSum = 0.0;
    int scoreCount = 0;

    std::vector<double> scores(static_cast<size_t>(maxLag + 1), 0.0);
    for (int lag = minLag; lag <= maxLag; ++lag) {
        const double bpm = 60.0 * fps / static_cast<double>(lag);
        // Log-Gaussian perceptual prior centered at 115 BPM (avoids half/double octave drift)
        const double logDist = std::log2(bpm / 115.0);
        const double prior = std::exp(-0.5 * (logDist / 0.72) * (logDist / 0.72));

        double comb = acf[static_cast<size_t>(lag)];
        if (lag * 2 <= acfMax)
            comb += 0.45 * acf[static_cast<size_t>(lag * 2)];
        if (lag / 2 >= 2)
            comb += 0.20 * acf[static_cast<size_t>(lag / 2)];

        const double score = comb * (0.55 + 0.45 * prior);
        scores[static_cast<size_t>(lag)] = score;
        scoreSum += std::max(0.0, score);
        ++scoreCount;

        if (score > bestScore) {
            bestScore = score;
            bestLag = lag;
        }
    }

    // Parabolic sub-frame refinement around bestLag
    double refinedLag = static_cast<double>(bestLag);
    if (bestLag > minLag && bestLag < maxLag) {
        const double y0 = scores[static_cast<size_t>(bestLag - 1)];
        const double y1 = scores[static_cast<size_t>(bestLag)];
        const double y2 = scores[static_cast<size_t>(bestLag + 1)];
        const double denom = (y0 - 2.0 * y1 + y2);
        if (std::abs(denom) > 1e-9) {
            const double delta = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
            refinedLag += delta;
        }
    }

    const double rawBpm = 60.0 * fps / std::max(1.0, refinedLag);
    // Round cleanly to 0.5 BPM for musician-friendly readout
    const double roundedBpm = std::round(rawBpm * 2.0) * 0.5;

    if (outConfidence != nullptr && scoreCount > 0) {
        const double avgScore = std::max(1e-6, scoreSum / static_cast<double>(scoreCount));
        *outConfidence = static_cast<float>(std::clamp((bestScore / avgScore - 1.0) / 3.0, 0.0, 1.0));
    }

    return std::clamp(roundedBpm, 60.0, 190.0);
}

std::vector<TransientCandidate> TransientDetector::filterBySensitivity(
    const std::vector<TransientCandidate>& allCandidates,
    float sensitivity) {
    const float clamped = std::clamp(sensitivity, 0.0f, 1.0f);
    // Sensitivity 0.0 -> threshold 0.96 (only strongest downbeats)
    // Sensitivity 0.55 -> threshold 0.44 (clean musical attacks)
    // Sensitivity 1.0 -> threshold 0.02 (all subtle fingerpicks & ghost notes)
    const float confThreshold = 0.96f - clamped * 0.94f;

    std::vector<TransientCandidate> filtered;
    filtered.reserve(allCandidates.size());
    for (const auto& c : allCandidates) {
        if (c.confidence >= confThreshold)
            filtered.push_back(c);
    }
    return filtered;
}

} // namespace flexwarp
