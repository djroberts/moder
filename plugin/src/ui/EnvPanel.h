#pragma once

#include "EnvelopeDisplay.h"
#include "GateSocket.h"
#include "Knob.h"
#include "../Parameters.h"

namespace moder
{

/** aptum's envelope panel with Hold: AHDSR display + six knobs (the sixth, Amount, scales it as a mod source) (A / D / R also set their stage's
    curve with a right-drag). Fills one page of the MOD card (below its title and tab rows). */
class EnvPanel final : public juce::Component
{
public:
    EnvPanel (juce::AudioProcessorValueTreeState& s, int env, juce::Colour accent, EnvelopeDisplay::VoiceSource voices)
        : display (s, env, accent, std::move (voices)),
          attack  (s, params::envId (env, "attack"),  "Attack",  accent),
          hold    (s, params::envId (env, "hold"),    "Hold",    accent),
          decay   (s, params::envId (env, "decay"),   "Decay",   accent),
          sustain (s, params::envId (env, "sustain"), "Sustain", accent),
          release (s, params::envId (env, "release"), "Release", accent),
          amount  (s, params::envId (env, "amount"),  "Amount",  accent),
          gate    (params::envGateId (env))
    {
        for (auto* c : std::initializer_list<juce::Component*> { &display, &attack, &hold, &decay, &sustain, &release, &amount })
            addAndMakeVisible (c);

        // Right-drag on A / D / R bends that stage
        attack.setCurveParameter  (s, params::envId (env, "attack_curve"));
        decay.setCurveParameter   (s, params::envId (env, "decay_curve"));
        release.setCurveParameter (s, params::envId (env, "release_curve"));
    }

    void resized() override
    {
        auto b = getLocalBounds();
        auto knobs = b.removeFromBottom (96);
        b.removeFromBottom (12);
        display.setBounds (b);

        const int knobW = knobs.getWidth() / 6;
        for (auto* k : { &attack, &hold, &decay, &sustain, &release, &amount })
            k->setBounds (knobs.removeFromLeft (knobW).reduced (2, 0));
    }

private:
    EnvelopeDisplay display;
    Knob attack, hold, decay, sustain, release, amount;

public:
    GateSocket gate; // Env Gate drop target (the editor wires it)
};

} // namespace moder
