#include "WaveformTimeline.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace flexwarp {

WaveformTimeline::WaveformTimeline(FlexWarpProcessor& p)
    : processor(p) {
    setOpaque(true);
}

void WaveformTimeline::setReferenceDisplayMode(ReferenceDisplayMode mode) {
    refDisplayMode = mode;
    cacheDirty = true;
    repaint();
}

void WaveformTimeline::resetZoom() {
    viewStartSample = 0.0;
    viewLengthSamples = static_cast<double>(std::max<int64_t>(44100, getTimelineTotalSamples()));
    autoFitPending = false;
    cacheDirty = true;
    repaint();
}

juce::Rectangle<int> WaveformTimeline::getRulerBounds() const {
    return getLocalBounds().removeFromTop(kRulerHeight);
}

juce::Rectangle<int> WaveformTimeline::getRefHintBounds() const {
    if (!showRefDropHint)
        return {};
    if (!processor.hasTargetClip() || processor.hasReferenceClip())
        return {};
    return getLocalBounds().withTrimmedTop(kRulerHeight).removeFromTop(kRefHintHeight);
}

juce::Rectangle<int> WaveformTimeline::getRefLaneBounds() const {
    auto body = getLocalBounds().withTrimmedTop(kRulerHeight);
    if (!processor.hasReferenceClip() || refDisplayMode == ReferenceDisplayMode::GhostOverlay)
        return {};
    return body.removeFromTop(std::max(72, body.getHeight() / 3));
}

juce::Rectangle<int> WaveformTimeline::getMainLaneBounds() const {
    auto body = getLocalBounds().withTrimmedTop(kRulerHeight);
    auto refBounds = getRefLaneBounds();
    if (!refBounds.isEmpty()) {
        body.removeFromTop(refBounds.getHeight());
    } else {
        auto hintBounds = getRefHintBounds();
        if (!hintBounds.isEmpty())
            body.removeFromTop(hintBounds.getHeight());
    }
    return body;
}

std::pair<juce::Rectangle<int>, juce::Rectangle<int>> WaveformTimeline::getStartDropCardBounds() const {
    auto area = getLocalBounds().reduced(36, 36);
    const int cardW = std::min(430, (area.getWidth() - 24) / 2);
    const int cardH = std::min(260, area.getHeight() - 68);
    const int totalW = cardW * 2 + 24;
    const int startX = area.getCentreX() - totalW / 2;
    const int startY = area.getCentreY() - cardH / 2;

    juce::Rectangle<int> card1(startX, startY, cardW, cardH);
    juce::Rectangle<int> card2(startX + cardW + 24, startY, cardW, cardH);
    return { card1, card2 };
}

juce::Rectangle<int> WaveformTimeline::getStartPasteButtonBounds() const {
    const auto [card1, card2] = getStartDropCardBounds();
    const int w = 280;
    const int h = 30;
    return { getWidth() / 2 - w / 2, std::min(getHeight() - h - 10, card1.getBottom() + 14), w, h };
}

int64_t WaveformTimeline::getTimelineTotalSamples() const {
    int64_t len = 0;
    if (auto w = processor.getWarpedClipSnapshot())
        len = std::max<int64_t>(len, w->buffer.getNumSamples());
    if (auto t = processor.getTargetClipSnapshot())
        len = std::max<int64_t>(len, t->buffer.getNumSamples());
    if (auto r = processor.getReferenceClipSnapshot())
        len = std::max<int64_t>(len, r->buffer.getNumSamples());
    const double sr = processor.getCurrentSampleRateSafe();
    return std::max<int64_t>(len, static_cast<int64_t>(sr * 4.0));
}

double WaveformTimeline::sampleToX(int64_t sample) const {
    const double w = static_cast<double>(std::max(1, getWidth()));
    return ((static_cast<double>(sample) - viewStartSample) / std::max(1.0, viewLengthSamples)) * w;
}

int64_t WaveformTimeline::xToSample(float x) const {
    const double w = static_cast<double>(std::max(1, getWidth()));
    const double s = viewStartSample + (static_cast<double>(x) / w) * viewLengthSamples;
    return std::max<int64_t>(0, static_cast<int64_t>(std::llround(s)));
}

int64_t WaveformTimeline::mapSourceToWarpedSample(int64_t sourceSample,
                                                  const std::vector<WarpMarker>& markers) const {
    if (markers.empty())
        return sourceSample;

    int64_t prevSrc = 0;
    int64_t prevDst = 0;
    for (const auto& m : markers) {
        if (sourceSample <= m.sourceSample) {
            const int64_t span = std::max<int64_t>(1, m.sourceSample - prevSrc);
            const double frac = static_cast<double>(sourceSample - prevSrc) / static_cast<double>(span);
            return prevDst + static_cast<int64_t>(std::llround(frac * static_cast<double>(m.targetSample - prevDst)));
        }
        prevSrc = m.sourceSample;
        prevDst = m.targetSample;
    }
    return prevDst + (sourceSample - prevSrc);
}

int64_t WaveformTimeline::mapWarpedToSourceSample(int64_t warpedSample,
                                                  const std::vector<WarpMarker>& markers) const {
    if (markers.empty())
        return warpedSample;

    int64_t prevSrc = 0;
    int64_t prevDst = 0;
    for (const auto& m : markers) {
        if (warpedSample <= m.targetSample) {
            const int64_t span = std::max<int64_t>(1, m.targetSample - prevDst);
            const double frac = static_cast<double>(warpedSample - prevDst) / static_cast<double>(span);
            return prevSrc + static_cast<int64_t>(std::llround(frac * static_cast<double>(m.sourceSample - prevSrc)));
        }
        prevSrc = m.sourceSample;
        prevDst = m.targetSample;
    }
    return prevSrc + (warpedSample - prevDst);
}

void WaveformTimeline::resized() {
    cacheDirty = true;
    if (autoFitPending)
        resetZoom();
}

