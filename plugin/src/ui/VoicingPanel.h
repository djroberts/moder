#pragma once

#include "Knob.h"
#include "Widgets.h"

namespace moder
{

/** Voicing strip for the header (aptum's VoicingPanel, compact form):
    MODE [Poly v]  |  GLIDE (o) 80 ms  |  Always [ ] */
class VoicingPanel final : public juce::Component
{
public:
    VoicingPanel (juce::AudioProcessorValueTreeState& state, juce::Colour accent);

    /** Width the strip needs. */
    static constexpr int preferredWidth = 16 + 44 + 96 + 28 + 46 + 88 + 24 + 84 + 16;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    Selector mode;
    Knob glide;
    juce::ToggleButton always;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> alwaysAttachment;

    juce::Rectangle<int> modeLabel, glideLabel;
    std::vector<int> dividers;
};

} // namespace moder
