#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace moder
{

/** Rotary knob with a name above and the value below, bound to an APVTS parameter (aptum's Knob,
    without the mod-matrix rings: Moder has no mod matrix yet). */
class Knob final : public juce::Component
{
public:
    Knob (juce::AudioProcessorValueTreeState& state, const juce::String& paramID,
          const juce::String& name, juce::Colour accent);

    void resized() override;
    void paintOverChildren (juce::Graphics&) override;

    /** Rotary area in this component's coordinates. */
    juce::Rectangle<float> getDialBounds() const;

    /** Adds a secondary -1..1 "curve" parameter: right-drag (or ctrl-drag) on the dial changes it,
        right double-click resets it, and an inner ring shows it relative to the knob's value. */
    void setCurveParameter (juce::AudioProcessorValueTreeState& state, const juce::String& curveParamID);

    /** Slider that hands right-button gestures to the knob when it has a curve parameter. */
    struct DialSlider final : public juce::Slider
    {
        std::function<bool (const juce::MouseEvent&)> onCurveDown;   // returns true if it took the gesture
        std::function<void (const juce::MouseEvent&)> onCurveDrag, onCurveUp;

        void mouseDown (const juce::MouseEvent&) override;
        void mouseDrag (const juce::MouseEvent&) override;
        void mouseUp (const juce::MouseEvent&) override;

    private:
        bool curveGesture = false;
    };

    const juce::String paramID;
    DialSlider  slider;
    juce::Label label;

private:
    juce::RangedAudioParameter* curveParam = nullptr;
    std::unique_ptr<juce::ParameterAttachment> curveAttachment;
    float curve = 0.0f, curveAtDragStart = 0.0f;
    bool draggingCurve = false;

    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
};

} // namespace moder