WaveformTimeline::CacheKey WaveformTimeline::buildCurrentCacheKey() const {
    const auto q = processor.getQuantizeSettings();
    const auto [lStart, lEnd] = processor.getLoopRegion();

    CacheKey k;
    k.width = getWidth();
    k.height = getHeight();
    k.uiCounter = processor.getUiChangeCounter();
    k.viewStartQ = static_cast<int64_t>(std::llround(viewStartSample));
    k.viewLenQ = static_cast<int64_t>(std::llround(viewLengthSamples));
    k.refMode = static_cast<int>(refDisplayMode);
    k.bypass = processor.getAPVTS().getRawParameterValue("bypassWarp")->load() > 0.5f;
    k.bpmQ = static_cast<int>(std::llround(q.bpm * 100.0));
    k.timeSig = static_cast<int>(q.timeSig);
    k.grid = static_cast<int>(q.grid);
    k.swingQ = static_cast<int>(std::llround(q.swing * 1000.0f));
    k.sensQ = static_cast<int>(std::llround(processor.getAPVTS().getRawParameterValue("sensitivity")->load() * 1000.0f));
    k.beat1 = q.beatOneOffsetSample;
    k.showRefHint = showRefDropHint;
    k.loopOn = processor.isLoopEnabled();
    k.loopStart = lStart;
    k.loopEnd = lEnd;
    k.activeHoverMarker = (draggedMarkerId >= 0 ? draggedMarkerId : hoveredMarkerId);
    k.activeHoverCand = hoveredCandidateIdx;
    k.activeHoverCard = hoveredStartCard;
    return k;
}

void WaveformTimeline::drawStartDropScreen(juce::Graphics& g) const {
    g.fillAll(Theme::bgDark);

    const auto [card1, card2] = getStartDropCardBounds();
    const auto refSnap = processor.getReferenceClipSnapshot();

    auto titleArea = juce::Rectangle<int>(0, std::max(10, card1.getY() - 50), getWidth(), 40);
    g.setColour(Theme::textPrimary);
    g.setFont(juce::FontOptions(18.0f, juce::Font::bold));
    g.drawText("Drop Audio to Start Quantizing", titleArea.withHeight(22), juce::Justification::centred);
    g.setColour(Theme::textMuted);
    g.setFont(juce::FontOptions(12.5f));
    g.drawText("Drag from Explorer, FL Browser, or Edison - or click a slot to browse",
               titleArea.withTrimmedTop(22), juce::Justification::centred);

    auto drawCard = [&](juce::Rectangle<int> rect,
                        const juce::String& stepBadge,
                        const juce::String& heading,
                        const juce::String& subtitle,
                        const juce::String& footerHint,
                        juce::Colour accent,
                        bool hovered,
                        bool dragTarget,
                        bool loaded,
                        const juce::String& loadedName) {
        auto rf = rect.toFloat();
        g.setColour(dragTarget ? accent.withAlpha(0.16f)
                               : (hovered ? Theme::controlBg.withAlpha(0.9f) : Theme::panelBg));
        g.fillRoundedRectangle(rf, 12.0f);

        g.setColour((dragTarget || hovered || loaded) ? accent.withAlpha(0.9f) : Theme::border);
        if (dragTarget || hovered || loaded) {
            g.drawRoundedRectangle(rf.reduced(0.75f), 12.0f, dragTarget ? 2.2f : 1.5f);
        } else {
            juce::Path borderPath;
            borderPath.addRoundedRectangle(rf.reduced(1.0f), 12.0f);
            const float dashes[2] = { 6.0f, 5.0f };
            juce::Path dashed;
            juce::PathStrokeType(1.3f).createDashedStroke(dashed, borderPath, dashes, 2);
            g.fillPath(dashed);
        }

        auto badge = juce::Rectangle<float>(rf.getCentreX() - 52.0f, rf.getY() + 22.0f, 104.0f, 22.0f);
        g.setColour(accent.withAlpha(loaded ? 0.28f : 0.16f));
        g.fillRoundedRectangle(badge, 11.0f);
        g.setColour(accent);
        g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
        g.drawText(loaded ? "LOADED" : stepBadge, badge.toNearestInt(), juce::Justification::centred);

        const float cx = rf.getCentreX();
        const float cy = rf.getY() + 80.0f;
        const float heights[7] = { 10.0f, 22.0f, 34.0f, 18.0f, 30.0f, 20.0f, 10.0f };
        g.setColour(accent.withAlpha(loaded ? 0.95f : 0.7f));
        for (int i = 0; i < 7; ++i) {
            const float bx = cx + static_cast<float>(i - 3) * 9.0f - 2.0f;
            const float bh = heights[i];
            g.fillRoundedRectangle(bx, cy - bh * 0.5f, 4.0f, bh, 2.0f);
        }

        g.setColour(Theme::textPrimary);
        g.setFont(juce::FontOptions(16.0f, juce::Font::bold));
        g.drawText(loaded ? loadedName : heading,
                   rect.withTrimmedTop(116).withHeight(24).reduced(18, 0),
                   juce::Justification::centred, true);

        g.setColour(Theme::textMuted);
        g.setFont(juce::FontOptions(12.5f));
        g.drawFittedText(loaded ? "Ready - drop Audio to Quantize on the left to open the timeline" : subtitle,
                         rect.withTrimmedTop(144).withHeight(44).reduced(24, 0),
                         juce::Justification::centred, 2);

        g.setColour(Theme::textMuted.withAlpha(0.75f));
        g.setFont(juce::FontOptions(11.0f));
        g.drawText(footerHint,
                   rect.withTrimmedTop(rect.getHeight() - 32).withHeight(20).reduced(16, 0),
                   juce::Justification::centred);
    };

    const bool dragBoth = fileDragHovering && fileDragFileCount >= 2;
    drawCard(card1,
             "1 - TARGET",
             "Audio to Quantize",
             "Drag & drop your guitar, vocal, or Edison sample here - or click to browse",
             "WAV / AIFF / FLAC / MP3 / OGG",
             Theme::accentGold,
             hoveredStartCard == 1,
             fileDragHovering && (!fileDragOverRef || dragBoth),
             false,
             {});

    drawCard(card2,
             "2 - OPTIONAL",
             "Reference Track",
             "Drop a drum loop or guide track to align against - or skip and use Click",
             refSnap ? "Click to replace reference track" : "Optional - you can also add this later",
             Theme::accentViolet,
             hoveredStartCard == 2,
             fileDragHovering && (fileDragOverRef || dragBoth),
             refSnap != nullptr,
             refSnap ? refSnap->name : juce::String());

    // Quick Paste-from-Edison button right underneath the cards
    auto pasteRect = getStartPasteButtonBounds().toFloat();
    g.setColour(hoveredStartCard == 4 ? Theme::controlHover : Theme::controlBg);
    g.fillRoundedRectangle(pasteRect, 6.0f);
    g.setColour(hoveredStartCard == 4 ? Theme::accentGold : Theme::border);
    g.drawRoundedRectangle(pasteRect, 6.0f, 1.0f);
    g.setColour(Theme::textPrimary);
    g.setFont(juce::FontOptions(12.0f));
    g.drawText("Paste Audio from Edison / Clipboard (Ctrl+V)", pasteRect.toNearestInt(), juce::Justification::centred);
}

