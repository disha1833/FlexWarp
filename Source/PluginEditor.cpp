#include "PluginEditor.h"
#include <cmath>

namespace flexwarp {

namespace {
constexpr int kRow1H   = 44;
constexpr int kRow2H   = 34;
constexpr int kDrawerH = 38;
constexpr int kFooterH = 24;
}

FlexWarpEditor::FlexWarpEditor(FlexWarpProcessor& p)
    : AudioProcessorEditor(&p),
      processor(p),
      dragToDawBtn(p),
      timeline(p) {
    setLookAndFeel(&lookAndFeel);
    setWantsKeyboardFocus(true);
    setResizable(true, true);
    setResizeLimits(880, 500, 2200, 1400);
    setSize(1080, 620);

    timeline.onRequestLoadTarget    = [this] { openTargetFilePicker(); };
    timeline.onRequestLoadReference = [this] { openReferenceFilePicker(); };
    timeline.onRequestPasteEdison   = [this] { pasteAudioFromClipboard(false); };

    auto& apvts = processor.getAPVTS();

    auto setupSlider = [](juce::Slider& s, juce::Colour trackCol, const juce::String& tip) {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        s.setColour(juce::Slider::trackColourId, trackCol);
        s.setTooltip(tip);
    };

    // --- Row 1: Primary Clean Bar ---
    playBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentGreen);
    playBtn.onClick = [this] { processor.togglePlay(); };

    stopBtn.onClick = [this] { processor.stopTransport(); timeline.repaint(); };

    bpmEditor.setJustification(juce::Justification::centred);
    bpmEditor.setInputRestrictions(6, "0123456789.");
    bpmEditor.setFont(juce::FontOptions(13.5f, juce::Font::bold));
    bpmEditor.setTooltip("Manual BPM - type a value and press Enter");
    bpmEditor.onReturnKey = [this] {
        const double val = bpmEditor.getText().getDoubleValue();
        if (val >= 30.0 && val <= 300.0)
            processor.setManualBpm(val);
        updateBpmDisplay();
        timeline.invalidateCache();
        timeline.repaint();
    };
    bpmEditor.onFocusLost = bpmEditor.onReturnKey;

