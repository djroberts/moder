#include "VoicingPanel.h"
#include "Theme.h"
#include "../Parameters.h"

namespace moder
{

VoicingPanel::VoicingPanel (juce::AudioProcessorValueTreeState& s, juce::Colour accent)
    : mode  (s, params::voiceMode, accent, "Poly: chords. Mono: one voice, overlapping notes glide without retriggering. "
                                           "Legato: polyphonic, but a note played while another is held doesn't retrigger envelopes / LFOs"),
      glide (s, params::glideTime, "Glide", accent)
{
    always.setButtonText ("Always");
    always.setColour (juce::ToggleButton::tickColourId, accent);
    always.setTooltip ("Glide on every note, not only when notes overlap");
    glide.slider.setTooltip ("Glide (portamento) time");

    for (auto* c : std::initializer_list<juce::Component*> { &mode, &glide, &always })
        addAndMakeVisible (c);

    alwaysAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (s, params::glideAlways, always);
}

void VoicingPanel::paint (juce::Graphics& g)
{
    // Soft pill holding the strip, thin dividers between the groups
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (theme::panel);
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    g.setColour (theme::panelBorder);
    g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 1.0f);
    for (auto x : dividers)
        g.drawVerticalLine (x, r.getY() + 9.0f, r.getBottom() - 9.0f);

    g.setColour (theme::textMuted);
    g.setFont (theme::font (11.5f, true));
    g.drawText ("MODE", modeLabel, juce::Justification::centredLeft);
    g.drawText ("GLIDE", glideLabel, juce::Justification::centredLeft);
}

void VoicingPanel::resized()
{
    glide.label.setVisible (false);
    glide.slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 54, 16);
    dividers.clear();

    auto b = getLocalBounds().reduced (16, 0);
    modeLabel = b.removeFromLeft (44);
    mode.setBounds (b.removeFromLeft (96).withSizeKeepingCentre (96, 24));
    b.removeFromLeft (14);
    dividers.push_back (b.getX());
    b.removeFromLeft (14);

    glideLabel = b.removeFromLeft (46);
    auto knob = b.removeFromLeft (34 + 54);
    glide.setBounds (knob.withTrimmedTop (-14).reduced (0, 2));   // label row (hidden) sits above the strip
    b.removeFromLeft (10);
    dividers.push_back (b.getX());
    b.removeFromLeft (14);

    always.setBounds (b.removeFromLeft (84).withSizeKeepingCentre (84, 24));
}

} // namespace moder