void WaveformTimeline::rebuildStaticLayerCache(const CacheKey& key) {
    if (key.width <= 0 || key.height <= 0)
        return;

    if (staticLayerCache.getWidth() != key.width || staticLayerCache.getHeight() != key.height)
        staticLayerCache = juce::Image(juce::Image::RGB, key.width, key.height, false);

    juce::Graphics g(staticLayerCache);

    auto targetSnap = processor.getTargetClipSnapshot();
    if (targetSnap == nullptr) {
        drawStartDropScreen(g);
        lastCacheKey = key;
        cacheDirty = false;
        return;
    }

    auto bounds = getLocalBounds();
    g.fillAll(Theme::bgDark);

    const auto ruler = getRulerBounds();
    const auto refArea = getRefLaneBounds();
    const auto refHint = getRefHintBounds();
    const auto mainArea = getMainLaneBounds();
    const auto bodyArea = bounds.withTrimmedTop(kRulerHeight);

    const auto markers = processor.getWarpMarkers();
    const auto visibleCands = processor.getVisibleCandidates();
    const auto activeAudio = key.bypass ? targetSnap : (processor.getWarpedClipSnapshot() ? processor.getWarpedClipSnapshot() : targetSnap);
    const auto refSnap = processor.getReferenceClipSnapshot();

    if (activeAudio && !key.bypass)
        drawStretchHeatTints(g, mainArea, markers);

    drawGridAndRuler(g, ruler, bodyArea);

    if (refSnap) {
        if (refDisplayMode == ReferenceDisplayMode::SplitLane && !refArea.isEmpty()) {
            g.setColour(Theme::panelBg.withAlpha(0.65f));
            g.fillRect(refArea);
            drawWaveformBuffer(g, refSnap->buffer, refArea.reduced(0, 4), Theme::accentViolet, 0.85f);

            g.setColour(Theme::border);
            g.drawHorizontalLine(refArea.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));

            g.setColour(Theme::accentViolet.withAlpha(0.95f));
            g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
            g.drawText("REF: " + refSnap->name, refArea.getX() + 10, refArea.getY() + 4, 300, 16, juce::Justification::left);
        } else {
            drawWaveformBuffer(g, refSnap->buffer, mainArea.withTrimmedTop(kMarkerHeaderH).reduced(0, 6),
                               Theme::accentViolet, 0.30f);
            g.setColour(Theme::accentViolet.withAlpha(0.85f));
            g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
            g.drawText("REF GHOST: " + refSnap->name, mainArea.getRight() - 260, mainArea.getY() + kMarkerHeaderH + 4,
                       250, 16, juce::Justification::right);
        }
    } else if (!refHint.isEmpty()) {
        const bool hintHi = (hoveredStartCard == 3);
        g.setColour(hintHi ? Theme::accentViolet.withAlpha(0.16f) : Theme::panelBg.withAlpha(0.75f));
        g.fillRect(refHint);
        g.setColour(Theme::border);
        g.drawHorizontalLine(refHint.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));
        g.setColour(hintHi ? Theme::accentViolet : Theme::textMuted);
        g.setFont(juce::FontOptions(11.5f));
        g.drawText("+ Drop optional Reference Track here (or click to browse) - or just use Click",
                   refHint.reduced(12, 0), juce::Justification::centredLeft);

        g.setColour(Theme::textMuted.withAlpha(0.7f));
        g.drawText("Hide", refHint.withLeft(refHint.getRight() - 48), juce::Justification::centred);
    }

    if (activeAudio) {
        auto waveRect = mainArea.withTrimmedTop(kMarkerHeaderH).reduced(0, 6);
        drawWaveformBuffer(g, activeAudio->buffer, waveRect,
                           key.bypass ? Theme::textMuted : Theme::accentCyan, 0.92f);

        g.setColour(Theme::textPrimary.withAlpha(0.85f));
        g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
        g.drawText((key.bypass ? "ORIGINAL (A/B): " : "") + activeAudio->name,
                   mainArea.getX() + 10, mainArea.getY() + kMarkerHeaderH + 4, 300, 16, juce::Justification::left);

        drawTransientsAndMarkers(g, mainArea, visibleCands, markers);
    }

    if (key.loopOn && key.loopEnd > key.loopStart) {
        const float lx1 = static_cast<float>(sampleToX(key.loopStart));
        const float lx2 = static_cast<float>(sampleToX(key.loopEnd));
        if (lx2 > lx1) {
            g.setColour(Theme::accentGold.withAlpha(0.28f));
            g.fillRect(lx1, 0.0f, lx2 - lx1, static_cast<float>(kRulerHeight));
            g.setColour(Theme::accentGold);
            g.fillRect(lx1, 0.0f, lx2 - lx1, 3.0f);
        }
    }

    lastCacheKey = key;
    cacheDirty = false;
}