    syncBpmBtn.setClickingTogglesState(true);
    syncBpmBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentGreen);
    syncBpmBtn.setTooltip("OFF = Manual BPM. ON = Sync BPM to DAW.");
    syncBpmAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(apvts, "syncToHost", syncBpmBtn);

    gridBox.addItemList({ "1/4", "1/8", "1/16", "1/32", "1/8T", "1/16T" }, 1);
    gridBox.setTooltip("Quantize grid subdivision");
    gridAtt = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(apvts, "gridDivision", gridBox);

    quantizeBtn.setColour(juce::TextButton::buttonColourId, Theme::accentGold);
    quantizeBtn.setColour(juce::TextButton::textColourOffId, Theme::bgDark);
    quantizeBtn.setTooltip("Quantize visible transients to the active BPM grid (Shortcut: Q)");
    quantizeBtn.onClick = [this] { processor.quantizeAllVisibleTransients(); timeline.repaint(); };

    clickBtn.setClickingTogglesState(true);
    clickBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentCyan);
    clickBtn.setTooltip("Built-in metronome click locked to plugin BPM (Shortcut: C)");
    clickAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(apvts, "clickEnabled", clickBtn);

    loadRefBtn.setColour(juce::TextButton::buttonColourId, Theme::accentViolet.withAlpha(0.22f));
    loadRefBtn.setTooltip("Load optional Reference Track (or drag & drop from Explorer / Edison)");
    loadRefBtn.onClick = [this] { openReferenceFilePicker(); };

    refModeBtn.setTooltip("Toggle Reference view: Split Lane vs Ghost Overlay");
    refModeBtn.onClick = [this] {
        const bool toOverlay = (timeline.getReferenceDisplayMode() == WaveformTimeline::ReferenceDisplayMode::SplitLane);
        timeline.setReferenceDisplayMode(toOverlay ? WaveformTimeline::ReferenceDisplayMode::GhostOverlay
                                                   : WaveformTimeline::ReferenceDisplayMode::SplitLane);
        refModeBtn.setButtonText(toOverlay ? "Ghost" : "Split");
    };

    refMuteBtn.setClickingTogglesState(true);
    refMuteBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentRed);
    refMuteBtn.setTooltip("Mute Reference Track playback");
    refMuteAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(apvts, "refMuted", refMuteBtn);

    clearRefBtn.setTooltip("Remove Reference Track");
    clearRefBtn.onClick = [this] {
        processor.clearReferenceTrack();
        timeline.setShowRefDropHint(true);
        resized();
        timeline.repaint();
    };

    undoBtn.onClick = [this] { processor.undo(); timeline.repaint(); };
    redoBtn.onClick = [this] { processor.redo(); timeline.repaint(); };

    moreBtn.setTooltip("Show or hide extra options (Paste Edison, Sync Play, Tap Tempo, Strength, Swing, Vol, Sidechain Rec, Export)");
    moreBtn.onClick = [this] {
        showMoreDrawer = !showMoreDrawer;
        moreBtn.setButtonText(showMoreDrawer ? "More ^" : "More v");
        updateDrawerVisibility();
        resized();
        repaint();
    };

    // --- Row 2: Minimal Flex Strip ---
    modeBox.addItemList({ "Guitar / Poly", "Drums", "Monophonic" }, 1);
    modeBox.setTooltip("Smart transient detection mode (Guitar / Poly uses ComplexFlux + NINOS2)");
    modeAtt = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(apvts, "detectionMode", modeBox);

    setupSlider(sensSlider, Theme::accentGold, "Transient sensitivity (live confidence filter)");
    sensAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "sensitivity", sensSlider);

    setupSlider(shortenSlider, Theme::accentOrange, "Shorten feel: Left = Elastic, Center = Hybrid, Right = Phase-Aligned Trim");
    shortenAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "shortenBlend", shortenSlider);

    snapBtn.setClickingTogglesState(true);
    snapBtn.setToggleState(true, juce::dontSendNotification);
    snapBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentCyan);
    snapBtn.setTooltip("Snap dragged markers to grid (hold Alt for free warp)");
    snapBtn.onClick = [this] { timeline.setSnapToGrid(snapBtn.getToggleState()); };

    bypassBtn.setClickingTogglesState(true);
    bypassBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentOrange);
    bypassBtn.setTooltip("A/B compare Original vs Quantized (Shortcut: B)");
    bypassAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(apvts, "bypassWarp", bypassBtn);

    // --- Row 3 (Collapsible More Drawer) ---
    loadTargetBtn.setTooltip("Open/replace target audio file");
    loadTargetBtn.onClick = [this] { openTargetFilePicker(); };

    pasteEdisonBtn.setTooltip("Paste copied audio from FL Studio Edison or clipboard (Ctrl+V = Target, Shift+Ctrl+V = Reference)");
    pasteEdisonBtn.onClick = [this] { pasteAudioFromClipboard(false); };

    recBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentRed);
    recBtn.setTooltip("Record live from mixer track (captures Edison above this slot, plus Sidechain Reference if routed)");
    recBtn.onClick = [this] {
        if (processor.isRecording())
            processor.stopRecording();
        else
            processor.startRecording(true);
    };

    syncPlayBtn.setClickingTogglesState(true);
    syncPlayBtn.setToggleState(processor.isFollowingHostTransport(), juce::dontSendNotification);
    syncPlayBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentGreen);
    syncPlayBtn.setTooltip("ON = Follow DAW Playlist transport cursor. OFF = Independent smooth audition Play.");
    syncPlayBtn.onClick = [this] { processor.setFollowHostTransport(syncPlayBtn.getToggleState()); };

    loopBtn.setClickingTogglesState(true);
    loopBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentGold);
    loopBtn.onClick = [this] { processor.setLoopEnabled(loopBtn.getToggleState()); timeline.repaint(); };

    tapBpmBtn.onClick    = [this] { handleTapTempo(); };
    halfBpmBtn.onClick   = [this] { processor.setManualBpm(processor.getEffectiveBpm() * 0.5); updateBpmDisplay(); timeline.repaint(); };
    doubleBpmBtn.onClick = [this] { processor.setManualBpm(processor.getEffectiveBpm() * 2.0); updateBpmDisplay(); timeline.repaint(); };

    setupSlider(strengthSlider, Theme::accentGold, "Quantize Strength (0%..100%)");
    strengthAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "quantizeStrength", strengthSlider);

    setupSlider(swingSlider, Theme::accentGold, "Off-beat Swing");
    swingAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "swing", swingSlider);

    setupSlider(clickVolSlider, Theme::accentCyan, "Click Volume");
    clickVolAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "clickVolume", clickVolSlider);

    setupSlider(refVolSlider, Theme::accentViolet, "Reference Track Volume");
    refVolAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(apvts, "refVolume", refVolSlider);

    atkProtectBtn.setClickingTogglesState(true);
    atkProtectBtn.setColour(juce::TextButton::buttonOnColourId, Theme::accentCyan);
    atkProtectBtn.setTooltip("Keep initial pluck/transient attack untouched at raw 1.0x speed");
    atkProtectAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(apvts, "preserveAttack", atkProtectBtn);

    clearMarkersBtn.setTooltip("Remove all warp markers");
    clearMarkersBtn.onClick = [this] { processor.clearAllMarkers(); timeline.repaint(); };

    exportBtn.setTooltip("Save quantized 24-bit WAV file");
    exportBtn.onClick = [this] {
        activeFileChooser = std::make_unique<juce::FileChooser>(
            "Export Quantized WAV", juce::File::getSpecialLocation(juce::File::userDesktopDirectory), "*.wav");
        activeFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                                       [this](const juce::FileChooser& fc) {
            auto f = fc.getResult();
            if (f != juce::File()) {
                if (!f.hasFileExtension(".wav"))
                    f = f.withFileExtension(".wav");
                processor.exportQuantizedWav(f);
            }
        });
    };

    for (auto* lbl : { &sensLbl, &shortenLbl, &strengthLbl, &swingLbl, &clickVolLbl, &refVolLbl }) {
        lbl->setFont(juce::FontOptions(11.5f));
        lbl->setColour(juce::Label::textColourId, Theme::textMuted);
        lbl->setJustificationType(juce::Justification::centredRight);
    }

    statusLabel.setFont(juce::FontOptions(11.5f));
    statusLabel.setColour(juce::Label::textColourId, Theme::textMuted);
    cpuLabel.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    cpuLabel.setColour(juce::Label::textColourId, Theme::accentGreen);
    cpuLabel.setJustificationType(juce::Justification::centredRight);

    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &playBtn, &stopBtn, &bpmEditor, &syncBpmBtn, &gridBox, &quantizeBtn, &clickBtn,
             &loadRefBtn, &refModeBtn, &refMuteBtn, &clearRefBtn, &undoBtn, &redoBtn, &dragToDawBtn, &moreBtn,
             &modeBox, &sensLbl, &sensSlider, &shortenLbl, &shortenSlider, &snapBtn, &bypassBtn,
             &timeline, &statusLabel, &cpuLabel }) {
        addAndMakeVisible(c);
    }

    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &loadTargetBtn, &pasteEdisonBtn, &recBtn, &syncPlayBtn, &loopBtn, &tapBpmBtn, &halfBpmBtn, &doubleBpmBtn,
             &strengthLbl, &strengthSlider, &swingLbl, &swingSlider,
             &clickVolLbl, &clickVolSlider, &refVolLbl, &refVolSlider,
             &atkProtectBtn, &clearMarkersBtn, &exportBtn }) {
        addChildComponent(c);
    }

    updateDrawerVisibility();
    updateBpmDisplay();
    updateStatusText();
    attachEdisonDropTargetIfReady();
    startTimerHz(30);
}

