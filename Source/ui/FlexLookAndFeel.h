#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace flexwarp {

namespace Theme {
    inline const juce::Colour bgDark        { 0xff121418 };
    inline const juce::Colour panelBg       { 0xff1a1d24 };
    inline const juce::Colour controlBg     { 0xff252a34 };
    inline const juce::Colour controlHover  { 0xff2f3644 };
    inline const juce::Colour border        { 0xff323846 };
    inline const juce::Colour textPrimary   { 0xffedf1f7 };
    inline const juce::Colour textMuted     { 0xff939dad };

    inline const juce::Colour accentGold    { 0xfff5b742 }; // Active warp markers & Quantize CTA
    inline const juce::Colour accentCyan    { 0xff38bdf8 }; // Stretched longer tint & main wave
    inline const juce::Colour accentOrange  { 0xfffb923c }; // Shortened tint
    inline const juce::Colour accentViolet  { 0xffa78bfa }; // Reference track overlay
    inline const juce::Colour accentGreen   { 0xff34d399 }; // Beat 1 anchor / synced
    inline const juce::Colour accentRed     { 0xffef4444 }; // Record / Playhead
}

class FlexLookAndFeel : public juce::LookAndFeel_V4 {
public:
    FlexLookAndFeel() {
        setColour(juce::ResizableWindow::backgroundColourId, Theme::bgDark);
        setColour(juce::TextButton::buttonColourId, Theme::controlBg);
        setColour(juce::TextButton::buttonOnColourId, Theme::accentGold);
        setColour(juce::TextButton::textColourOffId, Theme::textPrimary);
        setColour(juce::TextButton::textColourOnId, juce::Colour(0xff121418));
        setColour(juce::ComboBox::backgroundColourId, Theme::controlBg);
        setColour(juce::ComboBox::outlineColourId, Theme::border);
        setColour(juce::ComboBox::textColourId, Theme::textPrimary);
        setColour(juce::ComboBox::arrowColourId, Theme::textMuted);
        setColour(juce::PopupMenu::backgroundColourId, Theme::panelBg);
        setColour(juce::PopupMenu::textColourId, Theme::textPrimary);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, Theme::accentGold.withAlpha(0.25f));
        setColour(juce::Slider::backgroundColourId, Theme::controlBg);
        setColour(juce::Slider::trackColourId, Theme::accentCyan);
        setColour(juce::Slider::thumbColourId, Theme::textPrimary);
        setColour(juce::Label::textColourId, Theme::textPrimary);
        setColour(juce::TextEditor::backgroundColourId, Theme::bgDark);
        setColour(juce::TextEditor::outlineColourId, Theme::border);
        setColour(juce::TextEditor::focusedOutlineColourId, Theme::accentGold);
        setColour(juce::TextEditor::textColourId, Theme::textPrimary);
    }

    void drawButtonBackground(juce::Graphics& g,
                              juce::Button& button,
                              const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        auto fill = backgroundColour;
        if (shouldDrawButtonAsDown)
            fill = fill.darker(0.15f);
        else if (shouldDrawButtonAsHighlighted)
            fill = fill.brighter(0.12f);

        g.setColour(fill);
        g.fillRoundedRectangle(bounds, 5.0f);

        g.setColour(button.getToggleState() ? fill.brighter(0.25f) : Theme::border);
        g.drawRoundedRectangle(bounds, 5.0f, 1.0f);
    }

    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float /*minSliderPos*/, float /*maxSliderPos*/,
                          juce::Slider::SliderStyle style, juce::Slider& slider) override {
        if (style != juce::Slider::LinearHorizontal) {
            LookAndFeel_V4::drawLinearSlider(g, x, y, width, height, sliderPos, 0.0f, 0.0f, style, slider);
            return;
        }

        const float trackH = 4.0f;
        const float cy = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        juce::Rectangle<float> track(static_cast<float>(x), cy - trackH * 0.5f, static_cast<float>(width), trackH);

        g.setColour(Theme::bgDark);
        g.fillRoundedRectangle(track, 2.0f);

        const float filledW = std::max(0.0f, sliderPos - static_cast<float>(x));
        g.setColour(slider.findColour(juce::Slider::trackColourId));
        g.fillRoundedRectangle(track.withWidth(filledW), 2.0f);

        const float thumbR = 5.5f;
        g.setColour(Theme::textPrimary);
        g.fillEllipse(sliderPos - thumbR, cy - thumbR, thumbR * 2.0f, thumbR * 2.0f);
        g.setColour(Theme::bgDark);
        g.drawEllipse(sliderPos - thumbR, cy - thumbR, thumbR * 2.0f, thumbR * 2.0f, 1.0f);
    }
};

} // namespace flexwarp
