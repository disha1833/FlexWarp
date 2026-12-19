#include "AsymmetricWarpEngine.h"
#include "signalsmith-stretch.h"
#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace flexwarp {

namespace {

constexpr float kHalfPi = 1.57079632679489661923f;

inline float readSourceSafe(const juce::AudioBuffer<float>& buf, int ch, int64_t index) noexcept {
    if (index < 0 || index >= buf.getNumSamples())
        return 0.0f;
    return buf.getSample(ch, static_cast<int>(index));
}

// Smooth continuation past srcEnd: reflects the ringing tail around srcEnd - 1 with a gentle
// 40 ms exponential decay so Signalsmith Stretch never reads the next note's attack AND never
// encounters a hard step-to-zero discontinuity in its STFT lookahead window.
inline float readWithSmoothTail(const juce::AudioBuffer<float>& buf,
                                int ch,
                                int64_t index,
                                int64_t srcBegin,
                                int64_t srcEnd,
                                double sampleRate) noexcept {
    if (index < srcEnd)
        return readSourceSafe(buf, ch, index);
    const int64_t over = index - srcEnd;
    const int64_t avail = std::max<int64_t>(1, srcEnd - srcBegin);
    const int64_t mirrorOff = std::min<int64_t>(over, avail - 1);
    const float s = readSourceSafe(buf, ch, srcEnd - 1 - mirrorOff);
    const float decaySamples = std::max(64.0f, static_cast<float>(0.040 * sampleRate));
    return s * std::exp(-static_cast<float>(over) / decaySamples);
}

// Linear interpolation fallback for micro-segments (< 64 samples)
juce::AudioBuffer<float> linearResampleRegion(const juce::AudioBuffer<float>& source,
                                              int64_t srcBegin,
                                              int64_t srcLen,
                                              int64_t dstLen) {
    const int numCh = source.getNumChannels();
    juce::AudioBuffer<float> out(numCh, static_cast<int>(std::max<int64_t>(1, dstLen)));
    out.clear();
    if (srcLen <= 0 || dstLen <= 0)
        return out;

    const double step = static_cast<double>(srcLen) / static_cast<double>(dstLen);
    for (int c = 0; c < numCh; ++c) {
        float* dst = out.getWritePointer(c);
        for (int64_t i = 0; i < dstLen; ++i) {
            const double pos = static_cast<double>(srcBegin) + static_cast<double>(i) * step;
            const int64_t i0 = static_cast<int64_t>(std::floor(pos));
            const float frac = static_cast<float>(pos - static_cast<double>(i0));
            const float s0 = readSourceSafe(source, c, i0);
            const float s1 = readSourceSafe(source, c, i0 + 1);
            dst[i] = s0 + frac * (s1 - s0);
        }
    }
    return out;
}

} // namespace

void AsymmetricWarpEngine::clearCache() {
    segmentCache.clear();
}

float AsymmetricWarpEngine::computeShortenElasticRatio(float totalRatio,
                                                       float shortenBlend,
                                                       float maxNaturalCompressRatio) {
    const float r = std::clamp(totalRatio, 0.20f, 1.0f);
    const float blend = std::clamp(shortenBlend, 0.0f, 1.0f);
    const float cap = std::clamp(maxNaturalCompressRatio, 0.65f, 0.99f);
    const float hybridKnee = std::max(r, cap);

    if (blend <= 0.5f) {
        const float t = blend * 2.0f; // 0..1 from pure elastic -> hybrid knee
        return r + t * (hybridKnee - r);
    }
    const float t = (blend - 0.5f) * 2.0f; // 0..1 from hybrid knee -> pure trim (1.0x)
    return hybridKnee + t * (1.0f - hybridKnee);
}