FlexWarpEditor::~FlexWarpEditor() {
    stopTimer();
    edisonDrop.detach();
    setLookAndFeel(nullptr);
}

void FlexWarpEditor::parentHierarchyChanged() {
    attachEdisonDropTargetIfReady();
}

void FlexWarpEditor::visibilityChanged() {
    if (isShowing())
        attachEdisonDropTargetIfReady();
}

void FlexWarpEditor::attachEdisonDropTargetIfReady() {
    if (getPeer() == nullptr)
        return;

    EdisonDropSupport::Callbacks cb;
    cb.onDragHover = [this](bool active, juce::Point<int> editorPos, int count) {
        const auto tlPos = timeline.getLocalPoint(this, editorPos);
        timeline.handleExternalDragHover(active, tlPos, count);
    };
    cb.onFilesDropped = [this](const juce::StringArray& files, juce::Point<int> editorPos) {
        const auto tlPos = timeline.getLocalPoint(this, editorPos);
        timeline.handleExternalFilesDropped(files, tlPos);
        resized();
    };
    cb.onWaveMemoryDropped = [this](const juce::MemoryBlock& wavBytes, const juce::String& name, juce::Point<int> editorPos) {
        const auto tlPos = timeline.getLocalPoint(this, editorPos);
        timeline.handleExternalWaveMemoryDropped(wavBytes, name, tlPos);
        resized();
    };

    edisonDrop.attachToComponent(this, std::move(cb));
}