void WaveformTimeline::paint(juce::Graphics& g) {
    // Auto-fit when a brand-new target clip is loaded
    if (processor.hasTargetClip()) {
        if (auto targetSnap = processor.getTargetClipSnapshot(); targetSnap && targetSnap->versionId != lastTargetVersion) {
            lastTargetVersion = targetSnap->versionId;
            viewStartSample = 0.0;
            viewLengthSamples = static_cast<double>(std::max<int64_t>(44100, getTimelineTotalSamples()));
            autoFitPending = false;
            cacheDirty = true;
        }
    }

    const auto key = buildCurrentCacheKey();
    if (cacheDirty || !(key == lastCacheKey) || !staticLayerCache.isValid()) {
        rebuildStaticLayerCache(key);
    }

    // 1. Blit pre-rendered static layer in a single GPU/CPU copy (<0.1 ms!)
    if (staticLayerCache.isValid())
        g.drawImageAt(staticLayerCache, 0, 0);

    // 2. Live Playhead cursor (only dynamic element during playback!)
    if (processor.hasTargetClip()) {
        const int64_t ph = processor.getPlayheadSample();
        const float phX = static_cast<float>(sampleToX(ph));
        if (phX >= 0.0f && phX <= static_cast<float>(getWidth())) {
            g.setColour(Theme::accentRed);
            g.drawLine(phX, 0.0f, phX, static_cast<float>(getHeight()), 1.8f);
            juce::Path tri;
            tri.addTriangle(phX - 5.5f, 0.0f, phX + 5.5f, 0.0f, phX, 8.0f);
            g.fillPath(tri);
        }
    }

    // 3. File Drag-and-Drop highlight overlay
    if (fileDragHovering) {
        if (!processor.hasTargetClip()) {
            const auto [card1, card2] = getStartDropCardBounds();
            const bool both = (fileDragFileCount >= 2);
            auto highlight = [&](juce::Rectangle<int> r, juce::Colour col) {
                g.setColour(col.withAlpha(0.18f));
                g.fillRoundedRectangle(r.toFloat(), 12.0f);
                g.setColour(col);
                g.drawRoundedRectangle(r.toFloat().reduced(1.0f), 12.0f, 2.5f);
            };
            if (both || !fileDragOverRef) highlight(card1, Theme::accentGold);
            if (both || fileDragOverRef)  highlight(card2, Theme::accentViolet);
        } else {
            auto topZone = getLocalBounds().withTrimmedTop(kRulerHeight).removeFromTop(std::max(84, getHeight() / 3));
            auto botZone = getLocalBounds().withTrimmedTop(kRulerHeight + topZone.getHeight());
            auto dropRect = (fileDragFileCount >= 2) ? getLocalBounds().withTrimmedTop(kRulerHeight)
                                                     : (fileDragOverRef ? topZone : botZone);
            const juce::Colour col = (fileDragFileCount >= 2) ? Theme::accentGreen
                                                              : (fileDragOverRef ? Theme::accentViolet : Theme::accentGold);
            g.setColour(col.withAlpha(0.18f));
            g.fillRect(dropRect);
            g.setColour(col);
            g.drawRect(dropRect.reduced(2), 2);
            g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
            const juce::String msg = (fileDragFileCount >= 2)
                                         ? "Drop 2 Files: 1st -> Target Audio, 2nd -> Reference Track"
                                         : (fileDragOverRef ? "Drop as REFERENCE Track" : "Drop to Replace TARGET Audio");
            g.drawText(msg, dropRect, juce::Justification::centred);
        }
    }
}

void WaveformTimeline::drawGridAndRuler(juce::Graphics& g,
                                        juce::Rectangle<int> ruler,
                                        juce::Rectangle<int> body) {
    g.setColour(Theme::panelBg);
    g.fillRect(ruler);
    g.setColour(Theme::border);
    g.drawHorizontalLine(ruler.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));

    const auto q = processor.getQuantizeSettings();
    const double sr = processor.getCurrentSampleRateSafe();
    if (sr <= 0.0 || q.bpm <= 0.0)
        return;

    const auto ts = getTimeSigSpec(q.timeSig);
    const int beatsPerBar = std::max(1, ts.numerator);
    const double samplesPerQuarter = (60.0 / q.bpm) * sr;
    const double samplesPerBeat = samplesPerQuarter * ts.beatUnitInQuarters;
    const double quartersPerStep = getBeatsPerGridDivision(q.grid);
    const double samplesPerStep = samplesPerQuarter * quartersPerStep;
    const double pxPerStep = (samplesPerStep / std::max(1.0, viewLengthSamples)) * static_cast<double>(getWidth());
    const double pxPerBeat = (samplesPerBeat / std::max(1.0, viewLengthSamples)) * static_cast<double>(getWidth());

    if (pxPerStep >= 7.0) {
        const int64_t firstStep = static_cast<int64_t>(std::floor((viewStartSample - static_cast<double>(q.beatOneOffsetSample)) / samplesPerStep));
        const int64_t lastStep  = static_cast<int64_t>(std::ceil((viewStartSample + viewLengthSamples - static_cast<double>(q.beatOneOffsetSample)) / samplesPerStep));
        g.setColour(Theme::border.withAlpha(0.30f));
        for (int64_t s = firstStep; s <= lastStep; ++s) {
            double stepPos = static_cast<double>(s);
            if (q.swing > 0.001f && (std::abs(s) % 2 == 1))
                stepPos += static_cast<double>(q.swing) * 0.5;
            const int64_t samplePos = q.beatOneOffsetSample + static_cast<int64_t>(std::llround(stepPos * samplesPerStep));
            const float x = static_cast<float>(sampleToX(samplePos));
            g.drawVerticalLine(static_cast<int>(std::lround(x)), static_cast<float>(body.getY()), static_cast<float>(body.getBottom()));
        }
    }

    const int beatStride = (pxPerBeat < 14.0) ? beatsPerBar : 1;
    const int64_t firstBeat = static_cast<int64_t>(std::floor((viewStartSample - static_cast<double>(q.beatOneOffsetSample)) / samplesPerBeat));
    const int64_t lastBeat  = static_cast<int64_t>(std::ceil((viewStartSample + viewLengthSamples - static_cast<double>(q.beatOneOffsetSample)) / samplesPerBeat));

    g.setFont(juce::FontOptions(11.0f));
    for (int64_t b = firstBeat; b <= lastBeat; ++b) {
        const int beatZeroIdx = static_cast<int>(((b % beatsPerBar) + beatsPerBar) % beatsPerBar);
        const bool isBar = (beatZeroIdx == 0);
        if (!isBar && beatStride > 1)
            continue;

        const bool isSecondaryAccent = !isBar && ts.beatUnitInQuarters < 0.75
                                    && (beatsPerBar == 6 || beatsPerBar == 12)
                                    && (beatZeroIdx % 3 == 0);

        const int64_t samplePos = q.beatOneOffsetSample + static_cast<int64_t>(std::llround(static_cast<double>(b) * samplesPerBeat));
        const float x = static_cast<float>(sampleToX(samplePos));
        const int xi = static_cast<int>(std::lround(x));

        g.setColour(isBar ? Theme::border.brighter(0.32f)
                          : (isSecondaryAccent ? Theme::border.brighter(0.12f) : Theme::border.withAlpha(0.55f)));
        g.drawVerticalLine(xi, static_cast<float>(body.getY()), static_cast<float>(body.getBottom()));

        g.setColour(isBar ? Theme::textPrimary : Theme::textMuted);
        g.drawVerticalLine(xi, static_cast<float>(isBar ? ruler.getY() + 4 : ruler.getY() + 15), static_cast<float>(ruler.getBottom()));

        if (isBar) {
            const int64_t barNum = (b >= 0 ? b / beatsPerBar : (b - (beatsPerBar - 1)) / beatsPerBar) + 1;
            g.drawText(juce::String(barNum), xi + 4, ruler.getY() + 4, 42, 16, juce::Justification::left);
        } else if (pxPerBeat >= 32.0) {
            const int beatInBar = beatZeroIdx + 1;
            g.setColour(Theme::textMuted.withAlpha(isSecondaryAccent ? 0.90f : 0.72f));
            g.drawText("." + juce::String(beatInBar), xi + 3, ruler.getY() + 11, 26, 14, juce::Justification::left);
        }
    }

    const float b1x = static_cast<float>(sampleToX(q.beatOneOffsetSample));
    if (b1x >= -20.0f && b1x <= static_cast<float>(getWidth() + 20)) {
        g.setColour(Theme::accentGreen);
        g.fillRoundedRectangle(b1x - 1.0f, static_cast<float>(ruler.getY() + 2), 34.0f, 14.0f, 3.0f);
        g.setColour(Theme::bgDark);
        g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        g.drawText("1.1.1", static_cast<int>(b1x) + 1, ruler.getY() + 2, 32, 14, juce::Justification::centred);
    }
}