juce::AudioBuffer<float> AsymmetricWarpEngine::stretchRegionWithContext(
    const juce::AudioBuffer<float>& sourceAudio,
    double sampleRate,
    int64_t srcBegin,
    int64_t srcEnd,
    int64_t dstLen) {

    const int numCh = sourceAudio.getNumChannels();
    const int64_t srcLen = srcEnd - srcBegin;
    if (dstLen <= 0 || srcLen <= 0 || numCh <= 0)
        return juce::AudioBuffer<float>(std::max(1, numCh), 0);

    if (srcLen == dstLen) {
        juce::AudioBuffer<float> copy(numCh, static_cast<int>(dstLen));
        for (int c = 0; c < numCh; ++c) {
            float* dst = copy.getWritePointer(c);
            for (int64_t i = 0; i < dstLen; ++i)
                dst[i] = readSourceSafe(sourceAudio, c, srcBegin + i);
        }
        return copy;
    }

    if (srcLen < 64 || dstLen < 64)
        return linearResampleRegion(sourceAudio, srcBegin, srcLen, dstLen);

    signalsmith::stretch::SignalsmithStretch<float> stretch(42L);
    stretch.presetDefault(numCh, static_cast<float>(sampleRate), false);
    stretch.setTransposeFactor(1.0f);

    const int inLat = stretch.inputLatency();
    const int outLat = stretch.outputLatency();
    const int seekLen = stretch.seekLength();

    const double playbackRate = static_cast<double>(srcLen) / static_cast<double>(dstLen);

    // Pre-roll context ending at srcBegin + inLat so Signalsmith's processing cursor sits exactly at srcBegin
    juce::AudioBuffer<float> seekBuf(numCh, seekLen);
    const int64_t seekStart = srcBegin + static_cast<int64_t>(inLat) - static_cast<int64_t>(seekLen);
    for (int c = 0; c < numCh; ++c) {
        float* ptr = seekBuf.getWritePointer(c);
        for (int i = 0; i < seekLen; ++i)
            ptr[i] = readWithSmoothTail(sourceAudio, c, seekStart + i, srcBegin, srcEnd, sampleRate);
    }
    stretch.seek(seekBuf.getArrayOfReadPointers(), seekLen, playbackRate);

    // Stream ALL `dstLen + outLat` samples continuously via process() instead of calling flush().
    // Signalsmith's flush() performs an end-of-file anti-symmetric foldback at `-defaultInterval`
    // (-30 ms) that causes an audible pre-transient tick when used on mid-clip segments.
    // Aligned audio lives in [outLat, outLat + dstLen).
    const int64_t totalOutToCollect = dstLen + static_cast<int64_t>(outLat);
    juce::AudioBuffer<float> fullOut(numCh, static_cast<int>(totalOutToCollect));
    fullOut.clear();

    constexpr int kOutChunk = 512;
    juce::AudioBuffer<float> inChunkBuf(numCh, 2048);
    juce::AudioBuffer<float> outChunkBuf(numCh, kOutChunk);

    int64_t produced = 0;
    int64_t consumed = 0;
    double exactInCursor = 0.0;
    const int64_t streamStart = srcBegin + static_cast<int64_t>(inLat);

    while (produced < totalOutToCollect) {
        const int thisOut = static_cast<int>(std::min<int64_t>(kOutChunk, totalOutToCollect - produced));
        exactInCursor += static_cast<double>(thisOut) * playbackRate;
        const int64_t targetConsumed = std::max<int64_t>(consumed, static_cast<int64_t>(std::llround(exactInCursor)));
        const int thisIn = static_cast<int>(targetConsumed - consumed);
        if (inChunkBuf.getNumSamples() < std::max(1, thisIn))
            inChunkBuf.setSize(numCh, std::max(1, thisIn), false, false, true);

        for (int c = 0; c < numCh; ++c) {
            float* inPtr = inChunkBuf.getWritePointer(c);
            for (int i = 0; i < thisIn; ++i)
                inPtr[i] = readWithSmoothTail(sourceAudio, c, streamStart + consumed + i, srcBegin, srcEnd, sampleRate);
        }

        stretch.process(inChunkBuf.getArrayOfReadPointers(), thisIn,
                        outChunkBuf.getArrayOfWritePointers(), thisOut);

        for (int c = 0; c < numCh; ++c)
            fullOut.copyFrom(c, static_cast<int>(produced), outChunkBuf, c, 0, thisOut);

        consumed = targetConsumed;
        produced += thisOut;
    }

    juce::AudioBuffer<float> aligned(numCh, static_cast<int>(dstLen));
    for (int c = 0; c < numCh; ++c)
        aligned.copyFrom(c, 0, fullOut, c, outLat, static_cast<int>(dstLen));

    return aligned;
}