void FlexWarpEditor::openTargetFilePicker() {
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Select Audio to Quantize", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                   [this](const juce::FileChooser& fc) {
        auto f = fc.getResult();
        if (f.existsAsFile()) {
            processor.loadTargetFile(f);
            resized();
            timeline.repaint();
        }
    });
}

void FlexWarpEditor::openReferenceFilePicker() {
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Select Reference Track (Optional)", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                   [this](const juce::FileChooser& fc) {
        auto f = fc.getResult();
        if (f.existsAsFile()) {
            processor.loadReferenceFile(f);
            resized();
            timeline.repaint();
        }
    });
}

void FlexWarpEditor::pasteAudioFromClipboard(bool intoReference) {
    juce::File clipFile;
    juce::MemoryBlock wavBytes;
    juce::String name;

    bool ok = false;
    if (EdisonDropSupport::readAudioFromSystemClipboard(clipFile, wavBytes, name)) {
        if (wavBytes.getSize() >= 44) {
            ok = intoReference ? processor.loadReferenceFromMemory(wavBytes, name)
                               : processor.loadTargetFromMemory(wavBytes, name);
        } else if (clipFile.existsAsFile()) {
            ok = intoReference ? processor.loadReferenceFile(clipFile)
                               : processor.loadTargetFile(clipFile);
        }
    }

    transientToastText = ok
        ? (intoReference ? ("Loaded Reference from clipboard: " + name)
                         : ("Loaded Target from clipboard: " + name))
        : "No audio found in clipboard (in Edison, press Ctrl+C first, then Ctrl+V here)";
    toastExpiresAtMs = juce::Time::getMillisecondCounterHiRes() + 3500.0;
    resized();
    timeline.repaint();
    updateStatusText();
}

void FlexWarpEditor::updateDrawerVisibility() {
    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &loadTargetBtn, &pasteEdisonBtn, &recBtn, &syncPlayBtn, &loopBtn, &tapBpmBtn, &halfBpmBtn, &doubleBpmBtn,
             &strengthLbl, &strengthSlider, &swingLbl, &swingSlider,
             &clickVolLbl, &clickVolSlider, &refVolLbl, &refVolSlider,
             &atkProtectBtn, &clearMarkersBtn, &exportBtn }) {
        c->setVisible(showMoreDrawer);
    }
}