void WaveformTimeline::drawWaveformBuffer(juce::Graphics& g,
                                          const juce::AudioBuffer<float>& buf,
                                          juce::Rectangle<int> area,
                                          juce::Colour waveColour,
                                          float alpha) const {
    const int numSamples = buf.getNumSamples();
    const int numCh = buf.getNumChannels();
    if (numSamples <= 0 || numCh <= 0 || area.isEmpty())
        return;

    const float midY = static_cast<float>(area.getCentreY());
    const float halfH = static_cast<float>(area.getHeight()) * 0.46f;

    g.setColour(waveColour.withAlpha(alpha * 0.20f));
    g.drawHorizontalLine(area.getCentreY(), static_cast<float>(area.getX()), static_cast<float>(area.getRight()));

    const int x0 = area.getX();
    const int width = area.getWidth();
    if (width <= 0)
        return;

    const double samplesPerPixel = viewLengthSamples / static_cast<double>(std::max(1, getWidth()));
    const float* ch0 = buf.getReadPointer(0);
    const float* ch1 = (numCh > 1) ? buf.getReadPointer(1) : ch0;

    // Build ONE single closed Path (top envelope + bottom envelope) instead of 1000+ Direct2D line calls!
    std::vector<float> topY(static_cast<size_t>(width), midY);
    std::vector<float> botY(static_cast<size_t>(width), midY);

    int firstValid = -1;
    int lastValid = -1;

    for (int col = 0; col < width; ++col) {
        const double sStartD = viewStartSample + static_cast<double>(col) * samplesPerPixel;
        const double sEndD   = sStartD + std::max(1.0, samplesPerPixel);
        if (sStartD >= numSamples || sEndD <= 0.0)
            continue;

        if (firstValid < 0) firstValid = col;
        lastValid = col;

        const int s0 = std::clamp(static_cast<int>(std::floor(sStartD)), 0, numSamples - 1);
        const int s1 = std::clamp(static_cast<int>(std::ceil(sEndD)), s0 + 1, numSamples);
        const int stride = std::max(1, (s1 - s0) / 96);

        float minV = 0.0f;
        float maxV = 0.0f;
        for (int i = s0; i < s1; i += stride) {
            const float v = 0.5f * (ch0[i] + ch1[i]);
            if (v < minV) minV = v;
            if (v > maxV) maxV = v;
        }

        const float yT = midY - std::clamp(maxV, -1.0f, 1.0f) * halfH;
        const float yB = midY - std::clamp(minV, -1.0f, 1.0f) * halfH;
        topY[static_cast<size_t>(col)] = yT;
        botY[static_cast<size_t>(col)] = std::max(yT + 1.0f, yB);
    }

    if (firstValid < 0 || lastValid < firstValid)
        return;

    juce::Path p;
    p.preallocateSpace((lastValid - firstValid + 2) * 6);
    p.startNewSubPath(static_cast<float>(x0 + firstValid), topY[static_cast<size_t>(firstValid)]);
    for (int col = firstValid + 1; col <= lastValid; ++col)
        p.lineTo(static_cast<float>(x0 + col), topY[static_cast<size_t>(col)]);
    for (int col = lastValid; col >= firstValid; --col)
        p.lineTo(static_cast<float>(x0 + col), botY[static_cast<size_t>(col)]);
    p.closeSubPath();

    g.setColour(waveColour.withAlpha(alpha));
    g.fillPath(p);
}

void WaveformTimeline::drawStretchHeatTints(juce::Graphics& g,
                                            juce::Rectangle<int> mainArea,
                                            const std::vector<WarpMarker>& markers) const {
    if (markers.empty())
        return;

    auto target = processor.getTargetClipSnapshot();
    if (!target)
        return;

    const int64_t srcTotal = target->buffer.getNumSamples();
    int64_t prevSrc = 0;
    int64_t prevDst = 0;

    auto paintSeg = [&](int64_t s0, int64_t s1, int64_t d0, int64_t d1) {
        const int64_t srcLen = s1 - s0;
        const int64_t dstLen = d1 - d0;
        if (srcLen <= 0 || dstLen <= 0 || srcLen == dstLen)
            return;

        const double ratio = static_cast<double>(dstLen) / static_cast<double>(srcLen);
        const float intensity = static_cast<float>(std::clamp(std::abs(ratio - 1.0) * 1.4, 0.04, 0.22));
        const juce::Colour col = (ratio > 1.0) ? Theme::accentCyan : Theme::accentOrange;

        const float x0 = static_cast<float>(sampleToX(d0));
        const float x1 = static_cast<float>(sampleToX(d1));
        if (x1 < 0.0f || x0 > static_cast<float>(getWidth()))
            return;

        g.setColour(col.withAlpha(intensity));
        g.fillRect(x0, static_cast<float>(mainArea.getY() + kMarkerHeaderH),
                   std::max(1.0f, x1 - x0),
                   static_cast<float>(mainArea.getHeight() - kMarkerHeaderH));
    };

    for (const auto& m : markers) {
        paintSeg(prevSrc, m.sourceSample, prevDst, m.targetSample);
        prevSrc = m.sourceSample;
        prevDst = m.targetSample;
    }
    paintSeg(prevSrc, srcTotal, prevDst, prevDst + (srcTotal - prevSrc));
}

