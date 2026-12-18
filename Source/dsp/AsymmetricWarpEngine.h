#pragma once

#include "WarpTypes.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace flexwarp {

/**
 * Attack-protected Asymmetric Hybrid Warp Engine with incremental segment caching.
 *
 * - Lengthening (dst > src):
 *     Protects the initial note attack at raw 1.0x speed, then smoothly stretches
 *     only the sustained harmonic body using Signalsmith Stretch (polyphonic
 *     phase-locked phase vocoder).
 *
 * - Shortening (dst < src):
 *     Protects the initial note attack at raw 1.0x speed, then blends gentle
 *     elastic compression (capped at maxNaturalCompressRatio so guitar never
 *     sounds robotic) with a phase/correlation-aligned equal-power crossfade trim
 *     that preserves the natural release tail into the next note.
 *
 * - Zero-CPU playback via segment caching:
 *     Only the two segments adjacent to a moved warp marker are re-rendered;
 *     unchanged segments are copied bit-exact from cache.
 */
class AsymmetricWarpEngine {
public:
    struct RenderStats {
        int totalSegments = 0;
        int renderedSegments = 0;
        int cachedSegments = 0;
        double renderTimeMs = 0.0;
    };

    AsymmetricWarpEngine() = default;

    void clearCache();

    /**
     * Render the full warped output buffer from sourceAudio and sorted warpMarkers.
     * Reuses cached segments whose source/target spans and settings have not changed.
     */
    juce::AudioBuffer<float> render(const juce::AudioBuffer<float>& sourceAudio,
                                    double sampleRate,
                                    const std::vector<WarpMarker>& markers,
                                    const WarpSettings& settings,
                                    uint64_t sourceVersionId,
                                    RenderStats* outStats = nullptr);

    // Compute the elastic vs trim split ratio for shortening (exposed for unit tests & UI readout)
    static float computeShortenElasticRatio(float totalRatio,
                                            float shortenBlend,
                                            float maxNaturalCompressRatio);

private:
    struct SegmentKey {
        uint64_t sourceVersionId = 0;
        int64_t srcBegin = 0;
        int64_t srcEnd = 0;
        int64_t dstLen = 0;
        int64_t attackSamples = 0;
        int shortenBlendQ = 0;
        int maxCompressQ = 0;
        int xfadeQ = 0;
        bool preserveAttack = true;

        bool operator==(const SegmentKey& o) const noexcept {
            return sourceVersionId == o.sourceVersionId &&
                   srcBegin == o.srcBegin &&
                   srcEnd == o.srcEnd &&
                   dstLen == o.dstLen &&
                   attackSamples == o.attackSamples &&
                   shortenBlendQ == o.shortenBlendQ &&
                   maxCompressQ == o.maxCompressQ &&
                   xfadeQ == o.xfadeQ &&
                   preserveAttack == o.preserveAttack;
        }
    };

    struct SegmentKeyHash {
        size_t operator()(const SegmentKey& k) const noexcept {
            uint64_t h = 14695981039346656037ULL;
            auto mix = [&](uint64_t v) {
                h ^= v;
                h *= 1099511628211ULL;
            };
            mix(k.sourceVersionId);
            mix(static_cast<uint64_t>(k.srcBegin));
            mix(static_cast<uint64_t>(k.srcEnd));
            mix(static_cast<uint64_t>(k.dstLen));
            mix(static_cast<uint64_t>(k.attackSamples));
            mix(static_cast<uint64_t>(k.shortenBlendQ));
            mix(static_cast<uint64_t>(k.maxCompressQ));
            mix(static_cast<uint64_t>(k.xfadeQ));
            mix(k.preserveAttack ? 1ULL : 0ULL);
            return static_cast<size_t>(h);
        }
    };

    juce::AudioBuffer<float> renderSingleSegment(const juce::AudioBuffer<float>& sourceAudio,
                                                 double sampleRate,
                                                 int64_t srcBegin,
                                                 int64_t srcEnd,
                                                 int64_t dstLen,
                                                 int64_t attackSamples,
                                                 const WarpSettings& settings) const;

    static juce::AudioBuffer<float> stretchRegionWithContext(const juce::AudioBuffer<float>& sourceAudio,
                                                             double sampleRate,
                                                             int64_t srcBegin,
                                                             int64_t srcEnd,
                                                             int64_t dstLen);

    static juce::AudioBuffer<float> trimRegionWithPhaseAlign(const juce::AudioBuffer<float>& input,
                                                             int64_t dstLen,
                                                             int crossfadeSamples,
                                                             double sampleRate);

    std::unordered_map<SegmentKey, juce::AudioBuffer<float>, SegmentKeyHash> segmentCache;
};

} // namespace flexwarp