void FlexWarpEditor::paint(juce::Graphics& g) {
    g.fillAll(Theme::bgDark);

    const int headerH = kRow1H + kRow2H + (showMoreDrawer ? kDrawerH : 0);
    g.setColour(Theme::panelBg);
    g.fillRect(0, 0, getWidth(), headerH);

    if (showMoreDrawer) {
        g.setColour(Theme::bgDark.withAlpha(0.35f));
        g.fillRect(0, kRow1H + kRow2H, getWidth(), kDrawerH);
    }

    g.setColour(Theme::border);
    g.drawHorizontalLine(kRow1H, 0.0f, static_cast<float>(getWidth()));
    g.drawHorizontalLine(kRow1H + kRow2H, 0.0f, static_cast<float>(getWidth()));
    if (showMoreDrawer)
        g.drawHorizontalLine(headerH, 0.0f, static_cast<float>(getWidth()));

    g.setColour(Theme::panelBg);
    g.fillRect(0, getHeight() - kFooterH, getWidth(), kFooterH);
    g.setColour(Theme::border);
    g.drawHorizontalLine(getHeight() - kFooterH, 0.0f, static_cast<float>(getWidth()));
}

void FlexWarpEditor::resized() {
    auto area = getLocalBounds();
    auto row1   = area.removeFromTop(kRow1H).reduced(10, 8);
    auto row2   = area.removeFromTop(kRow2H).reduced(10, 5);
    auto drawer = showMoreDrawer ? area.removeFromTop(kDrawerH).reduced(10, 6) : juce::Rectangle<int>();
    auto footer = area.removeFromBottom(kFooterH).reduced(10, 2);

    const bool hasRef = processor.hasReferenceClip();
    refModeBtn.setVisible(hasRef);
    refMuteBtn.setVisible(hasRef);
    clearRefBtn.setVisible(hasRef);
    loadRefBtn.setButtonText(hasRef ? "Ref..." : "+ Ref");

    // --- Row 1: Clean, generously spaced essentials ---
    constexpr int gap = 6;
    playBtn.setBounds(row1.removeFromLeft(54));      row1.removeFromLeft(gap);
    stopBtn.setBounds(row1.removeFromLeft(48));      row1.removeFromLeft(14);

    bpmEditor.setBounds(row1.removeFromLeft(62));    row1.removeFromLeft(4);
    syncBpmBtn.setBounds(row1.removeFromLeft(48));   row1.removeFromLeft(14);

    gridBox.setBounds(row1.removeFromLeft(66));      row1.removeFromLeft(gap);
    quantizeBtn.setBounds(row1.removeFromLeft(90));  row1.removeFromLeft(14);

    clickBtn.setBounds(row1.removeFromLeft(52));     row1.removeFromLeft(14);

    loadRefBtn.setBounds(row1.removeFromLeft(56));   row1.removeFromLeft(4);
    if (hasRef) {
        refModeBtn.setBounds(row1.removeFromLeft(48)); row1.removeFromLeft(4);
        refMuteBtn.setBounds(row1.removeFromLeft(48)); row1.removeFromLeft(4);
        clearRefBtn.setBounds(row1.removeFromLeft(24));
    }

    moreBtn.setBounds(row1.removeFromRight(66));       row1.removeFromRight(8);
    dragToDawBtn.setBounds(row1.removeFromRight(96));  row1.removeFromRight(10);
    redoBtn.setBounds(row1.removeFromRight(46));       row1.removeFromRight(4);
    undoBtn.setBounds(row1.removeFromRight(46));

    // --- Row 2: Minimal Flex Strip ---
    modeBox.setBounds(row2.removeFromLeft(120));       row2.removeFromLeft(16);
    sensLbl.setBounds(row2.removeFromLeft(68));        row2.removeFromLeft(6);
    sensSlider.setBounds(row2.removeFromLeft(130));    row2.removeFromLeft(18);
    shortenLbl.setBounds(row2.removeFromLeft(52));     row2.removeFromLeft(6);
    shortenSlider.setBounds(row2.removeFromLeft(130));

    bypassBtn.setBounds(row2.removeFromRight(72));     row2.removeFromRight(8);
    snapBtn.setBounds(row2.removeFromRight(56));

    // --- Collapsible Row 3: More Drawer ---
    if (showMoreDrawer) {
        loadTargetBtn.setBounds(drawer.removeFromLeft(78));  drawer.removeFromLeft(4);
        pasteEdisonBtn.setBounds(drawer.removeFromLeft(84)); drawer.removeFromLeft(4);
        recBtn.setBounds(drawer.removeFromLeft(36));         drawer.removeFromLeft(4);
        syncPlayBtn.setBounds(drawer.removeFromLeft(66));    drawer.removeFromLeft(4);
        loopBtn.setBounds(drawer.removeFromLeft(42));        drawer.removeFromLeft(8);

        tapBpmBtn.setBounds(drawer.removeFromLeft(34));      drawer.removeFromLeft(2);
        halfBpmBtn.setBounds(drawer.removeFromLeft(24));     drawer.removeFromLeft(2);
        doubleBpmBtn.setBounds(drawer.removeFromLeft(24));   drawer.removeFromLeft(8);

        strengthLbl.setBounds(drawer.removeFromLeft(22));
        strengthSlider.setBounds(drawer.removeFromLeft(48)); drawer.removeFromLeft(4);
        swingLbl.setBounds(drawer.removeFromLeft(26));
        swingSlider.setBounds(drawer.removeFromLeft(46));    drawer.removeFromLeft(6);

        clickVolLbl.setBounds(drawer.removeFromLeft(32));
        clickVolSlider.setBounds(drawer.removeFromLeft(48)); drawer.removeFromLeft(4);
        refVolLbl.setBounds(drawer.removeFromLeft(24));
        refVolSlider.setBounds(drawer.removeFromLeft(48));   drawer.removeFromLeft(6);

        exportBtn.setBounds(drawer.removeFromRight(56));      drawer.removeFromRight(4);
        clearMarkersBtn.setBounds(drawer.removeFromRight(44)); drawer.removeFromRight(4);
        atkProtectBtn.setBounds(drawer.removeFromRight(62));
    }

    timeline.setBounds(area);
    cpuLabel.setBounds(footer.removeFromRight(170));
    statusLabel.setBounds(footer);
}

