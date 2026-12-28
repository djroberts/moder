#pragma once

#include "Knob.h"
#include "Widgets.h"
#include "../PluginProcessor.h"

namespace moder
{

/** Seven-way shape picker drawn as icons, bound to the LFO shape parameter (aptum's). */
class LfoShapeSelector final : public juce::Component, public juce::SettableTooltipClient
{
public:
    LfoShapeSelector (juce::RangedAudioParameter& param, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;

    std::function<void()> onPicked;   // a shape was clicked (also the current one)

private:
    juce::Rectangle<float> segment (int index) const;

    juce::Colour accent;
    int selected = 0;
    juce::ParameterAttachment attachment;
};

/** One LFO cycle (with phase offset and smoothing), aptum's. Random shapes trace the real output
    while playing. A dot follows the newest voice's LFO, smaller dots the other recent notes. Nothing
    live is shown while the LFO isn't routed in the matrix. Except for the random shapes the curve can be
    pulled like the wave editor's PULL: drag it, the wheel sets the width, double-click resets. */
class LfoDisplay final : public juce::Component, private juce::Timer
{
public:
    LfoDisplay (ModerProcessor&, int lfoIndex, juce::Colour accent);   // lfoIndex 0..
    ~LfoDisplay() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseEnter (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;

    void resetPull();

private:
    void timerCallback() override;
    void applyPull();
    bool canPull() const;
    juce::Rectangle<float> plotArea() const;
    double phaseAt (float x) const;   // the LFO phase (with the phase knob) under x
    float valueAt (float y) const;

    ModerProcessor& processor;
    juce::AudioProcessorValueTreeState& state;
    int index;
    juce::Colour accent;
    float livePhase = -1.0f;
    bool wired = false;
    std::array<float, ModerProcessor::UiVoices::kVoices> voicePhases {};
    double sweep = 0.0;
    bool fastLfo = false;
    struct TracePoint { double pos; float value; };
    std::vector<TracePoint> trace;
    std::array<float, 7> last {};   // shape, phase, smooth, delay, fade, trigger, global
    ModerProcessor::LfoPull pull {}, pullBase {};
    bool pulling = false;
    double pullAt = 0.0;
    float grabValue = 0.0f, pullWidth = 0.06f;
    float hoverX = -1.0f, dragY = 0.0f;
};

/** Voice / Global switch of an LFO: a two-segment pill, the active side filled with the accent. */
class LfoScopeToggle final : public juce::Button
{
public:
    explicit LfoScopeToggle (juce::Colour accent);
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
    void mouseMove (const juce::MouseEvent&) override { repaint(); }

private:
    juce::Colour accent;
};

/** Everything on one LFO page (below the card's title and tab rows). */
class LfoPanel final : public juce::Component
{
public:
    LfoPanel (ModerProcessor&, int lfoIndex, juce::Colour accent);   // lfoIndex 0..

    void resized() override;
    void paint (juce::Graphics&) override;

    LfoScopeToggle scope;   // Voice / Global: lives in the LFO card's title row (the editor adds and places it)

private:
    void updateLook();

    LfoShapeSelector shape;
    LfoDisplay display;
    juce::ToggleButton sync;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> scopeAttachment;
    Selector trigger;
    Knob rate, division, phase, delay, fade, smooth, amount;
    juce::Rectangle<int> triggerLabel;
};

} // namespace moder