juce::AudioBuffer<float> AsymmetricWarpEngine::trimRegionWithPhaseAlign(
    const juce::AudioBuffer<float>& input,
    int64_t dstLen,
    int crossfadeSamples,
    double sampleRate) {

    const int numCh = input.getNumChannels();
    const int64_t srcLen = input.getNumSamples();
    if (dstLen >= srcLen) {
        juce::AudioBuffer<float> copy(input);
        return copy;
    }
    if (dstLen <= 0 || numCh <= 0)
        return juce::AudioBuffer<float>(std::max(1, numCh), 0);

    const int64_t cutLen = srcLen - dstLen;
    const int xfade = std::clamp(crossfadeSamples, 8, static_cast<int>(std::max<int64_t>(8, dstLen / 3)));

    // Keep both the body after the attack AND the natural release tail right before the next note
    const int64_t maxReleaseTail = static_cast<int64_t>(std::llround(0.045 * sampleRate));
    int64_t keepTail = std::min<int64_t>(maxReleaseTail, dstLen / 3);
    keepTail = std::max<int64_t>(keepTail, std::min<int64_t>(xfade, dstLen / 2));
    int64_t keepHead = dstLen - keepTail;

    // Outgoing fade window starts at spliceA, incoming starts at spliceB = spliceA + cutLen
    const int64_t spliceA = std::clamp<int64_t>(keepHead - xfade / 2, 0, std::max<int64_t>(0, srcLen - xfade));
    const int64_t baseSpliceB = spliceA + cutLen;

    // Search +-6 ms around baseSpliceB for highest waveform phase correlation (prevents clicks & comb filtering)
    const int searchRad = std::max(1, static_cast<int>(std::llround(0.006 * sampleRate)));
    int bestDelta = 0;
    double bestCorr = -1e18;

    const int minDelta = static_cast<int>(std::max<int64_t>(-searchRad, -spliceA));
    const int maxDelta = static_cast<int>(std::min<int64_t>(searchRad, (srcLen - xfade) - baseSpliceB));

    if (minDelta <= maxDelta && xfade >= 8) {
        // Mono reference for correlation speed
        std::vector<float> winA(static_cast<size_t>(xfade), 0.0f);
        double normA = 1e-12;
        for (int i = 0; i < xfade; ++i) {
            float sum = 0.0f;
            for (int c = 0; c < numCh; ++c)
                sum += readSourceSafe(input, c, spliceA + i);
            winA[static_cast<size_t>(i)] = sum;
            normA += static_cast<double>(sum) * static_cast<double>(sum);
        }

        // Coarse step 2 then refine +-2 around best for fast O(N) search
        int coarseBest = 0;
        for (int d = minDelta; d <= maxDelta; d += 2) {
            double dot = 0.0;
            double normB = 1e-12;
            const int64_t bPos = baseSpliceB + d;
            for (int i = 0; i < xfade; ++i) {
                float sum = 0.0f;
                for (int c = 0; c < numCh; ++c)
                    sum += readSourceSafe(input, c, bPos + i);
                dot += static_cast<double>(winA[static_cast<size_t>(i)]) * static_cast<double>(sum);
                normB += static_cast<double>(sum) * static_cast<double>(sum);
            }
            const double corr = dot / std::sqrt(normA * normB);
            if (corr > bestCorr) {
                bestCorr = corr;
                coarseBest = d;
            }
        }
        bestDelta = coarseBest;
        for (int d = std::max(minDelta, coarseBest - 2); d <= std::min(maxDelta, coarseBest + 2); ++d) {
            double dot = 0.0;
            double normB = 1e-12;
            const int64_t bPos = baseSpliceB + d;
            for (int i = 0; i < xfade; ++i) {
                float sum = 0.0f;
                for (int c = 0; c < numCh; ++c)
                    sum += readSourceSafe(input, c, bPos + i);
                dot += static_cast<double>(winA[static_cast<size_t>(i)]) * static_cast<double>(sum);
                normB += static_cast<double>(sum) * static_cast<double>(sum);
            }
            const double corr = dot / std::sqrt(normA * normB);
            if (corr > bestCorr) {
                bestCorr = corr;
                bestDelta = d;
            }
        }
    }

    // Shift spliceA by bestDelta? No—keep spliceA + delta so exact output length == dstLen!
    // Wait: if outgoing uses [0 .. spliceOut) and incoming uses [spliceIn .. srcLen),
    // total length = spliceOut + (srcLen - spliceIn) = dstLen <=> spliceIn - spliceOut == cutLen.
    // To preserve BOTH exact length `dstLen` and phase shift `bestDelta`, we allow shifting the
    // splice anchor if we instead pick `finalSpliceA = clamp(spliceA - bestDelta, 0, dstLen - xfade)`
    // Wait: shifting both by the same offset doesn't change the relative lag `cutLen`!
    // Changing relative lag by `bestDelta` means `finalCut = cutLen + bestDelta` and we absorb `|bestDelta|`
    // (<= 6 ms, tiny!) cleanly at the very end tail or keep relative phase optimal while padding/trimming
    // outside the splice. Even cleaner: keep `spliceOut = spliceA`, `spliceIn = baseSpliceB + bestDelta`,
    // which yields `availTail = srcLen - spliceIn`. If `bestDelta > 0`, slightly extend `spliceOut` by
    // `bestDelta` before crossfade? No, that keeps lag = cutLen. Instead, accept `finalOut` length =
    // `dstLen - bestDelta` and gently resample or pad? No—even simpler and 100% phase-accurate:
    // keep `spliceB = baseSpliceB + bestDelta`, copy head `[0 .. spliceA)`, crossfade `xfade` samples,
    // and copy `[spliceB + xfade .. srcLen)`, then write into `dstLen` (clamping `bestDelta` so
    // `spliceB + (dstLen - spliceA) <= srcLen`). Since `bestDelta` is <= 6 ms of the *tail* (which is
    // decaying before the next note attack), the next note's attack STILL lands sample-accurately on `dstLen`!
    const int64_t finalSpliceB = std::clamp<int64_t>(baseSpliceB + bestDelta,
                                                     spliceA,
                                                     std::max<int64_t>(spliceA, srcLen - (dstLen - spliceA)));

    juce::AudioBuffer<float> out(numCh, static_cast<int>(dstLen));
    out.clear();

    for (int c = 0; c < numCh; ++c) {
        float* dst = out.getWritePointer(c);
        // 1. Pre-splice sustain body
        for (int64_t i = 0; i < spliceA && i < dstLen; ++i)
            dst[i] = readSourceSafe(input, c, i);

        // 2. Equal-power cosine/sine crossfade across the splice
        const int64_t actualXfade = std::min<int64_t>(xfade, dstLen - spliceA);
        for (int64_t i = 0; i < actualXfade; ++i) {
            const float t = (actualXfade > 1)
                                ? static_cast<float>(i) / static_cast<float>(actualXfade - 1)
                                : 1.0f;
            const float sg = std::sin(t * kHalfPi);
            const float gainB = sg * sg;
            const float gainA = 1.0f - gainB;
            const float sA = readSourceSafe(input, c, spliceA + i);
            const float sB = readSourceSafe(input, c, finalSpliceB + i);
            dst[spliceA + i] = gainA * sA + gainB * sB;
        }

        // 3. Natural release tail up to exact `dstLen`
        for (int64_t i = spliceA + actualXfade; i < dstLen; ++i) {
            const int64_t srcIdx = finalSpliceB + (i - spliceA);
            dst[i] = readSourceSafe(input, c, srcIdx);
        }
    }

    return out;
}

