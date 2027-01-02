#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>
#include <iterator>
#include <utility>
#include <vector>

// Parameter IDs. Choice orders are saved in state: append only.
namespace params {

inline const juce::StringArray generatorTypes{"Off", "Basic", "Waveform", "Wavetable", "Custom", "Noise", "FM", "Multisample", "Spectral", "WaveChain", "Granular", "SID", "Physical", "Phase Dist"};
enum GeneratorType { TypeOff = 0, TypeBasic, TypeWaveform, TypeWavetable, TypeCustom, TypeNoise, TypeFm, TypeMultisample, TypeSpectral, TypeWaveChain, TypeGranular, TypeVco64, TypePhysical, TypePhaseDist };

// Physical slots: what excites the resonator, and the resonator (moder::PhysExciter / PhysResonator order).
inline const juce::StringArray physExciters{"Pluck", "Strike", "Bow", "Blow", "Noise"};
inline const juce::StringArray physResonators{"String", "Tube", "Modal"};
inline const juce::StringArray physBridges{"Flat", "Buzz", "Rattle"};

// VCO64 slots: the waveform (choice index + 1 = the chip's waveform bits, see moder::Vco64Settings) and ring modulation.
inline const juce::StringArray vco64Waves{"Triangle", "Saw", "Tri + Saw", "Pulse", "Tri + Pulse", "Saw + Pulse", "Tri + Saw + Pulse"};
inline constexpr int kVco64MaxVoices = 3;
inline const juce::StringArray vco64RingModes{"Track", "Fixed"}; // Track: Ring pitch above the note; Fixed: Ring Hz
inline const juce::StringArray vco64ArpModes{"Off", "Up", "Down", "Ping-Pong"}; // moder::kVco64Arp* order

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
inline juce::String envGateId(int env) { return envId(env, "gate"); } // virtual mod destination: no parameter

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
inline juce::Identifier slotMultisampleProperty(int osc, int slot) { return slotId(osc, slot, "multisample_path"); } // an .sfz file
inline juce::Identifier slotSpectralProperty(int osc, int slot) { return slotId(osc, slot, "spectral_path"); } // audio or .sfz
inline juce::Identifier slotGranularProperty(int osc, int slot) { return slotId(osc, slot, "granular_path"); } // audio or .sfz

// Custom (sculpted) waves: six mood sliders per slot (-1..1) shape the stored cycle, which is saved as a
// base64 property of the plugin state.
inline const juce::StringArray moodNames{"Bright", "Hollow", "Gritty", "Warm", "Nasal", "Fat"};
inline juce::String moodId(int osc, int slot, int mood) {
    return slotId(osc, slot, ("mood_" + moodNames[mood].toLowerCase()).toRawUTF8());
}
inline juce::Identifier slotCycleProperty(int osc, int slot) { return slotId(osc, slot, "custom_cycle"); }   // v1: one float cycle (still read)
inline juce::Identifier slotFramesProperty(int osc, int slot) { return slotId(osc, slot, "custom_frames"); }  // count + int16 frames

// Macro knobs macro1 .. macro8 (0..1): mod sources "Macro 1" .. "Macro 8".
inline constexpr int kNumMacros = 8;
inline juce::String macroId(int macro) { return "macro" + juce::String(macro + 1); } // macro 0..
// A macro's name: a state property (absent = "Macro N"), see ModerProcessor::macroName
inline juce::Identifier macroNameProperty(int macro) { return macroId(macro) + "_name"; }
inline constexpr int kMacroNameMaxLength = 24;
// Voicing (global): Poly / Mono / Legato, glide time (ms), glide on every note
inline const juce::String voiceMode{"voice_mode"};
inline const juce::String glideTime{"voice_glide"};
inline const juce::String glideAlways{"voice_glide_always"};

// ---------------------------------------------------------------------------------------------
// Oscillators. Oscillators are numbered 1..kNumOscs in ids (osc1_*, osc2_* ...). Generator slots are
// addressed by a flat key across all oscillators: key = (osc - 1) * 8 + slot. The processor's slot
// APIs (sources, custom waves, displays) take keys.
inline constexpr int kNumOscs = 8;
inline constexpr int kSlotsPerOsc = 8;
inline constexpr int kNumSlotKeys = kNumOscs * kSlotsPerOsc;
inline int slotKey(int osc, int slot) { return (osc - 1) * kSlotsPerOsc + slot; }
inline int keyOsc(int key) { return key / kSlotsPerOsc + 1; }
inline int keySlot(int key) { return key % kSlotsPerOsc; }

inline juce::String keyId(int key, const char* name) { return slotId(keyOsc(key), keySlot(key), name); }
inline juce::String warpModeId(int key, int stage) { return warpModeId(keyOsc(key), keySlot(key), stage); }
inline juce::String warpSecondId(int key, int stage) { return warpSecondId(keyOsc(key), keySlot(key), stage); }
inline juce::String warpSourceId(int key, int stage) { return warpSourceId(keyOsc(key), keySlot(key), stage); }
inline juce::String warpAmountId(int key, int stage) { return warpAmountId(keyOsc(key), keySlot(key), stage); }
inline juce::String moodId(int key, int mood) { return moodId(keyOsc(key), keySlot(key), mood); }
inline juce::Identifier slotPathProperty(int key, bool wavetable) { return slotPathProperty(keyOsc(key), keySlot(key), wavetable); }
inline juce::Identifier slotMultisampleProperty(int key) { return slotMultisampleProperty(keyOsc(key), keySlot(key)); }
inline juce::Identifier slotSpectralProperty(int key) { return slotSpectralProperty(keyOsc(key), keySlot(key)); }
inline juce::Identifier slotGranularProperty(int key) { return slotGranularProperty(keyOsc(key), keySlot(key)); }
inline juce::Identifier slotCycleProperty(int key) { return slotCycleProperty(keyOsc(key), keySlot(key)); }
inline juce::Identifier slotFramesProperty(int key) { return slotFramesProperty(keyOsc(key), keySlot(key)); }

// ---------------------------------------------------------------------------------------------
// FM slots (type FM): six operators. Only FM Amount and Feedback are host parameters (osc1_s1_fm_amount,
// osc1_s1_fm_feedback). The routing matrix and the operators' settings live in the processor's FM store, saved in
// the state (an FM child); operator levels are matrix destinations with ids osc1_s1_fmop2_level.
inline constexpr int kNumFmOps = 6;
inline constexpr int kNumFmAlgorithms = 32; // routing presets
inline constexpr int kFmOut = kNumFmOps;    // the "from" index of a routing's output column
// An operator's settings, in store order (append only).
// The Dx fields are the DX7 operator (raw DX7 values), used while the slot is in DX7 mode (FmVoiceField FmvDx).
enum FmField {
    FmCoarse = 0, FmFine, FmDetune, FmFixed, FmFixedHz, FmLevel, FmVelocity, FmKeyScale,
    FmAttack, FmHold, FmDecay, FmSustain, FmRelease,
    FmDxR1, FmDxR2, FmDxR3, FmDxR4, FmDxL1, FmDxL2, FmDxL3, FmDxL4,
    FmDxOut, FmDxVel, FmDxAms, FmDxRateScale, FmDxBreak, FmDxLeftDepth, FmDxRightDepth, FmDxLeftCurve, FmDxRightCurve, FmDxDetune,
    // Chip operator registers (voice mode with a chip model, see moder::FmOperator::Chip)
    FmChAr, FmChD1r, FmChD2r, FmChRr, FmChSl, FmChTl, FmChKs, FmChMul, FmChDt1, FmChDt2, FmChAm, FmChSsg, FmChWave, FmChKsl,
    FmChSus, FmChVib,
    kNumFmFields
};
inline const char* const fmFieldNames[kNumFmFields] = {
    "coarse", "fine", "detune", "fixed", "hz", "level", "velocity", "keyscale",
    "attack", "hold", "decay", "sustain", "release",
    "dx_r1", "dx_r2", "dx_r3", "dx_r4", "dx_l1", "dx_l2", "dx_l3", "dx_l4",
    "dx_out", "dx_vel", "dx_ams", "dx_rs", "dx_bp", "dx_ld", "dx_rd", "dx_lc", "dx_rc", "dx_det",
    "ch_ar", "ch_d1r", "ch_d2r", "ch_rr", "ch_sl", "ch_tl", "ch_ks", "ch_mul", "ch_dt1", "ch_dt2", "ch_am", "ch_ssg", "ch_wave", "ch_ksl",
    "ch_sus", "ch_vib"};
// An FM slot's voice-wide settings (append only): voice mode, its pitch envelope, LFO and transpose; the engine model
// and the chip models' LFO / sensitivities / output character.
enum FmVoiceField {
    FmvDx = 0, FmvPitchR1, FmvPitchR2, FmvPitchR3, FmvPitchR4, FmvPitchL1, FmvPitchL2, FmvPitchL3, FmvPitchL4,
    FmvLfoSpeed, FmvLfoDelay, FmvLfoPmd, FmvLfoAmd, FmvLfoWave, FmvLfoSync, FmvPitchModSens, FmvOscSync, FmvTranspose,
    FmvModel, FmvChLfoFreq, FmvChLfoOn, FmvChAmd, FmvChPmd, FmvChLfoWave, FmvChAms, FmvChPms, FmvChDeepAm, FmvChDeepVib,
    FmvChCharacter,
    kNumFmVoiceFields
};
inline const char* const fmVoiceFieldNames[kNumFmVoiceFields] = {
    "dx", "pr1", "pr2", "pr3", "pr4", "pl1", "pl2", "pl3", "pl4",
    "lfo_speed", "lfo_delay", "lfo_pmd", "lfo_amd", "lfo_wave", "lfo_sync", "pms", "osc_sync", "transpose",
    "model", "ch_lfo", "ch_lfo_on", "ch_amd", "ch_pmd", "ch_lfo_wave", "ch_ams", "ch_pms", "ch_deep_am", "ch_deep_vib",
    "ch_character"};
// The engine models (moder::FmChipModel order) and their short names.
inline const juce::StringArray fmModels{"6-op Classic", "4-op Arcade", "4-op Console", "2/4-op PC"};
inline const juce::StringArray fmModelShort{"6-OP", "4-OP ARC", "4-OP CON", "PC"};
inline const juce::StringArray chipLfoWaves{"Saw", "Square", "Triangle", "Noise"};
inline const juce::StringArray pcWaves{"Sine", "Half Sine", "Abs Sine", "Pulse Sine", "Alt Sine", "Camel Sine", "Square", "Log Saw"};
inline const juce::StringArray dxLfoWaves{"Triangle", "Saw Down", "Saw Up", "Square", "Sine", "S&H"};
inline const juce::StringArray dxCurves{"-LIN", "-EXP", "+EXP", "+LIN"};
inline int fmFieldIndex(const juce::String& name) {
    for (int f = 0; f < kNumFmFields; ++f)
        if (name == fmFieldNames[f])
            return f;
    return -1;
}
// The frequency ratio of a coarse / fine pair: coarse 0 = 0.5, else coarse; fine adds up to +99 % of it.
inline float fmRatio(float coarse, float fine) {
    const int c = juce::roundToInt(coarse);
    return (c <= 0 ? 0.5f : static_cast<float>(c)) * (1.0f + fine);
}
inline juce::String fmOpId(int key, int op, const char* field) { // op 0..5
    return keyId(key, ("fmop" + juce::String(op + 1) + "_" + field).toRawUTF8());
}
// Parses an operator id ("osc1_s2_fmop3_level") into slot key, operator and field; false if it is not one.
inline bool parseFmOpId(const juce::String& id, int& key, int& op, int& field) {
    const int at = id.indexOf("_fmop");
    if (!id.startsWith("osc") || at < 0)
        return false;
    const auto head = id.substring(3, at); // "1_s2"
    const int us = head.indexOf("_s");
    if (us <= 0)
        return false;
    const int osc = head.substring(0, us).getIntValue(), slot = head.substring(us + 2).getIntValue() - 1;
    const auto rest = id.substring(at + 5); // "3_level"
    const int us2 = rest.indexOfChar('_');
    if (osc < 1 || osc > kNumOscs || slot < 0 || slot >= kSlotsPerOsc || us2 <= 0)
        return false;
    key = slotKey(osc, slot);
    op = rest.substring(0, us2).getIntValue() - 1;
    field = fmFieldIndex(rest.substring(us2 + 1));
    return op >= 0 && op < kNumFmOps && field >= 0 && fmOpId(key, op, fmFieldNames[field]) == id;
}

// ---------------------------------------------------------------------------------------------
// The voice path (kVoicePath, the only path): four lanes; every slot picks the voice lanes it feeds
// (osc1_s1_lanes, a bit mask; its oscillator only groups slots under one pitch and amp envelope). A lane:
// volume, pan and output (main, a bus or a later lane) as parameters, and any number of inserts.
// Inserts are not host parameters (there can be any number): they live in a pool of kInsertsPerPath per
// path, kept by the processor and saved in the state; the host automates them through the automation
// slots (auto1 .. auto16), each assigned to one insert setting. Insert ids name a pool slot:
// voice_fx7_cutoff, voice_fx1_kind. Lane ids: voice_lane1_volume, voice_lane1_out.
inline constexpr int kNumPaths = 1;
inline constexpr int kVoicePath = 0;
inline constexpr int kNumLanes = 4;
inline constexpr int kInsertsPerPath = 32;
inline constexpr int kNumAutomationSlots = 16;
inline constexpr int kAllLanes = (1 << kNumLanes) - 1;

// moder::InsertKind order (append only)
inline const juce::StringArray insertKinds{"Off", "Filter", "Shaper", "Distortion", "Ring", "Resonator", "Flanger", "Formant"};
enum InsertKindChoice { KindOff = 0, KindFilter, KindShaper, KindDistortion, KindRing, KindResonator, KindFlanger, KindFormant };
// A lane's output: 0 = main, n = lane n (only a later lane counts; others mean main), kLaneOutBus1 + b = bus b + 1.
inline const juce::StringArray laneOutputs{"Main", "Lane 1", "Lane 2", "Lane 3", "Lane 4", "Bus 1", "Bus 2", "Bus 3"};
inline constexpr int kLaneOutBus1 = 5;
// The engine's LaneParameters::output for a choice index.
inline int laneOutputValue(int choice) { return choice >= kLaneOutBus1 ? -2 - (choice - kLaneOutBus1) : choice - 1; }

// ---------------------------------------------------------------------------------------------
// Buses: global, after all voices. Voice lanes go to main or bus 1..3; each bus runs its effects (aptum's
// FX, any number in series), then its volume and pan, and joins main; main runs its own effects (and then
// its volume and pan) last. Bus index 0..2 = bus 1..3, kMainBus = main. Ids: bus1_volume, main_pan.
// The effects are not host parameters: they sit in one pool of kBusFxPool slots shared by all buses (a slot
// keeps its identity, automation and tail while it moves). Their settings, in store order (append only):
inline constexpr int kNumBuses = 3;
inline constexpr int kMainBus = kNumBuses;
inline constexpr int kNumFxBuses = kNumBuses + 1;
inline constexpr int kBusFxPool = 64;
enum BusFxKey { BusFxType = 0, BusFxOn, BusFxMode, BusFxMix, BusFxP1, kNumBusFxKeys = BusFxP1 + 11 };
inline const juce::StringArray busFxKeys{"type", "on", "mode", "mix", "p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8", "p9", "p10", "p11"};
inline constexpr int kBusFxMaxMode = 4;
// A pool slot's setting as an automation destination: "busfx12_p3".
inline juce::String busFxDestId(int pool, int key) { return "busfx" + juce::String(pool + 1) + "_" + busFxKeys[key]; }
inline bool parseBusFxId(const juce::String& id, int& pool, int& key) {
    if (!id.startsWith("busfx"))
        return false;
    const auto rest = id.substring(5);
    const int us = rest.indexOfChar('_');
    if (us <= 0)
        return false;
    pool = rest.substring(0, us).getIntValue() - 1;
    key = busFxKeys.indexOf(rest.substring(us + 1));
    return pool >= 0 && pool < kBusFxPool && key > BusFxType;
}
// Host values (0..1) of a setting and back.
inline float busFxToNorm(int key, float v) { return key == BusFxMode ? v / static_cast<float>(kBusFxMaxMode) : v; }
inline float busFxFromNorm(int key, float n) {
    n = juce::jlimit(0.0f, 1.0f, n);
    if (key == BusFxMode) return static_cast<float>(juce::roundToInt(n * static_cast<float>(kBusFxMaxMode)));
    if (key == BusFxOn) return n > 0.5f ? 1.0f : 0.0f;
    return n;
}
inline juce::String busPrefix(int bus) { return bus == kMainBus ? juce::String("main_") : "bus" + juce::String(bus + 1) + "_"; }
inline juce::String busName(int bus) { return bus == kMainBus ? juce::String("Main") : "Bus " + juce::String(bus + 1); }
inline juce::String busId(int bus, const char* name) { return busPrefix(bus) + name; }
// Where bus 1..3 goes (bus1_out): into main (default), or straight to a plugin output pair, skipping main.
// Out 1/2 is the main output (added after main); 3/4..7/8 are the optional aux outputs (silent until enabled).
inline const juce::StringArray busOutputs{"Main", "Out 1/2", "Out 3/4", "Out 5/6", "Out 7/8"};
inline constexpr int kNumOutputPairs = 4;
// Bus effects were host parameters before (four per bus): their ids, read when loading an older state.
inline juce::String legacyBusFxId(int bus, int slot, const juce::String& key) { return busPrefix(bus) + "fx" + juce::String(slot + 1) + "_" + key; }
inline juce::String laneMaskText(int mask) {
    juce::StringArray on;
    for (int l = 0; l < kNumLanes; ++l)
        if ((mask >> l & 1) != 0)
            on.add(juce::String(l + 1));
    return on.isEmpty() ? juce::String("None") : on.joinIntoString(" + ");
}
inline const juce::StringArray shaperModes{"Raw", "DC Block"};
// moder::DistortionMode / RingMode order (append only)
inline const juce::StringArray distortionModes{"Soft", "Hard", "Fold", "Sine", "Rectify", "Asym", "Crush"};
inline const juce::StringArray ringModes{"Ring", "AM", "Shift Up", "Shift Down"};
inline const juce::StringArray ringTracks{"Key", "Fixed"};
// moder::ResonatorMode order (append only)
inline const juce::StringArray resonatorModes{"Harmonic", "Odd", "Bar", "Bell"};

// The formant's vowel (0..4 = A..U) as text: "A", or "A>E 40 %" between two.
inline juce::String vowelText(float v) {
    static const char* const letters[] = {"A", "E", "I", "O", "U"};
    v = juce::jlimit(0.0f, 4.0f, v);
    const int i = juce::jmin(3, static_cast<int>(v));
    const float t = v - static_cast<float>(i);
    if (t < 0.05f) return letters[i];
    if (t > 0.95f) return letters[i + 1];
    return juce::String(letters[i]) + ">" + letters[i + 1] + " " + juce::String(juce::roundToInt(t * 100.0f)) + " %";
}

// moder::FilterType order (append only). Grouped in the UI, see filterGroups().
inline const juce::StringArray filterTypes{
    "JN LP", "JN HP", "LP 12", "LP 18", "LP 24", "BP 12", "BP 18", "BP 24", "HP 12", "HP 18", "HP 24",
    "JP-4 LP", "JP-6 LP", "JP-6 BP", "JP-6 HP", "JP-8 LP 12", "JP-8 LP 24",
    "SM LP", "SM BP", "SM Notch", "SM HP", "MS LP", "MS HP",
    "MG LP 24", "MG LP 12", "MG BP", "MG HP",
    "SP LP", "SP BP", "SP HP",
    "Disperser", "Comb +", "Comb -", "Comb FF", "Dist Comb", "Notch", "Dual BP", "Dual Notch",
    "Formant A", "Formant I", "Formant U", "Samp Hold",
    "6581 LP", "6581 BP", "6581 HP", "8580 LP", "8580 BP", "8580 HP"};
// aptum's FilterCard grouping: plain LP/BP/HP slopes, the analog-modelled filters, everything from Disperser on.
inline std::vector<std::pair<juce::String, std::vector<int>>> filterGroups()
{
    std::vector<int> standard, vintage, misc;
    for (int t = 0; t < filterTypes.size(); ++t)
        (t >= 30 && t < 42 ? misc : t >= 2 && t <= 10 ? standard : vintage).push_back (t);   // (42..: the chip filters)
    return { { "Standard", standard }, { "Vintage", vintage }, { "Misc", misc } };
}
inline constexpr int kDefaultFilterType = 4; // LP 24

inline juce::String pathPrefix(int) { return "voice_"; } // (the voice path is the only one)
inline juce::String pathName(int) { return "Voice"; }
inline juce::String laneId(int path, int lane, const char* name) { return pathPrefix(path) + "lane" + juce::String(lane + 1) + "_" + name; }
inline juce::String fxPrefix(int path, int slot) { return pathPrefix(path) + "fx" + juce::String(slot + 1) + "_"; }
inline juce::String fxId(int path, int slot, const char* name) { return fxPrefix(path, slot) + name; }
// An insert's settings, in store order (append only).
enum InsertField {
    FieldKind = 0, FieldMix, FieldFilter, FieldCutoff, FieldRes, FieldDrive, FieldKeyTrack,
    FieldShaperMode, FieldSmooth, FieldFloor, FieldPre, FieldPost,
    FieldDistMode, FieldDistDrive, FieldDistShape, FieldDistOut,
    FieldRingMode, FieldRingTrack, FieldRingRatio, FieldRingHz,
    FieldResMode, FieldResTune, FieldResDecay, FieldResBright,
    FieldFlRate, FieldFlDepth, FieldFlDelay, FieldFlFeedback,
    FieldFmVowel, FieldFmShift, FieldFmSharp, kNumInsertFields
};
inline const char* const insertFieldNames[kNumInsertFields] = {
    "kind", "mix", "filter", "cutoff", "res", "drive", "keytrack",
    "shaper_mode", "smooth", "floor", "pre", "post",
    "dist_mode", "dist_drive", "dist_shape", "dist_out",
    "ring_mode", "ring_track", "ring_ratio", "ring_hz",
    "rs_mode", "rs_tune", "rs_decay", "rs_bright",
    "fl_rate", "fl_depth", "fl_delay", "fl_feedback",
    "fm_vowel", "fm_shift", "fm_sharp"};
inline int insertFieldIndex(const juce::String& name) {
    for (int f = 0; f < kNumInsertFields; ++f)
        if (name == insertFieldNames[f])
            return f;
    return -1;
}
// Whether a setting belongs to an insert kind (Mix belongs to all).
inline bool fieldBelongsTo(int field, int kind) {
    if (field == FieldKind || field == FieldMix)
        return true;
    if (kind == KindFilter) return field >= FieldFilter && field <= FieldKeyTrack;
    if (kind == KindShaper) return field >= FieldShaperMode && field <= FieldPost;
    if (kind == KindDistortion) return field >= FieldDistMode && field <= FieldDistOut;
    if (kind == KindRing) return field >= FieldRingMode && field <= FieldRingHz;
    if (kind == KindResonator) return field >= FieldResMode && field <= FieldResBright;
    if (kind == KindFlanger) return field >= FieldFlRate && field <= FieldFlFeedback;
    if (kind == KindFormant) return field >= FieldFmVowel && field <= FieldFmSharp;
    return false;
}
// Parses an insert id ("osc1_fx7_cutoff") into path, pool slot and field; false if it is not one.
inline bool parseFxId(const juce::String& id, int& path, int& slot, int& field) {
    const int fx = id.indexOf("fx");
    if (fx < 0)
        return false;
    const auto prefix = id.substring(0, fx);
    path = prefix == "voice_" ? kVoicePath : prefix.startsWith("osc") ? prefix.substring(3).getIntValue() - 1 : -1;
    const auto rest = id.substring(fx + 2);
    const int us = rest.indexOfChar('_');
    if (path < 0 || path >= kNumPaths || us <= 0 || pathPrefix(path) != prefix)
        return false;
    slot = rest.substring(0, us).getIntValue() - 1;
    field = insertFieldIndex(rest.substring(us + 1));
    return slot >= 0 && slot < kInsertsPerPath && field >= 0;
}
inline juce::String autoId(int slot) { return "auto" + juce::String(slot + 1); }
inline juce::Identifier autoDestProperty(int slot) { return autoId(slot) + "_dst"; }
// The voice lanes a slot feeds (a bit mask).
inline juce::String slotLanesId(int osc, int slot) { return slotId(osc, slot, "lanes"); }
// The envelope shaping an oscillator's volume (osc1_amp_env): Env 1..8 (always one; no "None").
inline juce::String oscAmpEnvId(int osc) { return oscId(osc, "amp_env"); }
inline const juce::StringArray ampEnvChoices{"Env 1", "Env 2", "Env 3", "Env 4", "Env 5", "Env 6", "Env 7", "Env 8"};
inline constexpr int kAmpEnvNone = 8; // = choice count; never a valid choice (old presets saved 8 → clamped to Env 8)
// A slot's send level into one voice lane (lane 0-based): osc1_s1_send1.
inline juce::String slotSendId(int osc, int slot, int lane) { return slotId(osc, slot, ("send" + juce::String(lane + 1)).toRawUTF8()); }
// The shaper's drawn curve (ValueTree property): "x,y;x,y;..." in normalised level space.
inline juce::Identifier insertCurveProperty(int path, int slot) { return fxId(path, slot, "curve"); }

// ---------------------------------------------------------------------------------------------
// Modulation: envelopes 2..8 (env2_* .. env8_*, as env1_*; each has an _amount), LFOs lfo1_* .. lfo8_* (plus a lfoN_pull state property), and the matrix.
// A matrix slot is mod1_src / mod1_amt / mod1_bipolar / mod1_on; its destination is the parameter id of
// the knob it moves (or a virtual id such as osc1_pitch), kept as a ValueTree property (mod1_dst).
inline constexpr int kNumEnvs = 8;
inline constexpr int kNumLfos = 8;
inline constexpr int kNumModSlots = 32;
inline juce::String lfoId(int lfo, const char* name) { return "lfo" + juce::String(lfo) + "_" + name; }
inline const juce::StringArray lfoShapes{"Sine", "Triangle", "Saw Up", "Saw Down", "Square", "S&H", "Smooth Random"};
inline const juce::StringArray lfoTriggers{"Free", "Retrigger", "One Shot"};
inline juce::String modId(int slot, const char* name) { return "mod" + juce::String(slot + 1) + "_" + name; } // slot 0..
inline juce::Identifier modDestProperty(int slot) { return modId(slot, "dst"); }
// moder::ModSource order (append only)
inline const juce::StringArray modSources{"None", "Env 1", "Env 2", "Env 3", "LFO 1", "LFO 2", "LFO 3",
                                           "Velocity", "Note", "Mod Wheel", "Aftertouch", "Random",
                                           "Env 4", "Env 5", "Env 6", "Env 7", "Env 8",
                                           "LFO 4", "LFO 5", "LFO 6", "LFO 7", "LFO 8",
                                           "Mod Seq 1", "Mod Seq 2", "Mod Seq 3",
                                           "Arp Seq 1", "Arp Seq 2", "Arp Seq 3",
                                           "MS Env 1", "MS Env 2", "MS Env 3",
                                           "Mod Seq 4", "Arp Seq 4", "MS Env 4",
                                           "Macro 1", "Macro 2", "Macro 3", "Macro 4",
                                           "Macro 5", "Macro 6", "Macro 7", "Macro 8"};
// Mod sequencers seq1_* .. seq4_*: pattern (1..16), cc (0 = off, else the MIDI CC that picks the pattern),
// length, rate, sync, division, trigger, swing, glide, amount. The step values of the 16 patterns are not
// host parameters: they are state properties seq1_pat1 .. seq4_pat16 (32 values each; absent = default).
// The "seq" prefix of these ids predates the mod sequencer name; kept so saved presets still load.
inline constexpr int kNumModSeqs = 4;
inline constexpr int kModSeqMaxSteps = 32;
inline constexpr int kModSeqPatterns = 16;
inline constexpr int kModSeqMaxCc = 119; // 120..127 are channel mode messages
inline juce::String modSeqId(int modSeq, const char* name) { return "seq" + juce::String(modSeq) + "_" + name; } // modSeq 1..
inline juce::Identifier modSeqPatternProperty(int modSeq, int pattern) { // modSeq 1.., pattern 0..
    return "seq" + juce::String(modSeq) + "_pat" + juce::String(pattern + 1);
}
inline const juce::StringArray modSeqTriggers{"Free", "Retrigger"};
// A CC value 0..127 -> pattern 0..15 (8 values each).
inline int modSeqPatternFromCc(int value) { return juce::jlimit(0, kModSeqPatterns - 1, value * kModSeqPatterns / 128); }
// Arp sequencers arpseq1_* .. arpseq4_* (they play through the envelopes they gate, see moder/ArpSeq.h): arp
// (arpModes), octaves (1..4), repeats (1..4), chance (0..1 a step plays), pattern (1..16), cc (as the mod sequencers'), length, rate, sync, division,
// trigger, swing, gate, notes (show the steps as note names instead of semitones).
// The steps of the 16 patterns are state properties arpseq1_pat1 .. arpseq4_pat16 (32 tokens each: semitones
// from the key, "x" = rest; absent = the default).
// moder::ArpMode order
inline const juce::StringArray arpModes{"Off", "Up", "Down", "Up/Down", "Down/Up", "Up & Down",
                                         "Converge", "Diverge", "As Played", "Random"};
inline constexpr int kNumArpSeqs = 4;
inline constexpr int kArpSeqPatterns = 16;
inline juce::String arpSeqId(int arpSeq, const char* name) { return "arpseq" + juce::String(arpSeq) + "_" + name; } // arpSeq 1..
inline juce::Identifier arpSeqPatternProperty(int arpSeq, int pattern) { // arpSeq 1.., pattern 0..
    return "arpseq" + juce::String(arpSeq) + "_pat" + juce::String(pattern + 1);
}
// Envelope sequencers envseq1_* .. envseq4_* (see moder/EnvSeq.h): pattern (1..16), cc (as the mod
// sequencers'), mode (One Shot / Loop), rate (units per second), sync, division (one unit), trigger, amount,
// bipolar, grid (the editor's snap, not automatable). The drawings of the 16 patterns are state properties
// envseq1_pat1 .. envseq4_pat16 ("x,y,curve" per point, space separated; absent = the default).
inline constexpr int kNumEnvSeqs = 4;
inline constexpr int kEnvSeqPatterns = 16;
inline juce::String envSeqId(int envSeq, const char* name) { return "envseq" + juce::String(envSeq) + "_" + name; } // envSeq 1..
inline juce::Identifier envSeqPatternProperty(int envSeq, int pattern) { // envSeq 1.., pattern 0..
    return "envseq" + juce::String(envSeq) + "_pat" + juce::String(pattern + 1);
}
inline const juce::StringArray envSeqModes{"One Shot", "Loop"};
// Snap grid: subdivisions of a unit (0 = off)
inline const juce::StringArray envSeqGrids{"Off", "1/2", "1/3", "1/4", "1/6", "1/8", "1/12", "1/16", "1/32"};
inline constexpr std::array<int, 9> kEnvSeqGridSteps{0, 2, 3, 4, 6, 8, 12, 16, 32};

inline juce::String oscPitchId(int osc) { return oscId(osc, "pitch"); } // virtual destination: no parameter

// ---------------------------------------------------------------------------------------------
// Spectral slots (type Spectral): the scan and lens settings live in the processor's spectral store (saved in the
// state, a SPECTRAL child), not in host parameters. Position is the slot's Index parameter; the four warp amounts are
// the slot's spectral macros M1..M4. Field orders are saved by name: append only.
// SpPaintParam + t: the Param of painted type t (moder::LensType, 1..9; + 0 is unused).
enum SpectralField { SpPlay = 0, SpSpeed, SpLoop, SpJitter, SpDiffuse, SpContrast, SpTilt, SpKeyTrack, SpRoot, SpStereo,
                     SpPaintParam, SpLoopFade = SpPaintParam + 10, kNumSpectralFields };
enum LensField { LnType = 0, LnT0, LnT1, LnF0, LnF1, LnAmount, LnParam, LnFeather, LnDrift, LnRate, LnMacro, kNumLensFields };
struct StoreField {
    const char* name;
    float min, max, def;
};
inline constexpr StoreField spectralFields[kNumSpectralFields] = {
    {"play", 0, 3, 0},       {"speed", -4, 4, 1},      {"loop", 0.01f, 1, 1}, {"jitter", 0, 1, 0},  {"diffuse", 0, 1, 0.15f},
    {"contrast", -1, 1, 0},  {"tilt", -1, 1, 0},       {"keytrack", 0, 1, 1}, {"root", 0, 127, 60}, {"stereo", 0, 1, 0.5f},
    {"paint_off", -1, 1, 0}, {"paint_keep", -1, 1, 0}, {"paint_cut", -1, 1, 0}, {"paint_boost", -1, 1, 0}, {"paint_freeze", -1, 1, 0},
    {"paint_smear", -1, 1, 0.2f}, {"paint_shift", -1, 1, 0.5f}, {"paint_harmonize", -1, 1, 0}, {"paint_comb", -1, 1, 0},
    {"paint_scatter", -1, 1, 0.2f}, {"loopfade", 0, 1, 0.1f}};
inline constexpr StoreField lensFields[kNumLensFields] = {
    {"type", 0, 9, 0},     {"t0", 0, 1, 0.25f},     {"t1", 0, 1, 0.75f},    {"f0", 0, 1, 0.3f},
    {"f1", 0, 1, 0.7f},    {"amount", 0, 1, 1},     {"param", -1, 1, 0},    {"feather", 0, 1, 0.3f},
    {"drift", 0, 1, 0},    {"rate", 0.01f, 4, 0.15f}, {"macro", 0, 4, 0}};
inline const juce::StringArray spectralPlayModes{"Loop", "Once", "Ping-Pong", "Freeze"};
// moder::LensType order
inline const juce::StringArray lensTypes{"Off", "Keep", "Cut", "Boost", "Freeze", "Smear", "Shift", "Harmonize", "Comb", "Scatter"};
// What Param means per lens type (empty: unused)
inline const juce::StringArray lensParamNames{"", "", "", "", "", "Tail", "Octaves", "Mode", "Spacing", "Sparse"};

// ---------------------------------------------------------------------------------------------
// WaveChain slots (type WaveChain): the chain (its sources, steps and play settings) lives in the processor's chain
// store (saved in the state, a WAVECHAIN child), not in host parameters. The slot's Index parameter is the start step.
// Field orders are saved by name: append only.
enum ChainField { ChSteps = 0, ChPlay, ChLoopStart, ChLoopEnd, ChSync, ChRate, kNumChainFields };
enum StepField { StSource = 0, StSeconds, StSixteenths, StFade, StLevel, StPan, StSemis, StCents, StKeyTrack, StKey, StStart,
                 kNumStepFields };
inline constexpr StoreField chainFields[kNumChainFields] = {
    {"steps", 1, 32, 1}, {"play", 0, 2, 1}, {"loop_start", 0, 31, 0}, {"loop_end", 0, 31, 31}, {"sync", 0, 1, 0}, {"rate", 0.25f, 4, 1}};
inline constexpr StoreField stepFields[kNumStepFields] = {
    {"source", -1, 15, 0}, {"seconds", 0.005f, 4, 0.25f}, {"sixteenths", 0.5f, 64, 4}, {"fade", 0, 1, 0},
    {"level", 0, 1, 1},     {"pan", -1, 1, 0},            {"semis", -48, 48, 0},  {"cents", -100, 100, 0},
    {"keytrack", 0, 1, 1},  {"key", 0, 127, 60},          {"start", 0, 1, 0}};
inline const juce::StringArray chainPlayModes{"Once", "Loop", "Ping-Pong"}; // moder::WaveChainPlay order
// The note values a synced step can last, shortest first (in sixteenths: dotted x1.5, triplet x2/3). The step stores
// the sixteenths, so a value outside the list (an older state) still plays as stored.
struct ChainDivision {
    const char* name;
    float sixteenths;
};
inline constexpr ChainDivision chainDivisions[] = {
    {"1/32", 0.5f},     {"1/16t", 2.0f / 3.0f}, {"1/16", 1.0f}, {"1/8t", 4.0f / 3.0f}, {"1/16d", 1.5f}, {"1/8", 2.0f},
    {"1/4t", 8.0f / 3.0f}, {"1/8d", 3.0f},  {"1/4", 4.0f},  {"1/2t", 16.0f / 3.0f}, {"1/4d", 6.0f}, {"1/2", 8.0f},
    {"1/2d", 12.0f},    {"1 bar", 16.0f},       {"2 bars", 32.0f}, {"4 bars", 64.0f}};
inline constexpr int kNumChainDivisions = static_cast<int>(std::size(chainDivisions));
inline int nearestChainDivision(float sixteenths) {
    int best = 0;
    for (int d = 1; d < kNumChainDivisions; ++d)
        if (std::abs(chainDivisions[d].sixteenths - sixteenths) < std::abs(chainDivisions[best].sixteenths - sixteenths))
            best = d;
    return best;
}

// ---------------------------------------------------------------------------------------------
// Granular slots (type Granular): the cloud settings live in the processor's granular store (saved in the state, a
// GRANULAR child), not in host parameters. Position is the slot's Index parameter; the four warp amounts are the
// macros Size, Density, Spray and Chaos (50 % = as set). Field orders are saved by name: append only.
enum GranularField { GrScan = 0, GrSpeed, GrLoop, GrStartRand, GrSize, GrSizeSync, GrSizeDiv, GrEmit, GrDensity, GrRateDiv,
                     GrJitter, GrMaxGrains, GrSpray, GrPitchRand, GrQuant, GrPanRand, GrLevelRand, GrSizeRand, GrReverse,
                     GrWindow, GrSkew, GrGlide, GrPitch, GrKeyTrack, GrRoot, GrXFade, kNumGranularFields };
inline constexpr StoreField granularFields[kNumGranularFields] = {
    {"scan", 0, 3, 0},        {"speed", -4, 4, 1},       {"loop", 0.01f, 1, 1},     {"start_rand", 0, 1, 0},
    {"size", 2, 2000, 80},    {"size_sync", 0, 1, 0},    {"size_div", 0.5f, 16, 1}, {"emit", 0, 2, 0},
    {"density", 0.25f, 32, 4}, {"rate_div", 0.5f, 16, 1}, {"jitter", 0, 1, 0.1f},  {"max_grains", 1, 64, 32},
    {"spray", 0, 1, 0.02f},   {"pitch_rand", 0, 24, 0},  {"quant", 0, 5, 0},        {"pan_rand", 0, 1, 0.5f},
    {"level_rand", 0, 1, 0},  {"size_rand", 0, 1, 0},    {"reverse", 0, 1, 0},      {"window", 0, 6, 0},
    {"skew", -1, 1, 0},       {"glide", -24, 24, 0},     {"pitch", -24, 24, 0},     {"keytrack", 0, 1, 1},
    {"root", 0, 127, 60},     {"xfade", 0, 0.5f, 0.05f}};
// VCO64 table (VCO64Arp's): lives in the processor's VCO64 table store (a VCO64TABLE child in the state), not in host
// parameters. Row r's cells are VtRows + 3 * r + column. Saved by name: append only.
enum Vco64TableField { VtOn = 0, VtMode, VtSpeed, VtLength, VtRows, kNumVco64TableFields = VtRows + 3 * 12 };
enum Vco64TableColumn { VtSemis = 0, VtWave, VtPw };
#define MODER_VT_ROW(n) {"r" #n "_semis", -24, 24, 0}, {"r" #n "_wave", 0, 7, 0}, {"r" #n "_pw", -7, 7, 0}
inline constexpr StoreField vco64TableFields[kNumVco64TableFields] = {
    {"on", 0, 1, 0}, {"mode", 0, 2, 1}, {"speed", 0, 1, 0.5f}, {"length", 2, 12, 12},
    MODER_VT_ROW(0), MODER_VT_ROW(1), MODER_VT_ROW(2), MODER_VT_ROW(3), MODER_VT_ROW(4),  MODER_VT_ROW(5),
    MODER_VT_ROW(6), MODER_VT_ROW(7), MODER_VT_ROW(8), MODER_VT_ROW(9), MODER_VT_ROW(10), MODER_VT_ROW(11)};
#undef MODER_VT_ROW
inline const juce::StringArray vco64TableModes{"One-Shot", "Loop", "Ping-Pong"}; // moder::kVco64Table* order
// The wave column (VCO64Arp's order): 0 = the slot's wave; labels and the chip's waveform bits (NO: its noise).
inline constexpr const char* vco64TableWaveLabels[8] = {"--", "SA", "PL", "TR", "SP", "ST", "PT", "NO"};
inline constexpr int vco64TableWaveBits[8] = {0, 0x02, 0x04, 0x01, 0x06, 0x03, 0x05, 0x08};

// Phase distortion slots: the voice lives in the processor's PD store (a PHASEDIST child in the state), not in host
// parameters (only Warp is). Values in the voice's own units (see moder::PdSettings). Saved by name: append only.
//   global fields, then per line (PdLineBase + line * kNumPdLineFields): wave1, wave2 (-1 = off), DCW / DCA key follow,
//   then the DCO, DCW and DCA envelopes (PdEnvelopes + env * kNumPdEnvFields): sustain (-1 = none), end, 8 rates, 8 levels.
enum PdField { PdLine = 0, PdRing, PdNoise, PdOctave, PdDetDown, PdDetOct, PdDetNote, PdDetFine, PdVibWave, PdVibDelay, PdVibRate,
               PdVibDepth, PdLineBase };
enum PdLineField { PdWave1 = 0, PdWave2, PdDcwKf, PdDcaKf, PdEnvelopes };
enum PdEnvKind { PdDco = 0, PdDcw, PdDca };
enum PdEnvField { PdSus = 0, PdEnd, PdRate, PdLevel = PdRate + 8, kNumPdEnvFields = PdLevel + 8 };
inline constexpr int kNumPdLineFields = PdEnvelopes + 3 * kNumPdEnvFields;
inline constexpr int kNumPdFields = PdLineBase + 2 * kNumPdLineFields;
inline constexpr int pdLineField(int line, int field) { return PdLineBase + line * kNumPdLineFields + field; }
inline constexpr int pdEnvField(int line, int env, int field) { return pdLineField(line, PdEnvelopes + env * kNumPdEnvFields + field); }
inline constexpr StoreField pdFields[kNumPdFields] = {
    {"line", 0, 3, 0}, {"ring", 0, 1, 0}, {"noise", 0, 1, 0}, {"octave", -1, 1, 0}, {"det_down", 0, 1, 0}, {"det_oct", 0,
    3, 0}, {"det_note", 0, 11, 0}, {"det_fine", 0, 60, 0}, {"vib_wave", 0, 3, 0}, {"vib_delay", 0, 99, 0}, {"vib_rate", 0,
    99, 0}, {"vib_depth", 0, 99, 0}, {"l1_wave1", 0, 7, 0}, {"l1_wave2", -1, 7, -1}, {"l1_dcw_kf", 0, 9, 0}, {"l1_dca_kf",
    0, 9, 0}, {"l1_dco_sus", -1, 7, -1}, {"l1_dco_end", 0, 7, 0}, {"l1_dco_r0", 0, 99, 99}, {"l1_dco_r1", 0, 99, 0},
    {"l1_dco_r2", 0, 99, 0}, {"l1_dco_r3", 0, 99, 0}, {"l1_dco_r4", 0, 99, 0}, {"l1_dco_r5", 0, 99, 0}, {"l1_dco_r6", 0,
    99, 0}, {"l1_dco_r7", 0, 99, 0}, {"l1_dco_v0", 0, 63, 0}, {"l1_dco_v1", 0, 63, 0}, {"l1_dco_v2", 0, 63, 0},
    {"l1_dco_v3", 0, 63, 0}, {"l1_dco_v4", 0, 63, 0}, {"l1_dco_v5", 0, 63, 0}, {"l1_dco_v6", 0, 63, 0}, {"l1_dco_v7", 0,
    63, 0}, {"l1_dcw_sus", -1, 7, 1}, {"l1_dcw_end", 0, 7, 2}, {"l1_dcw_r0", 0, 99, 99}, {"l1_dcw_r1", 0, 99, 40},
    {"l1_dcw_r2", 0, 99, 50}, {"l1_dcw_r3", 0, 99, 0}, {"l1_dcw_r4", 0, 99, 0}, {"l1_dcw_r5", 0, 99, 0}, {"l1_dcw_r6", 0,
    99, 0}, {"l1_dcw_r7", 0, 99, 0}, {"l1_dcw_v0", 0, 99, 70}, {"l1_dcw_v1", 0, 99, 20}, {"l1_dcw_v2", 0, 99, 0},
    {"l1_dcw_v3", 0, 99, 0}, {"l1_dcw_v4", 0, 99, 0}, {"l1_dcw_v5", 0, 99, 0}, {"l1_dcw_v6", 0, 99, 0}, {"l1_dcw_v7", 0,
    99, 0}, {"l1_dca_sus", -1, 7, 0}, {"l1_dca_end", 0, 7, 1}, {"l1_dca_r0", 0, 99, 99}, {"l1_dca_r1", 0, 99, 50},
    {"l1_dca_r2", 0, 99, 0}, {"l1_dca_r3", 0, 99, 0}, {"l1_dca_r4", 0, 99, 0}, {"l1_dca_r5", 0, 99, 0}, {"l1_dca_r6", 0,
    99, 0}, {"l1_dca_r7", 0, 99, 0}, {"l1_dca_v0", 0, 99, 99}, {"l1_dca_v1", 0, 99, 0}, {"l1_dca_v2", 0, 99, 0},
    {"l1_dca_v3", 0, 99, 0}, {"l1_dca_v4", 0, 99, 0}, {"l1_dca_v5", 0, 99, 0}, {"l1_dca_v6", 0, 99, 0}, {"l1_dca_v7", 0,
    99, 0}, {"l2_wave1", 0, 7, 0}, {"l2_wave2", -1, 7, -1}, {"l2_dcw_kf", 0, 9, 0}, {"l2_dca_kf", 0, 9, 0}, {"l2_dco_sus",
    -1, 7, -1}, {"l2_dco_end", 0, 7, 0}, {"l2_dco_r0", 0, 99, 99}, {"l2_dco_r1", 0, 99, 0}, {"l2_dco_r2", 0, 99, 0},
    {"l2_dco_r3", 0, 99, 0}, {"l2_dco_r4", 0, 99, 0}, {"l2_dco_r5", 0, 99, 0}, {"l2_dco_r6", 0, 99, 0}, {"l2_dco_r7", 0,
    99, 0}, {"l2_dco_v0", 0, 63, 0}, {"l2_dco_v1", 0, 63, 0}, {"l2_dco_v2", 0, 63, 0}, {"l2_dco_v3", 0, 63, 0},
    {"l2_dco_v4", 0, 63, 0}, {"l2_dco_v5", 0, 63, 0}, {"l2_dco_v6", 0, 63, 0}, {"l2_dco_v7", 0, 63, 0}, {"l2_dcw_sus", -1,
    7, 1}, {"l2_dcw_end", 0, 7, 2}, {"l2_dcw_r0", 0, 99, 99}, {"l2_dcw_r1", 0, 99, 40}, {"l2_dcw_r2", 0, 99, 50},
    {"l2_dcw_r3", 0, 99, 0}, {"l2_dcw_r4", 0, 99, 0}, {"l2_dcw_r5", 0, 99, 0}, {"l2_dcw_r6", 0, 99, 0}, {"l2_dcw_r7", 0,
    99, 0}, {"l2_dcw_v0", 0, 99, 70}, {"l2_dcw_v1", 0, 99, 20}, {"l2_dcw_v2", 0, 99, 0}, {"l2_dcw_v3", 0, 99, 0},
    {"l2_dcw_v4", 0, 99, 0}, {"l2_dcw_v5", 0, 99, 0}, {"l2_dcw_v6", 0, 99, 0}, {"l2_dcw_v7", 0, 99, 0}, {"l2_dca_sus", -1,
    7, 0}, {"l2_dca_end", 0, 7, 1}, {"l2_dca_r0", 0, 99, 99}, {"l2_dca_r1", 0, 99, 50}, {"l2_dca_r2", 0, 99, 0},
    {"l2_dca_r3", 0, 99, 0}, {"l2_dca_r4", 0, 99, 0}, {"l2_dca_r5", 0, 99, 0}, {"l2_dca_r6", 0, 99, 0}, {"l2_dca_r7", 0,
    99, 0}, {"l2_dca_v0", 0, 99, 99}, {"l2_dca_v1", 0, 99, 0}, {"l2_dca_v2", 0, 99, 0}, {"l2_dca_v3", 0, 99, 0},
    {"l2_dca_v4", 0, 99, 0}, {"l2_dca_v5", 0, 99, 0}, {"l2_dca_v6", 0, 99, 0}, {"l2_dca_v7", 0, 99, 0}};
static_assert(kNumPdFields == 128);
inline const juce::StringArray pdWaves{"Saw", "Square", "Pulse", "Double Sine", "Saw-Pulse", "Reso Saw", "Reso Tri", "Reso Trap"}; // moder order
inline const juce::StringArray pdLineModes{"1", "2", "1+1'", "1+2'"};
inline const juce::StringArray pdVibWaves{"Triangle", "Saw Up", "Saw Down", "Square"};
inline const juce::StringArray pdEnvNames{"DCO", "DCW", "DCA"};

inline const juce::StringArray granularScanModes{"Loop", "Once", "Ping-Pong", "Freeze"};   // moder::GrainScan order
inline const juce::StringArray granularEmitModes{"Density", "Sync", "Pitch"};              // moder::GrainEmit order
inline const juce::StringArray granularWindows{"Hann", "Gauss", "Triangle", "Tukey", "Perc", "Swell", "Rect"}; // moder::GrainWindow
inline const juce::StringArray granularQuants{"Off", "Semis", "Octaves", "Fifths", "Major", "Minor"};          // moder::GrainQuant
inline const juce::StringArray granularMacroNames{"Size", "Density", "Spray", "Chaos"};
// WaveChain slots: the four Warp amounts are the chain's macros (moder::WaveChainMacro order; 50 % = as the steps set)
inline const juce::StringArray chainMacroNames{"Rate Mod", "Wave", "Start", "X-Fade"};

} // namespace params

