#pragma once

#include <juce_core/juce_core.h>

// Parameter IDs. Choice orders are saved in state: append only.
namespace params {

inline const juce::StringArray generatorTypes{"Off", "Basic", "Waveform", "Wavetable", "Custom", "Noise"};
enum GeneratorType { TypeOff = 0, TypeBasic, TypeWaveform, TypeWavetable, TypeCustom, TypeNoise };

// moder::NoiseType order (append only).
inline const juce::StringArray noiseTypes{"White", "Pink", "Arcade", "Brown", "Blue", "Dust", "Metallic"};

inline const juce::StringArray basicShapes{"Sine", "Saw", "Pulse", "Triangle"};
enum BasicShape { ShapeSine = 0, ShapeSaw, ShapePulse, ShapeTriangle };

// Analog character models for Basic shapes (moder::AnalogModel order).
// Unison extras (moder::StackInterval / StackDirection / StackAssign / DetuneCurve order).
inline const juce::StringArray stackIntervals{"Octaves", "Oct + 5th", "Major", "Minor", "Sus 4", "7th"};
inline const juce::StringArray stackDirections{"Up", "Down", "Centered"};
inline const juce::StringArray stackAssigns{"Outward", "Alternate", "Low > High", "Scatter"};
inline const juce::StringArray detuneCurves{"Linear", "Super", "Inverse", "Random"};

// moder::WarpMode order (append only). Grouped in the UI: phase 1.., amplitude 15.., spectral 27.., cross-slot 32..
inline const juce::StringArray warpModes{
    "Off",
    "Sync", "Bend +", "Bend -", "Mirror", "Skew", "Slice", "Flip", "Quantize", "Wobble", "Pinch", "Soft Sync", "FM", "Self PM", "Jitter",
    "Fold", "Clip", "Rectify", "Drive", "Bias", "Crush", "Chebyshev", "AM", "RM", "Noise", "Sub", "Window",
    "Hollow", "Tilt", "Formant", "Scramble", "Comb",
    "Slot FM", "Slot AM", "Slot RM", "Slot Shape"};
inline const juce::StringArray warpSources{"Slot 1", "Slot 2", "Slot 3", "Slot 4", "Slot 5", "Slot 6", "Slot 7", "Slot 8"};

// Oversampling of a warped slot: Off, 2x .. 16x (factor = 1 << index), or Auto (from the pitch played).
// Append only: Auto was added last so saved choices keep their meaning.
inline const juce::StringArray oversampleModes{"Off", "2x", "4x", "8x", "16x", "Auto"};
inline constexpr int kOversampleAuto = 5;
inline constexpr int kDefaultOversample = kOversampleAuto;

// For now the oversampling is always Auto: the selector is hidden and the saved choice is ignored.
// Set to true to bring the dropdown back and honour it (the parameter itself is kept in the layout).
inline constexpr bool kOversampleUserSelectable = false;

inline const juce::StringArray analogModels{"Ideal", "Mini D", "Curtis 3340", "SSM 2030", "OB SEM", "Juno DCO"};

inline juce::String oscId(int osc, const char* name) { return "osc" + juce::String(osc) + "_" + name; }
inline juce::String slotId(int osc, int slot, const char* name) {
    return "osc" + juce::String(osc) + "_s" + juce::String(slot + 1) + "_" + name;
}
inline juce::String envId(int env, const char* name) { return "env" + juce::String(env) + "_" + name; }

// Warp stage 1 keeps the original ids (warp_mode / warp_amount); stages 2..4 are warp2_*, warp3_*, warp4_*.
inline juce::String warpModeId(int osc, int slot, int stage) {
    return slotId(osc, slot, stage == 0 ? "warp_mode" : ("warp" + juce::String(stage + 1) + "_mode").toRawUTF8());
}
inline juce::String warpSecondId(int osc, int slot, int stage) {
    return slotId(osc, slot, ("warp" + juce::String(stage + 1) + "_second").toRawUTF8());
}
inline juce::String warpSourceId(int osc, int slot, int stage) {
    return slotId(osc, slot, ("warp" + juce::String(stage + 1) + "_source").toRawUTF8());
}
inline juce::String warpAmountId(int osc, int slot, int stage) {
    return slotId(osc, slot, stage == 0 ? "warp_amount" : ("warp" + juce::String(stage + 1) + "_amount").toRawUTF8());
}

// Non-parameter state (ValueTree properties): file paths per slot.
inline juce::Identifier slotPathProperty(int osc, int slot, bool wavetable) {
    return slotId(osc, slot, wavetable ? "wavetable_path" : "waveform_path");
}

// Custom (sculpted) waves: six mood sliders per slot (-1..1) shape the stored cycle, which is saved as a
// base64 property of the plugin state.
inline const juce::StringArray moodNames{"Bright", "Hollow", "Gritty", "Warm", "Nasal", "Fat"};
inline juce::String moodId(int osc, int slot, int mood) {
    return slotId(osc, slot, ("mood_" + moodNames[mood].toLowerCase()).toRawUTF8());
}
inline juce::Identifier slotCycleProperty(int osc, int slot) { return slotId(osc, slot, "custom_cycle"); }   // v1: one float cycle (still read)
inline juce::Identifier slotFramesProperty(int osc, int slot) { return slotId(osc, slot, "custom_frames"); }  // count + int16 frames

inline const juce::String masterLevel{"master_level"};

} // namespace params