void FlexWarpEditor::handleTapTempo() {
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (!tapTimestampsMs.empty() && (now - tapTimestampsMs.back()) > 2200.0)
        tapTimestampsMs.clear();

    tapTimestampsMs.push_back(now);
    if (tapTimestampsMs.size() > 6)
        tapTimestampsMs.erase(tapTimestampsMs.begin());

    if (tapTimestampsMs.size() >= 2) {
        double sumInterval = 0.0;
        for (size_t i = 1; i < tapTimestampsMs.size(); ++i)
            sumInterval += (tapTimestampsMs[i] - tapTimestampsMs[i - 1]);
        const double avgMs = sumInterval / static_cast<double>(tapTimestampsMs.size() - 1);
        if (avgMs > 150.0) {
            const double bpm = std::round((60000.0 / avgMs) * 2.0) * 0.5;
            processor.setManualBpm(bpm);
            updateBpmDisplay();
            timeline.repaint();
        }
    }
}

void FlexWarpEditor::updateBpmDisplay() {
    if (!bpmEditor.hasKeyboardFocus(true)) {
        const juce::String text = juce::String(processor.getEffectiveBpm(), 1);
        if (bpmEditor.getText() != text)
            bpmEditor.setText(text, false);
    }
}

void FlexWarpEditor::updateStatusText() {
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (transientToastText.isNotEmpty() && now < toastExpiresAtMs) {
        statusLabel.setText(transientToastText, juce::dontSendNotification);
    } else {
        transientToastText.clear();
        const bool hasTarget = processor.hasTargetClip();
        const int visibleCount = processor.getVisibleCandidateCountFast();
        const int markerCount = processor.getWarpMarkerCountFast();
        const bool busy = processor.isBackgroundBusy();

        juce::String status;
        if (processor.isRecording()) {
            status = "Recording live audio (+ sidechain reference if routed)... click Rec again to finish.";
        } else if (!hasTarget) {
            status = "Drop audio or drag from Edison above, press Ctrl+V to paste, or use Click with Manual BPM.";
        } else if (busy) {
            status = "Analyzing transients / rendering warped segments...";
        } else {
            status = "Transients: " + juce::String(visibleCount)
                   + "  |  Markers: " + juce::String(markerCount)
                   + "  |  Wheel: Zoom  |  Alt+Drag: Free Warp  |  Dbl-Click: Add/Del  |  Ctrl+V: Paste Edison";
        }
        if (statusLabel.getText() != status)
            statusLabel.setText(status, juce::dontSendNotification);
    }

    const float cpu = processor.getCpuLoadPercent();
    const juce::String cpuStr = "Audio CPU: " + juce::String(cpu, 2) + "%";
    if (cpuLabel.getText() != cpuStr) {
        cpuLabel.setText(cpuStr, juce::dontSendNotification);
        cpuLabel.setColour(juce::Label::textColourId,
                           cpu < 3.0f ? Theme::accentGreen : (cpu < 10.0f ? Theme::accentGold : Theme::accentRed));
    }
}

