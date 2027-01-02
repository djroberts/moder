#include "ModDestinations.h"

#include <map>

namespace params {

namespace {

struct Registry {
    std::vector<ModDest> list;
    std::map<juce::String, int> byId, byKnob;
};

Registry build() {
    using P = moder::ModParam;
    Registry r;
    auto add = [&r](const juce::String& id, const juce::String& menu, const juce::String& group, const juce::String& name, P param,
                    int a, int b = 0, bool isVirtual = false) {
        ModDest d;
        d.id = id;
        d.menu = menu;
        d.group = group;
        d.name = name;
        d.target = {param, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b)};
        d.isVirtual = isVirtual;
        r.byId[id] = static_cast<int>(r.list.size());
        r.byKnob[id] = static_cast<int>(r.list.size());
        r.list.push_back(std::move(d));
    };

    for (int o = 1; o <= kNumOscs; ++o) {
        const juce::String osc = "Osc " + juce::String(o);
        add(oscPitchId(o), osc, osc, "Pitch", P::OscPitch, o - 1, 0, true);
        r.byKnob[oscId(o, "octave")] = r.byId[oscPitchId(o)]; // the coarse knobs drop onto Pitch
        r.byKnob[oscId(o, "semi")] = r.byId[oscPitchId(o)];
        add(oscId(o, "fine"), osc, osc, "Fine", P::OscFine, o - 1);
        for (int s = 0; s < kSlotsPerOsc; ++s) {
            const juce::String slot = "Slot " + juce::String(s + 1);
            const juce::String menu = osc + "/" + slot, group = osc + " " + slot;
            const int a = o - 1;
            add(slotId(o, s, "level"), menu, group, "Level", P::SlotLevel, a, s);
            add(slotId(o, s, "pan"), menu, group, "Pan", P::SlotPan, a, s);
            add(slotId(o, s, "index"), menu, group, "Index", P::SlotIndex, a, s);
            add(slotId(o, s, "phase"), menu, group, "Phase", P::SlotPhase, a, s);
            add(slotId(o, s, "width"), menu, group, "Pulse Width", P::SlotWidth, a, s);
            add(slotId(o, s, "detune"), menu, group, "Detune", P::SlotDetune, a, s);
            add(slotId(o, s, "blend"), menu, group, "Blend", P::SlotBlend, a, s);
            add(slotId(o, s, "spread"), menu, group, "Spread", P::SlotSpread, a, s);
            for (int w = 0; w < moder::kNumWarpStages; ++w)
                add(warpAmountId(o, s, w), menu, group, "Warp " + juce::String(w + 1),
                    static_cast<P>(static_cast<int>(P::SlotWarp1) + w), a, s);
            add(slotId(o, s, "noise_tone"), menu, group, "Noise Tone", P::SlotNoiseTone, a, s);
            add(slotId(o, s, "fm_amount"), menu, group, "FM Amount", P::SlotFmAmount, a, s);
            add(slotId(o, s, "fm_feedback"), menu, group, "FM Feedback", P::SlotFmFeedback, a, s);
            add(slotId(o, s, "vco64_ring_semis"), menu, group, "SID Ring Pitch", P::SlotVcoRing, a, s);
            add(slotId(o, s, "vco64_ring_hz"), menu, group, "SID Ring Freq", P::SlotVcoRingHz, a, s);
            add(slotId(o, s, "phys_decay"), menu, group, "Phys Decay", P::SlotPhysDecay, a, s);
            add(slotId(o, s, "phys_tone"), menu, group, "Phys Tone", P::SlotPhysTone, a, s);
            add(slotId(o, s, "phys_position"), menu, group, "Phys Position", P::SlotPhysPosition, a, s);
            add(slotId(o, s, "phys_material"), menu, group, "Phys Material", P::SlotPhysMaterial, a, s);
            add(slotId(o, s, "phys_force"), menu, group, "Phys Force", P::SlotPhysForce, a, s);
            add(slotId(o, s, "phys_body"), menu, group, "Phys Body", P::SlotPhysBody, a, s);
            add(slotId(o, s, "phys_tension"), menu, group, "Phys Tension", P::SlotPhysTension, a, s);
            add(slotId(o, s, "phys_spread"), menu, group, "Phys Spread", P::SlotPhysSpread, a, s);
            add(slotId(o, s, "pd_warp"), menu, group, "PD Warp", P::SlotPdWarp, a, s);
            for (int k = 0; k < kNumFmOps; ++k)
                add(fmOpId(slotKey(o, s), k, "level"), menu, group, "FM Op " + juce::String(k + 1) + " Level",
                    static_cast<P>(static_cast<int>(P::SlotFmLevel1) + k), a, s);
        }
    }