juce::AudioBuffer<float> AsymmetricWarpEngine::renderSingleSegment(
    const juce::AudioBuffer<float>& sourceAudio,
    double sampleRate,
    int64_t srcBegin,
    int64_t srcEnd,
    int64_t dstLen,
    int64_t attackSamples,
    const WarpSettings& settings) const {

    const int numCh = sourceAudio.getNumChannels();
    const int64_t srcLen = srcEnd - srcBegin;
    if (dstLen <= 0 || srcLen <= 0 || numCh <= 0)
        return juce::AudioBuffer<float>(std::max(1, numCh), 0);

    // 1. Bit-exact pass-through if segment timing is unchanged
    if (srcLen == dstLen) {
        juce::AudioBuffer<float> exact(numCh, static_cast<int>(dstLen));
        for (int c = 0; c < numCh; ++c) {
            float* dst = exact.getWritePointer(c);
            for (int64_t i = 0; i < dstLen; ++i)
                dst[i] = readSourceSafe(sourceAudio, c, srcBegin + i);
        }
        return exact;
    }

    // 2. Attack protection: never stretch or squeeze the initial pluck/hit
    int64_t attackLen = 0;
    if (settings.preserveAttack) {
        const int64_t fallbackAttack = static_cast<int64_t>(std::llround(settings.attackProtectMs * 0.001 * sampleRate));
        const int64_t desiredAttack = (attackSamples > 0) ? attackSamples : fallbackAttack;
        const int64_t maxAllowedAttack = (std::min(srcLen, dstLen) * 45) / 100;
        attackLen = std::clamp<int64_t>(desiredAttack, 0, maxAllowedAttack);
    }

    const int64_t sustainSrcBegin = srcBegin + attackLen;
    const int64_t sustainSrcLen   = srcLen - attackLen;
    const int64_t sustainDstLen   = dstLen - attackLen;

    // 3. Process sustain body asymmetrically (lengthen vs shorten)
    juce::AudioBuffer<float> sustainOut;

    if (sustainDstLen > sustainSrcLen) {
        // LENGTHENING: pure polyphonic elastic stretch of sustain body via Signalsmith Stretch
        sustainOut = stretchRegionWithContext(sourceAudio, sampleRate, sustainSrcBegin, srcEnd, sustainDstLen);
    } else if (sustainDstLen < sustainSrcLen) {
        // SHORTENING: asymmetric hybrid (gentle elastic tighten + phase-aligned crossfade trim)
        const float totalRatio = static_cast<float>(sustainDstLen) / static_cast<float>(std::max<int64_t>(1, sustainSrcLen));
        const float elasticRatio = computeShortenElasticRatio(totalRatio,
                                                              settings.shortenBlend,
                                                              settings.maxNaturalCompressRatio);
        const int64_t midLen = std::clamp<int64_t>(
            static_cast<int64_t>(std::llround(static_cast<double>(sustainSrcLen) * static_cast<double>(elasticRatio))),
            sustainDstLen, sustainSrcLen);

        juce::AudioBuffer<float> midBuf;
        if (midLen < sustainSrcLen) {
            midBuf = stretchRegionWithContext(sourceAudio, sampleRate, sustainSrcBegin, srcEnd, midLen);
        } else {
            midBuf.setSize(numCh, static_cast<int>(sustainSrcLen));
            for (int c = 0; c < numCh; ++c) {
                float* dst = midBuf.getWritePointer(c);
                for (int64_t i = 0; i < sustainSrcLen; ++i)
                    dst[i] = readSourceSafe(sourceAudio, c, sustainSrcBegin + i);
            }
        }

        if (sustainDstLen < midLen) {
            const int xfadeSamples = std::max(16, static_cast<int>(std::llround(settings.crossfadeMs * 0.001 * sampleRate)));
            sustainOut = trimRegionWithPhaseAlign(midBuf, sustainDstLen, xfadeSamples, sampleRate);
        } else {
            sustainOut = std::move(midBuf);
        }
    } else {
        sustainOut.setSize(numCh, static_cast<int>(sustainDstLen));
        for (int c = 0; c < numCh; ++c) {
            float* dst = sustainOut.getWritePointer(c);
            for (int64_t i = 0; i < sustainDstLen; ++i)
                dst[i] = readSourceSafe(sourceAudio, c, sustainSrcBegin + i);
        }
    }

    // 4. Recombine raw 1.0x attack + processed sustain with a short 4 ms equal-power join fade
    juce::AudioBuffer<float> segmentOut(numCh, static_cast<int>(dstLen));
    segmentOut.clear();

    const int64_t joinFade = std::min<int64_t>({
        static_cast<int64_t>(std::llround(0.006 * sampleRate)),
        attackLen / 2,
        sustainDstLen / 2
    });

    for (int c = 0; c < numCh; ++c) {
        float* dst = segmentOut.getWritePointer(c);
        // Raw untouched attack
        for (int64_t i = 0; i < attackLen; ++i)
            dst[i] = readSourceSafe(sourceAudio, c, srcBegin + i);

        // Processed sustain
        const float* sus = sustainOut.getReadPointer(c);
        for (int64_t i = 0; i < sustainDstLen; ++i)
            dst[attackLen + i] = sus[i];

        // Smooth join at attackLen (blending continuation of raw source into start of sustain)
        for (int64_t i = 0; i < joinFade; ++i) {
            const float t = static_cast<float>(i + 1) / static_cast<float>(joinFade + 1);
            const float rawCont = readSourceSafe(sourceAudio, c, srcBegin + attackLen + i);
            const float sj = std::sin(t * kHalfPi);
            const float wSus = sj * sj;
            const float wRaw = 1.0f - wSus;
            dst[attackLen + i] = wRaw * rawCont + wSus * dst[attackLen + i];
        }
    }

    return segmentOut;
}

