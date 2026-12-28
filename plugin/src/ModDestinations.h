#pragma once

#include <juce_core/juce_core.h>

#include "Parameters.h"
#include "moder/Modulation.h"
#include "moder/Warp.h"

#include <vector>

namespace params {

// Everything a mod route can move. `id` is the parameter id of the knob (saved in the patch), or a
// virtual id for destinations without a knob of their own (osc pitch). Menus group by `menu`
// ("Osc 1/Slot 2"), the matrix shows `fullName()`.
struct ModDest {
    juce::String id;
    juce::String menu;  // "/"-separated sub-menu path
    juce::String group; // short owner for full names: "Osc 1 Slot 2", "Voice A1", "LFO 1"
    juce::String name;  // "Level"
    moder::ModTarget target;
    bool isVirtual = false;

    juce::String fullName() const { return group + " " + name; }
    // After the voices (bus volume / pan / effects): only global sources reach it (see moder::sourceIsGlobal).
    bool isGlobal() const { return moder::isGlobalParam(target.param); }
};

const std::vector<ModDest>& modDestinations();

// The destination a knob with this parameter id modulates (aliases included: an oscillator's Octave
// and Step knobs take its pitch), or nullptr.
const ModDest* findModDest(const juce::String& paramId);

// By destination id (as saved in the matrix), or nullptr.
const ModDest* modDestById(const juce::String& id);

} // namespace params