void FlexWarpEditor::timerCallback() {
    attachEdisonDropTargetIfReady();

    const bool playing = processor.isPlaying();
    const bool recording = processor.isRecording();

    if (playBtn.getToggleState() != playing) {
        playBtn.setToggleState(playing, juce::dontSendNotification);
        playBtn.setButtonText(playing ? "Pause" : "Play");
    }
    if (recBtn.getToggleState() != recording)
        recBtn.setToggleState(recording, juce::dontSendNotification);
    if (loopBtn.getToggleState() != processor.isLoopEnabled())
        loopBtn.setToggleState(processor.isLoopEnabled(), juce::dontSendNotification);

    undoBtn.setEnabled(processor.canUndo());
    redoBtn.setEnabled(processor.canRedo());

    const bool hasRef = processor.hasReferenceClip();
    if (hasRef != lastHadReference) {
        lastHadReference = hasRef;
        resized();
    }

    const uint64_t uiVer = processor.getUiChangeCounter();
    const bool uiChanged = (uiVer != lastObservedUiCounter);
    if (uiChanged) {
        lastObservedUiCounter = uiVer;
        updateBpmDisplay();
        updateStatusText();
        timeline.repaint();
    } else {
        // Refresh status/CPU text cleanly at ~6 Hz instead of 30 Hz
        if (++statusRefreshDiv >= 5) {
            statusRefreshDiv = 0;
            updateBpmDisplay();
            updateStatusText();
        }
        // During playback, timeline.paint() only blits the cached bitmap + 1 playhead line!
        if (playing || recording)
            timeline.repaint();
    }
}

bool FlexWarpEditor::keyPressed(const juce::KeyPress& key) {
    if (key == juce::KeyPress::spaceKey) {
        processor.togglePlay();
        return true;
    }
    if (key.getModifiers().isCommandDown()) {
        if (key.getKeyCode() == 'V' || key.getKeyCode() == 'v') {
            pasteAudioFromClipboard(key.getModifiers().isShiftDown());
            return true;
        }
        if (key.getKeyCode() == 'Z' || key.getKeyCode() == 'z') {
            if (key.getModifiers().isShiftDown())
                processor.redo();
            else
                processor.undo();
            timeline.repaint();
            return true;
        }
        if (key.getKeyCode() == 'Y' || key.getKeyCode() == 'y') {
            processor.redo();
            timeline.repaint();
            return true;
        }
    }
    if (key.getTextCharacter() == 'q' || key.getTextCharacter() == 'Q') {
        processor.quantizeAllVisibleTransients();
        timeline.repaint();
        return true;
    }
    if (key.getTextCharacter() == 'c' || key.getTextCharacter() == 'C') {
        if (auto* p = processor.getAPVTS().getParameter("clickEnabled"))
            p->setValueNotifyingHost(p->getValue() > 0.5f ? 0.0f : 1.0f);
        return true;
    }
    if (key.getTextCharacter() == 'b' || key.getTextCharacter() == 'B') {
        if (auto* p = processor.getAPVTS().getParameter("bypassWarp"))
            p->setValueNotifyingHost(p->getValue() > 0.5f ? 0.0f : 1.0f);
        return true;
    }
    if (key.getTextCharacter() == '0') {
        timeline.resetZoom();
        return true;
    }
    return false;
}

} // namespace flexwarp