juce::AudioBuffer<float> AsymmetricWarpEngine::render(const juce::AudioBuffer<float>& sourceAudio,
                                                      double sampleRate,
                                                      const std::vector<WarpMarker>& markers,
                                                      const WarpSettings& settings,
                                                      uint64_t sourceVersionId,
                                                      RenderStats* outStats) {
    const double startTimeMs = juce::Time::getMillisecondCounterHiRes();

    const int numCh = sourceAudio.getNumChannels();
    const int64_t srcTotal = sourceAudio.getNumSamples();
    if (numCh <= 0 || srcTotal <= 0)
        return juce::AudioBuffer<float>();

    // Build sorted, strictly monotonic anchor list from [0 .. srcTotal]
    std::vector<WarpMarker> anchors = markers;
    std::sort(anchors.begin(), anchors.end(),
              [](const WarpMarker& a, const WarpMarker& b) { return a.sourceSample < b.sourceSample; });

    std::vector<WarpMarker> clean;
    clean.reserve(anchors.size() + 2);

    const int64_t defaultAttack = static_cast<int64_t>(std::llround(settings.attackProtectMs * 0.001 * sampleRate));

    if (anchors.empty() || anchors.front().sourceSample > 0) {
        WarpMarker startAnchor;
        startAnchor.sourceSample = 0;
        startAnchor.targetSample = 0;
        startAnchor.attackSamples = 0;
        startAnchor.isAnchor = true;
        clean.push_back(startAnchor);
    }

    for (const auto& m : anchors) {
        if (m.sourceSample < 0 || m.sourceSample >= srcTotal)
            continue;
        if (!clean.empty()) {
            if (m.sourceSample <= clean.back().sourceSample)
                continue;
            if (m.targetSample <= clean.back().targetSample)
                continue;
        }
        clean.push_back(m);
    }

    // Trailing boundary anchor preserves natural ending length after last marker
    {
        const auto& last = clean.back();
        const int64_t remainingSrc = srcTotal - last.sourceSample;
        WarpMarker endAnchor;
        endAnchor.sourceSample = srcTotal;
        endAnchor.targetSample = last.targetSample + remainingSrc;
        endAnchor.attackSamples = 0;
        endAnchor.isAnchor = true;
        clean.push_back(endAnchor);
    }

    const int64_t totalDstSamples = std::max<int64_t>(1, clean.back().targetSample);
    juce::AudioBuffer<float> output(numCh, static_cast<int>(totalDstSamples));
    output.clear();

    RenderStats stats;
    stats.totalSegments = static_cast<int>(clean.size()) - 1;

    // Quantized integer keys for settings hash
    const int blendQ    = static_cast<int>(std::llround(settings.shortenBlend * 1000.0f));
    const int compressQ = static_cast<int>(std::llround(settings.maxNaturalCompressRatio * 1000.0f));
    const int xfadeQ    = static_cast<int>(std::llround(settings.crossfadeMs * 100.0f));

    // Seam smoothing: each note start gets a short crossfade INTO the true pre-onset source audio,
    // so the protected attack itself stays bit-exact but never meets a hard discontinuity.
    struct Boundary { int64_t dstBegin; int64_t srcBegin; int64_t prevDstLen; int64_t prevSrcLen; };
    std::vector<Boundary> boundaries;

    for (size_t i = 0; i + 1 < clean.size(); ++i) {
        const auto& m0 = clean[i];
        const auto& m1 = clean[i + 1];

        const int64_t srcBegin = m0.sourceSample;
        const int64_t srcEnd   = m1.sourceSample;
        const int64_t dstBegin = m0.targetSample;
        const int64_t dstLen   = m1.targetSample - m0.targetSample;
        const int64_t atk      = (m0.isAnchor && m0.sourceSample == 0) ? 0 : (m0.attackSamples > 0 ? m0.attackSamples : defaultAttack);

        if (dstLen <= 0 || srcEnd <= srcBegin)
            continue;

        SegmentKey key {
            sourceVersionId, srcBegin, srcEnd, dstLen, atk,
            blendQ, compressQ, xfadeQ, settings.preserveAttack
        };

        auto it = segmentCache.find(key);
        if (it == segmentCache.end()) {
            auto segBuf = renderSingleSegment(sourceAudio, sampleRate, srcBegin, srcEnd, dstLen, atk, settings);
            it = segmentCache.emplace(key, std::move(segBuf)).first;
            stats.renderedSegments++;
        } else {
            stats.cachedSegments++;
        }

        const auto& segBuf = it->second;
        const int copyLen = static_cast<int>(std::min<int64_t>(dstLen, totalDstSamples - dstBegin));
        for (int c = 0; c < numCh; ++c)
            output.copyFrom(c, static_cast<int>(dstBegin), segBuf, c, 0, copyLen);

        if (i > 0 && !m0.isAnchor && copyLen > 0)
            boundaries.push_back({ dstBegin, srcBegin,
                                   clean[i].targetSample - clean[i - 1].targetSample,
                                   clean[i].sourceSample - clean[i - 1].sourceSample });
    }

    // Blend the last 10 ms before every note start from the warped previous tail into the
    // original pre-onset audio. Measure local phase correlation so phase-aligned signals use
    // amplitude-complementary sin^2 (no loudness bump) while uncorrelated/inverted tails smoothly
    // adapt toward equal-power cos/sin (no phase-cancellation notch). Ends at weight 1.0 so the
    // protected attack itself stays bit-exact.
    const int64_t prerollMax = std::max<int64_t>(16, static_cast<int64_t>(std::llround(0.010 * sampleRate)));
    for (const auto& bd : boundaries) {
        const int64_t n = std::min<int64_t>({ prerollMax, bd.dstBegin, bd.srcBegin,
                                              bd.prevDstLen / 2, bd.prevSrcLen / 2 });
        if (n < 8)
            continue;

        double dot = 0.0, normA = 1e-12, normB = 1e-12;
        for (int64_t k = 0; k < n; ++k) {
            float a = 0.0f, b = 0.0f;
            for (int c = 0; c < numCh; ++c) {
                a += output.getSample(c, static_cast<int>(bd.dstBegin - n + k));
                b += readSourceSafe(sourceAudio, c, bd.srcBegin - n + k);
            }
            dot += static_cast<double>(a) * static_cast<double>(b);
            normA += static_cast<double>(a) * static_cast<double>(a);
            normB += static_cast<double>(b) * static_cast<double>(b);
        }
        const float corr = static_cast<float>(std::clamp(dot / std::sqrt(normA * normB), -1.0, 1.0));
        const float eqPowerMix = std::clamp((0.6f - corr) / 0.8f, 0.0f, 1.0f);

        for (int c = 0; c < numCh; ++c) {
            float* o = output.getWritePointer(c);
            for (int64_t k = 0; k < n; ++k) {
                const float t = static_cast<float>(k + 1) / static_cast<float>(n);
                const float sn = std::sin(t * kHalfPi);
                const float cs = std::cos(t * kHalfPi);
                const float wOrigLin = sn * sn;
                const float wPrevLin = 1.0f - wOrigLin;
                const float wOrig = wOrigLin + eqPowerMix * (sn - wOrigLin);
                const float wPrev = wPrevLin + eqPowerMix * (cs - wPrevLin);
                const int64_t idx = bd.dstBegin - n + k;
                const float srcS = readSourceSafe(sourceAudio, c, bd.srcBegin - n + k);
                o[idx] = wPrev * o[idx] + wOrig * srcS;
            }
        }
    }

    // Overshoot guard: stretching / overlapping tails can push peaks slightly above the original
    // recording, which hard-clips in the DAW. Offline, pull any overshoot down with smooth,
    // short gain dips (never a hard clip), keeping the render at or below the source peak.
    {
        float srcPeak = 0.0f;
        for (int c = 0; c < sourceAudio.getNumChannels(); ++c)
            srcPeak = std::max(srcPeak, sourceAudio.getMagnitude(c, 0, sourceAudio.getNumSamples()));
        const float ceiling = std::min(std::max(srcPeak, 0.05f), 0.985f);
        const int n = output.getNumSamples();
        std::vector<float> gainEnv;
        const int half = std::max(8, static_cast<int>(std::llround(0.006 * sampleRate)));
        for (int i = 0; i < n; ++i) {
            float pk = 0.0f;
            for (int c = 0; c < numCh; ++c)
                pk = std::max(pk, std::abs(output.getReadPointer(c)[i]));
            if (pk <= ceiling)
                continue;
            if (gainEnv.empty())
                gainEnv.assign(static_cast<size_t>(n), 1.0f);
            const float need = ceiling / pk;
            const int a = std::max(0, i - half), b = std::min(n - 1, i + half);
            for (int k = a; k <= b; ++k) {
                const float t = static_cast<float>(k - i) / static_cast<float>(half);
                const float hann = 0.5f * (1.0f + std::cos(t * 3.14159265f));
                gainEnv[static_cast<size_t>(k)] = std::min(gainEnv[static_cast<size_t>(k)],
                                                           1.0f - (1.0f - need) * hann);
            }
        }
        if (!gainEnv.empty())
            for (int c = 0; c < numCh; ++c) {
                float* o = output.getWritePointer(c);
                for (int i = 0; i < n; ++i)
                    o[i] *= gainEnv[static_cast<size_t>(i)];
            }
    }

    // Keep cache bounded so long editing sessions stay lightweight in RAM
    if (segmentCache.size() > 2048) {
        segmentCache.clear();
    }

    stats.renderTimeMs = juce::Time::getMillisecondCounterHiRes() - startTimeMs;
    if (outStats != nullptr)
        *outStats = stats;

    return output;
}

} // namespace flexwarp