void WaveformTimeline::drawTransientsAndMarkers(juce::Graphics& g,
                                                juce::Rectangle<int> mainArea,
                                                const std::vector<TransientCandidate>& visibleCands,
                                                const std::vector<WarpMarker>& markers) const {
    auto headerRect = mainArea.withHeight(kMarkerHeaderH);
    g.setColour(Theme::panelBg.withAlpha(0.9f));
    g.fillRect(headerRect);
    g.setColour(Theme::border);
    g.drawHorizontalLine(headerRect.getBottom() - 1, 0.0f, static_cast<float>(getWidth()));

    for (size_t i = 0; i < visibleCands.size(); ++i) {
        const auto& c = visibleCands[i];
        const int64_t warpedPos = mapSourceToWarpedSample(c.samplePos, markers);
        const float x = static_cast<float>(sampleToX(warpedPos));
        if (x < -10.0f || x > static_cast<float>(getWidth() + 10))
            continue;

        const bool isHovered = (static_cast<int>(i) == hoveredCandidateIdx);
        const float alpha = isHovered ? 0.98f : (0.34f + 0.52f * c.confidence);

        g.setColour((isHovered ? Theme::accentGold : Theme::textPrimary).withAlpha(alpha));
        g.drawVerticalLine(static_cast<int>(std::lround(x)),
                           static_cast<float>(headerRect.getBottom()),
                           static_cast<float>(mainArea.getBottom()));

        const float r = isHovered ? 4.8f : 3.5f;
        const float cy = static_cast<float>(headerRect.getCentreY());
        juce::Path diamond;
        diamond.startNewSubPath(x, cy - r);
        diamond.lineTo(x + r, cy);
        diamond.lineTo(x, cy + r);
        diamond.lineTo(x - r, cy);
        diamond.closeSubPath();
        g.setColour((isHovered ? Theme::accentGold : Theme::accentGold.withAlpha(0.55f + 0.40f * c.confidence)));
        g.fillPath(diamond);
    }

    for (const auto& m : markers) {
        const float x = static_cast<float>(sampleToX(m.targetSample));
        if (x < -14.0f || x > static_cast<float>(getWidth() + 14))
            continue;

        const bool active = (m.id == draggedMarkerId || m.id == hoveredMarkerId);
        const juce::Colour col = active ? Theme::accentGold.brighter(0.2f) : Theme::accentGold;

        g.setColour(col.withAlpha(active ? 1.0f : 0.9f));
        g.drawLine(x, static_cast<float>(headerRect.getBottom()),
                   x, static_cast<float>(mainArea.getBottom()), active ? 2.2f : 1.5f);

        juce::Path handle;
        const float hw = active ? 6.5f : 5.5f;
        const float topY = static_cast<float>(headerRect.getY() + 2);
        const float botY = static_cast<float>(headerRect.getBottom());
        handle.startNewSubPath(x - hw, topY);
        handle.lineTo(x + hw, topY);
        handle.lineTo(x + hw, botY - 5.0f);
        handle.lineTo(x, botY);
        handle.lineTo(x - hw, botY - 5.0f);
        handle.closeSubPath();
        g.setColour(col);
        g.fillPath(handle);
        g.setColour(Theme::bgDark);
        g.strokePath(handle, juce::PathStrokeType(1.0f));
    }
}

int64_t WaveformTimeline::findHitMarkerId(float x, const std::vector<WarpMarker>& markers, float tolPx) const {
    int64_t bestId = -1;
    float bestDist = tolPx;
    for (const auto& m : markers) {
        const float mx = static_cast<float>(sampleToX(m.targetSample));
        const float d = std::abs(mx - x);
        if (d <= bestDist) {
            bestDist = d;
            bestId = m.id;
        }
    }
    return bestId;
}

int WaveformTimeline::findHitCandidateIdx(float x,
                                          const std::vector<TransientCandidate>& cands,
                                          const std::vector<WarpMarker>& markers,
                                          float tolPx) const {
    int bestIdx = -1;
    float bestDist = tolPx;
    for (size_t i = 0; i < cands.size(); ++i) {
        const int64_t warpedPos = mapSourceToWarpedSample(cands[i].samplePos, markers);
        const float cx = static_cast<float>(sampleToX(warpedPos));
        const float d = std::abs(cx - x);
        if (d <= bestDist) {
            bestDist = d;
            bestIdx = static_cast<int>(i);
        }
    }
    return bestIdx;
}

