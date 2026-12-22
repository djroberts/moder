#pragma once

#include "EnvelopeDisplay.h"
#include "Knob.h"
#include "../Parameters.h"

namespace moder
{

/** aptum's envelope panel with Hold: AHDSR display + five knobs (A / D / R also set their stage's
    curve with a right-drag). Fills the whole ENV card (title row included). */
class EnvPanel final : public juce::Component
{
public:
    EnvPanel (juce::AudioProcessorValueTreeState& s, int env, juce::Colour accent, EnvelopeDisplay::VoiceSource voices)
        : display (s, env, accent, std::move (voices)),
          attack  (s, params::envId (env, "attack"),  "Attack",  accent),
          hold    (s, params::envId (env, "hold"),    "Hold",    accent),
          decay   (s, params::envId (env, "decay"),   "Decay",   accent),
          sustain (s, params::envId (env, "sustain"), "Sustain", accent),
          release (s, params::envId (env, "release"), "Release", accent)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &display, &attack, &hold, &decay, &sustain, &release })
            addAndMakeVisible (c);

        // Right-drag on A / D / R bends that stage
        attack.setCurveParameter  (s, params::envId (env, "attack_curve"));
        decay.setCurveParameter   (s, params::envId (env, "decay_curve"));
        release.setCurveParameter (s, params::envId (env, "release_curve"));
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced (18, 0);
        b.removeFromTop (40);   // title row
        b.removeFromBottom (14);

        auto knobs = b.removeFromBottom (96);
        b.removeFromBottom (14);
        display.setBounds (b);

        const int knobW = knobs.getWidth() / 5;
        for (auto* k : { &attack, &hold, &decay, &sustain, &release })
            k->setBounds (knobs.removeFromLeft (knobW).reduced (2, 0));
    }

private:
    EnvelopeDisplay display;
    Knob attack, hold, decay, sustain, release;
};

} // namespace moder
