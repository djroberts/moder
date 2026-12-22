#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace moder
{

class ModerLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    ModerLookAndFeel();

    /** Re-reads the theme tokens (after theme::setDark). */
    void refreshColours();

    void drawRotarySlider (juce::Graphics&, int x, int y, int width, int height, float sliderPos,
                           float rotaryStartAngle, float rotaryEndAngle, juce::Slider&) override;

    void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;

    void drawComboBox (juce::Graphics&, int width, int height, bool isButtonDown,
                       int buttonX, int buttonY, int buttonW, int buttonH, juce::ComboBox&) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    void positionComboBoxText (juce::ComboBox&, juce::Label&) override;
    juce::Font getPopupMenuFont() override;

    juce::Label* createSliderTextBox (juce::Slider&) override;
    juce::Font getLabelFont (juce::Label&) override;

    juce::Rectangle<int> getTooltipBounds (const juce::String& tipText, juce::Point<int> screenPos,
                                           juce::Rectangle<int> parentArea) override;
    void drawTooltip (juce::Graphics&, const juce::String& text, int width, int height) override;

    /** Draws a rounded white card with soft shadow, as used for every panel. */
    static void drawCard (juce::Graphics&, juce::Rectangle<float> bounds, float radius = 14.0f);
};

} // namespace moder