    for (int path = 0; path < kNumPaths; ++path) {
        const juce::String owner = "Voice Lanes";
        const juce::String groupBase = "Voice";
        for (int lane = 0; lane < kNumLanes; ++lane) {
            const juce::String laneMenu = owner + "/Lane " + juce::String(lane + 1);
            const juce::String laneGroup = groupBase + " Lane " + juce::String(lane + 1);
            add(laneId(path, lane, "volume"), laneMenu, laneGroup, "Volume", P::LaneVolume, path, lane);
            add(laneId(path, lane, "pan"), laneMenu, laneGroup, "Pan", P::LanePan, path, lane);
        }
        // Inserts, by pool slot (the editor's menus list only the ones that exist, by their current name)
        {
            for (int k = 0; k < kInsertsPerPath; ++k) {
                const juce::String menu = owner + "/Inserts", group = groupBase + " Insert " + juce::String(k + 1);
                const int b = k;
                auto id = [&](const char* n) { return fxId(path, k, n); };
                add(id("cutoff"), menu, group, "Cutoff", P::InsCutoff, path, b);
                add(id("res"), menu, group, "Resonance", P::InsRes, path, b);
                add(id("drive"), menu, group, "Filter Drive", P::InsDrive, path, b);
                add(id("keytrack"), menu, group, "Key Track", P::InsKeyTrack, path, b);
                add(id("pre"), menu, group, "Shaper Pre", P::InsPre, path, b);
                add(id("post"), menu, group, "Shaper Post", P::InsPost, path, b);
                add(id("floor"), menu, group, "Shaper Floor", P::InsFloor, path, b);
                add(id("dist_drive"), menu, group, "Dist Drive", P::DistDrive, path, b);
                add(id("dist_shape"), menu, group, "Dist Shape", P::DistShape, path, b);
                add(id("dist_out"), menu, group, "Dist Output", P::DistOut, path, b);
                add(id("ring_ratio"), menu, group, "Ring Ratio", P::RingRatio, path, b);
                add(id("ring_hz"), menu, group, "Ring Freq", P::RingHz, path, b);
                add(id("rs_tune"), menu, group, "Reso Tune", P::ResTune, path, b);
                add(id("rs_decay"), menu, group, "Reso Decay", P::ResDecay, path, b);
                add(id("rs_bright"), menu, group, "Reso Bright", P::ResBright, path, b);
                add(id("fl_rate"), menu, group, "Flanger Rate", P::FlRate, path, b);
                add(id("fl_depth"), menu, group, "Flanger Depth", P::FlDepth, path, b);
                add(id("fl_delay"), menu, group, "Flanger Delay", P::FlDelay, path, b);
                add(id("fl_feedback"), menu, group, "Flanger Feedback", P::FlFeedback, path, b);
                add(id("fm_vowel"), menu, group, "Vowel", P::FmVowel, path, b);
                add(id("fm_shift"), menu, group, "Formant Shift", P::FmShift, path, b);
                add(id("fm_sharp"), menu, group, "Formant Sharpness", P::FmSharp, path, b);
                add(id("mix"), menu, group, "Mix", P::InsMix, path, b);
            }
        }
    }

    for (int e = 1; e <= kNumEnvs; ++e) {
        const juce::String env = "Env " + juce::String(e);
        add(envId(e, "attack"), env, env, "Attack", P::EnvAttack, e - 1);
        add(envId(e, "hold"), env, env, "Hold", P::EnvHold, e - 1);
        add(envId(e, "decay"), env, env, "Decay", P::EnvDecay, e - 1);
        add(envId(e, "sustain"), env, env, "Sustain", P::EnvSustain, e - 1);
        add(envId(e, "release"), env, env, "Release", P::EnvRelease, e - 1);
        add(envId(e, "amount"), env, env, "Amount", P::EnvAmount, e - 1);
        add(envGateId(e), env, env, "Gate", P::EnvGate, e - 1, 0, true); // the ENV panel's GATE socket
    }
    for (int l = 1; l <= kNumLfos; ++l) {
        const juce::String lfo = "LFO " + juce::String(l);
        add(lfoId(l, "rate"), lfo, lfo, "Rate", P::LfoRate, l - 1);
        r.byKnob[lfoId(l, "division")] = r.byId[lfoId(l, "rate")]; // the synced rate knob moves the rate too
        add(lfoId(l, "amount"), lfo, lfo, "Amount", P::LfoAmount, l - 1);
    }
    // Global (only global sources reach them): bus volume / pan, and every setting of every bus effect pool
    // slot (menus list the effects that exist, by name)
    for (int bus = 0; bus < kNumFxBuses; ++bus) {
        const auto name = busName(bus);
        add(busId(bus, "volume"), "Buses/" + name, name, "Volume", P::BusVolume, bus);
        add(busId(bus, "pan"), "Buses/" + name, name, "Pan", P::BusPan, bus);
    }
    for (int pool = 0; pool < kBusFxPool; ++pool)
        for (int key = BusFxMix; key < kNumBusFxKeys; ++key)
            add(busFxDestId(pool, key), "Buses", "FX " + juce::String(pool + 1), busFxKeys[key], P::BusFx, pool, key);
    return r;
}

const Registry& registry() {
    static const Registry r = build();
    return r;
}

} // namespace

const std::vector<ModDest>& modDestinations() { return registry().list; }

const ModDest* findModDest(const juce::String& paramId) {
    const auto& r = registry();
    const auto it = r.byKnob.find(paramId);
    return it == r.byKnob.end() ? nullptr : &r.list[static_cast<size_t>(it->second)];
}

const ModDest* modDestById(const juce::String& id) {
    const auto& r = registry();
    const auto it = r.byId.find(id);
    return it == r.byId.end() ? nullptr : &r.list[static_cast<size_t>(it->second)];
}

} // namespace params