void WaveformTimeline::mouseMove(const juce::MouseEvent& e) {
    if (!processor.hasTargetClip()) {
        const auto [card1, card2] = getStartDropCardBounds();
        const auto pasteBtn = getStartPasteButtonBounds();
        const int nextCard = card1.contains(e.getPosition()) ? 1
                           : (card2.contains(e.getPosition()) ? 2
                           : (pasteBtn.contains(e.getPosition()) ? 4 : 0));
        if (nextCard != hoveredStartCard) {
            hoveredStartCard = nextCard;
            setMouseCursor(nextCard != 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
            repaint();
        }
        return;
    }

    const auto refHint = getRefHintBounds();
    if (!refHint.isEmpty() && refHint.contains(e.getPosition())) {
        if (hoveredStartCard != 3) {
            hoveredStartCard = 3;
            hoveredMarkerId = -1;
            hoveredCandidateIdx = -1;
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
            repaint();
        }
        return;
    } else if (hoveredStartCard != 0) {
        hoveredStartCard = 0;
        repaint();
    }

    const auto mainArea = getMainLaneBounds();
    const auto markers = processor.getWarpMarkers();
    const auto cands = processor.getVisibleCandidates();

    int64_t newHoverMarker = -1;
    int newHoverCand = -1;

    if (mainArea.contains(e.getPosition())) {
        newHoverMarker = findHitMarkerId(e.position.x, markers);
        if (newHoverMarker < 0)
            newHoverCand = findHitCandidateIdx(e.position.x, cands, markers);
    }

    if (newHoverMarker != hoveredMarkerId || newHoverCand != hoveredCandidateIdx) {
        hoveredMarkerId = newHoverMarker;
        hoveredCandidateIdx = newHoverCand;
        setMouseCursor(hoveredMarkerId >= 0 ? juce::MouseCursor::LeftRightResizeCursor
                                            : (hoveredCandidateIdx >= 0 ? juce::MouseCursor::PointingHandCursor
                                                                        : juce::MouseCursor::NormalCursor));
        repaint();
    }
}

void WaveformTimeline::mouseExit(const juce::MouseEvent&) {
    if (hoveredStartCard != 0 || hoveredMarkerId >= 0 || hoveredCandidateIdx >= 0) {
        hoveredStartCard = 0;
        hoveredMarkerId = -1;
        hoveredCandidateIdx = -1;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void WaveformTimeline::mouseDown(const juce::MouseEvent& e) {
    dragAction = DragAction::None;
    draggedMarkerId = -1;

    if (!processor.hasTargetClip()) {
        const auto [card1, card2] = getStartDropCardBounds();
        const auto pasteBtn = getStartPasteButtonBounds();
        if (card1.contains(e.getPosition()) && onRequestLoadTarget)
            onRequestLoadTarget();
        else if (card2.contains(e.getPosition()) && onRequestLoadReference)
            onRequestLoadReference();
        else if (pasteBtn.contains(e.getPosition()) && onRequestPasteEdison)
            onRequestPasteEdison();
        return;
    }

    const auto refHint = getRefHintBounds();
    if (!refHint.isEmpty() && refHint.contains(e.getPosition())) {
        if (e.x >= refHint.getRight() - 48) {
            showRefDropHint = false;
            cacheDirty = true;
            repaint();
        } else if (onRequestLoadReference) {
            onRequestLoadReference();
        }
        return;
    }

    const int64_t clickedSample = xToSample(e.position.x);
    const auto markers = processor.getWarpMarkers();

    if (e.mods.isMiddleButtonDown()) {
        dragAction = DragAction::Pan;
        panAnchorViewStart = viewStartSample;
        panAnchorMouseX = e.position.x;
        return;
    }

    if (e.mods.isPopupMenu()) {
        const int64_t hitId = findHitMarkerId(e.position.x, markers);
        showContextMenu(e.getPosition(), clickedSample, hitId);
        return;
    }

    if (getRulerBounds().contains(e.getPosition())) {
        if (e.mods.isShiftDown()) {
            dragAction = DragAction::LoopSelect;
            loopDragAnchorSample = clickedSample;
            processor.setLoopEnabled(true);
            processor.setLoopRegion(clickedSample, clickedSample + 64);
        } else {
            dragAction = DragAction::RulerSeek;
            processor.seekToSample(clickedSample);
        }
        repaint();
        return;
    }

    if (getMainLaneBounds().contains(e.getPosition())) {
        const int64_t hitMarker = findHitMarkerId(e.position.x, markers);
        if (hitMarker >= 0) {
            dragAction = DragAction::Marker;
            draggedMarkerId = hitMarker;
            processor.beginMarkerDrag();
            repaint();
            return;
        }

        const auto cands = processor.getVisibleCandidates();
        const int hitCand = findHitCandidateIdx(e.position.x, cands, markers);
        if (hitCand >= 0) {
            const int64_t newId = processor.addOrPromoteMarkerAtSource(cands[static_cast<size_t>(hitCand)].samplePos);
            if (newId >= 0) {
                dragAction = DragAction::Marker;
                draggedMarkerId = newId;
                repaint();
            }
            return;
        }

        if (e.y < getMainLaneBounds().getY() + kMarkerHeaderH) {
            const int64_t srcSample = mapWarpedToSourceSample(clickedSample, markers);
            const int64_t newId = processor.addOrPromoteMarkerAtSource(srcSample);
            if (newId >= 0) {
                dragAction = DragAction::Marker;
                draggedMarkerId = newId;
                repaint();
            }
            return;
        }

        processor.seekToSample(clickedSample);
        repaint();
    }
}

void WaveformTimeline::mouseDrag(const juce::MouseEvent& e) {
    if (dragAction == DragAction::Marker && draggedMarkerId >= 0) {
        int64_t targetSample = xToSample(e.position.x);
        if (snapToGrid && !e.mods.isAltDown()) {
            auto q = processor.getQuantizeSettings();
            q.strength = 1.0f;
            targetSample = quantizeSampleToGrid(targetSample, processor.getCurrentSampleRateSafe(), q);
        }
        processor.moveMarkerTarget(draggedMarkerId, targetSample);
        repaint();
    } else if (dragAction == DragAction::RulerSeek) {
        processor.seekToSample(xToSample(e.position.x));
        repaint();
    } else if (dragAction == DragAction::LoopSelect) {
        processor.setLoopRegion(loopDragAnchorSample, xToSample(e.position.x));
        repaint();
    } else if (dragAction == DragAction::Pan) {
        const double dxPx = static_cast<double>(e.position.x - panAnchorMouseX);
        const double dxSamples = (dxPx / static_cast<double>(std::max(1, getWidth()))) * viewLengthSamples;
        const double maxStart = std::max(0.0, static_cast<double>(getTimelineTotalSamples()) - viewLengthSamples * 0.25);
        viewStartSample = std::clamp(panAnchorViewStart - dxSamples, 0.0, maxStart);
        repaint();
    }
}

void WaveformTimeline::mouseUp(const juce::MouseEvent&) {
    if (dragAction == DragAction::Marker)
        processor.endMarkerDrag();
    dragAction = DragAction::None;
    draggedMarkerId = -1;
    repaint();
}

void WaveformTimeline::mouseDoubleClick(const juce::MouseEvent& e) {
    if (!processor.hasTargetClip() || !getMainLaneBounds().contains(e.getPosition()))
        return;

    const auto markers = processor.getWarpMarkers();
    const int64_t hitId = findHitMarkerId(e.position.x, markers);
    if (hitId >= 0) {
        processor.removeMarker(hitId);
        repaint();
    } else {
        const int64_t srcSample = mapWarpedToSourceSample(xToSample(e.position.x), markers);
        processor.addOrPromoteMarkerAtSource(srcSample);
        repaint();
    }
}

void WaveformTimeline::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (!processor.hasTargetClip())
        return;

    const double total = static_cast<double>(getTimelineTotalSamples());

    if (e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY)) {
        const double delta = (std::abs(wheel.deltaX) > 0.001f ? -wheel.deltaX : -wheel.deltaY);
        viewStartSample = std::clamp(viewStartSample + delta * viewLengthSamples * 0.25,
                                     0.0, std::max(0.0, total - viewLengthSamples * 0.2));
    } else {
        const double anchorFrac = std::clamp(static_cast<double>(e.position.x) / static_cast<double>(std::max(1, getWidth())), 0.0, 1.0);
        const double anchorSample = viewStartSample + anchorFrac * viewLengthSamples;
        const double zoomFactor = (wheel.deltaY > 0.0f) ? 0.80 : 1.25;
        const double minView = std::max(1024.0, processor.getCurrentSampleRateSafe() * 0.15);
        const double maxView = std::max(total * 1.15, minView);
        viewLengthSamples = std::clamp(viewLengthSamples * zoomFactor, minView, maxView);
        viewStartSample = std::clamp(anchorSample - anchorFrac * viewLengthSamples,
                                     0.0, std::max(0.0, maxView - viewLengthSamples * 0.2));
    }
    repaint();
}

void WaveformTimeline::showContextMenu(juce::Point<int> pos, int64_t clickedWarpedSample, int64_t hitMarkerId) {
    juce::PopupMenu menu;
    if (hitMarkerId >= 0) {
        menu.addItem(1, "Quantize This Marker to Grid");
        menu.addItem(2, "Delete Marker");
        menu.addSeparator();
    } else {
        menu.addItem(3, "Add Warp Marker Here");
    }
    menu.addItem(4, "Set 1.1.1 (Beat 1 Anchor) Here");
    menu.addSeparator();
    menu.addItem(5, "Quantize All Visible Transients");
    menu.addItem(6, "Reset Markers to Original Timing");
    menu.addItem(7, "Clear All Markers");
    menu.addSeparator();
    menu.addItem(8, "Reset Zoom (Fit All)");

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea({ getScreenPosition() + pos, {} }),
                       [this, clickedWarpedSample, hitMarkerId](int choice) {
        const auto markers = processor.getWarpMarkers();
        switch (choice) {
            case 1: processor.quantizeMarker(hitMarkerId); break;
            case 2: processor.removeMarker(hitMarkerId); break;
            case 3: processor.addOrPromoteMarkerAtSource(mapWarpedToSourceSample(clickedWarpedSample, markers)); break;
            case 4: processor.setBeatOneOffset(clickedWarpedSample); break;
            case 5: processor.quantizeAllVisibleTransients(); break;
            case 6: processor.resetMarkersToSource(); break;
            case 7: processor.clearAllMarkers(); break;
            case 8: resetZoom(); break;
            default: break;
        }
        repaint();
    });
}

