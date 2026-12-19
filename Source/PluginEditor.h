#pragma once

#include "PluginProcessor.h"
#include "platform/EdisonDropSupport.h"
#include "ui/FlexLookAndFeel.h"
#include "ui/WaveformTimeline.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace flexwarp {

/**
 * Draggable "DRAG -> DAW" handle: drag directly onto FL Studio's Playlist
 * to drop the rendered 24-bit quantized WAV file.
 */
class DragToDawHandle : public juce::Component,
                        public juce::SettableTooltipClient {
public:
    explicit DragToDawHandle(FlexWarpProcessor& p) : processor(p) {
        setMouseCursor(juce::MouseCursor::DraggingHandCursor);
        setTooltip("Drag directly onto your DAW playlist (e.g. FL Studio) to drop the quantized WAV");
    }

    void paint(juce::Graphics& g) override {
        auto b = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(isHovered ? Theme::accentGold.withAlpha(0.28f) : Theme::controlBg);
        g.fillRoundedRectangle(b, 5.0f);
        g.setColour(Theme::accentGold.withAlpha(0.85f));
        g.drawRoundedRectangle(b, 5.0f, 1.0f);

        g.setColour(Theme::accentGold);
        g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
        g.drawText("DRAG -> DAW", getLocalBounds(), juce::Justification::centred);
    }

    void mouseEnter(const juce::MouseEvent&) override { isHovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override  { isHovered = false; repaint(); }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (!dragStarted && e.getDistanceFromDragStart() > 4) {
            dragStarted = true;
            const auto wav = processor.prepareDragToDawWav();
            if (wav.existsAsFile()) {
                juce::DragAndDropContainer::performExternalDragDropOfFiles({ wav.getFullPathName() }, false, this);
            }
        }
    }

    void mouseUp(const juce::MouseEvent&) override { dragStarted = false; }

private:
    FlexWarpProcessor& processor;
    bool isHovered = false;
    bool dragStarted = false;
};

class FlexWarpEditor : public juce::AudioProcessorEditor,
                       private juce::Timer {
public:
    explicit FlexWarpEditor(FlexWarpProcessor& processor);
    ~FlexWarpEditor() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    void timerCallback() override;
    void attachEdisonDropTargetIfReady();
    void openTargetFilePicker();
    void openReferenceFilePicker();
    void pasteAudioFromClipboard(bool intoReference);
    void handleTapTempo();
    void updateBpmDisplay();
    void updateDetectedTempoBadge();
    void updateSensitivityLabel();
    void updateStatusText();
    void updateDrawerVisibility();

    FlexWarpProcessor& processor;
    FlexLookAndFeel lookAndFeel;
    juce::TooltipWindow tooltipWindow { this, 450 };
    EdisonDropSupport edisonDrop;
    std::unique_ptr<juce::FileChooser> activeFileChooser;
    bool showMoreDrawer = false;

    // Row 1 - Clean Primary Bar
    juce::TextButton playBtn      { "Play" };
    juce::TextButton stopBtn      { "Stop" };
    juce::TextEditor bpmEditor;
    juce::TextButton syncBpmBtn   { "DAW" };
    juce::ComboBox timeSigBox;
    juce::ComboBox gridBox;
    juce::TextButton quantizeBtn  { "QUANTIZE" };
    juce::TextButton clickBtn     { "Click" };
    juce::TextButton loadRefBtn   { "+ Ref" };
    juce::TextButton refModeBtn   { "Split" };
    juce::TextButton refMuteBtn   { "Mute" };
    juce::TextButton clearRefBtn  { "x" };
    juce::TextButton undoBtn      { "Undo" };
    juce::TextButton redoBtn      { "Redo" };
    DragToDawHandle dragToDawBtn;
    juce::TextButton moreBtn      { "More v" };

    // Row 2 - Minimal Flex Strip (core musical controls only)
    juce::ComboBox modeBox;
    juce::Label sensLbl           { {}, "Sens 55%" };
    juce::Slider sensSlider;
    juce::Label shortenLbl        { {}, "Shorten" };
    juce::Slider shortenSlider;
    juce::TextButton detectTempoBtn { "Detect BPM" };
    juce::TextButton detectedBpmBtn { "Est: --" };
    juce::TextButton snapBtn      { "Snap" };
    juce::TextButton bypassBtn    { "Orig A/B" };

    // Collapsible Row 3 - Secondary / Advanced Tools ("More" Drawer)
    juce::TextButton loadTargetBtn   { "Open Audio" };
    juce::TextButton pasteEdisonBtn  { "Paste Edison" };
    juce::TextButton recBtn          { "Rec" };
    juce::TextButton syncPlayBtn     { "Sync Play" };
    juce::TextButton loopBtn         { "Loop" };
    juce::TextButton tapBpmBtn       { "Tap" };
    juce::TextButton halfBpmBtn      { "/2" };
    juce::TextButton doubleBpmBtn    { "x2" };
    juce::Label strengthLbl          { {}, "Str" };
    juce::Slider strengthSlider;
    juce::Label swingLbl             { {}, "Swg" };
    juce::Slider swingSlider;
    juce::Label clickVolLbl          { {}, "Click" };
    juce::Slider clickVolSlider;
    juce::Label refVolLbl            { {}, "Ref" };
    juce::Slider refVolSlider;
    juce::TextButton atkProtectBtn   { "Keep Atk" };
    juce::TextButton clearMarkersBtn { "Clear" };
    juce::TextButton exportBtn       { "Export" };

    // Main Interactive Canvas
    WaveformTimeline timeline;

    // Bottom Status Bar
    juce::Label statusLabel;
    juce::Label cpuLabel;

    // APVTS attachments
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncBpmAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> timeSigAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> gridAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> detectTempoAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> strengthAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> swingAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> clickAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> clickVolAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> modeAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> sensAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> shortenAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> atkProtectAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> refMuteAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> refVolAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> bypassAtt;

    std::vector<double> tapTimestampsMs;
    uint64_t lastObservedUiCounter = 0;
    bool lastHadReference = false;
    int statusRefreshDiv = 0;
    juce::String transientToastText;
    double toastExpiresAtMs = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FlexWarpEditor)
};

} // namespace flexwarp