bool WaveformTimeline::isDropTargetReference(juce::Point<int> localPos) const {
    if (!processor.hasTargetClip())
        return localPos.x >= getWidth() / 2;
    return localPos.y < kRulerHeight + std::max(84, getHeight() / 3);
}

void WaveformTimeline::handleExternalDragHover(bool active, juce::Point<int> localPos, int fileCount) {
    const bool overRef = isDropTargetReference(localPos);
    if (fileDragHovering != active || fileDragOverRef != overRef || fileDragFileCount != fileCount) {
        fileDragHovering = active;
        fileDragOverRef = overRef;
        fileDragFileCount = fileCount;
        repaint();
    }
}

void WaveformTimeline::handleExternalFilesDropped(const juce::StringArray& files, juce::Point<int> localPos) {
    fileDragHovering = false;
    fileDragFileCount = 0;

    std::vector<juce::File> audioFiles;
    for (const auto& f : files) {
        juce::File file(f);
        const auto ext = file.getFileExtension().toLowerCase();
        if (ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac" || ext == ".mp3" || ext == ".ogg")
            audioFiles.push_back(file);
    }
    if (audioFiles.empty()) {
        repaint();
        return;
    }

    if (audioFiles.size() >= 2) {
        processor.loadTargetFile(audioFiles[0]);
        processor.loadReferenceFile(audioFiles[1]);
    } else if (isDropTargetReference(localPos)) {
        processor.loadReferenceFile(audioFiles[0]);
    } else {
        processor.loadTargetFile(audioFiles[0]);
    }
    cacheDirty = true;
    repaint();
}

void WaveformTimeline::handleExternalWaveMemoryDropped(const juce::MemoryBlock& wavBytes,
                                                       const juce::String& name,
                                                       juce::Point<int> localPos) {
    fileDragHovering = false;
    fileDragFileCount = 0;

    if (isDropTargetReference(localPos))
        processor.loadReferenceFromMemory(wavBytes, name);
    else
        processor.loadTargetFromMemory(wavBytes, name);

    cacheDirty = true;
    repaint();
}

bool WaveformTimeline::isInterestedInFileDrag(const juce::StringArray& files) {
    for (const auto& f : files) {
        const auto ext = juce::File(f).getFileExtension().toLowerCase();
        if (ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac" || ext == ".mp3" || ext == ".ogg")
            return true;
    }
    return false;
}

void WaveformTimeline::fileDragEnter(const juce::StringArray& files, int x, int y) {
    handleExternalDragHover(true, { x, y }, files.size());
}

void WaveformTimeline::fileDragMove(const juce::StringArray& files, int x, int y) {
    handleExternalDragHover(true, { x, y }, files.size());
}

void WaveformTimeline::fileDragExit(const juce::StringArray&) {
    handleExternalDragHover(false, {}, 0);
}

void WaveformTimeline::filesDropped(const juce::StringArray& files, int x, int y) {
    handleExternalFilesDropped(files, { x, y });
}

} // namespace flexwarp
