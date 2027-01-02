// Factory patch generator: builds every patch through the real processor API, level-matches it and writes
// <out>/<Category>/<Name>.moderpatch. Sources are taken from ModerProcessor::presetRoot() (the build installs
// presets/ there), so the patches store them as "@presets/...".
//
//   moder_patchgen <out dir>          write the patches
//   moder_patchgen <out dir> <a,b>    only the patches whose name contains a or b
//   moder_patchgen --list             print every parameter id with its range and default
//
// See docs/PATCHES.md.

#include "../../plugin/src/ModDestinations.h"
#include "../../plugin/src/Parameters.h"
#include "../../plugin/src/PluginProcessor.h"
#include "../../plugin/src/fx/FxTypes.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <map>
#include <thread>
#include <tuple>

namespace {

using Kind = ModerProcessor::SourceKind;
constexpr int kVoice = params::kVoicePath;
constexpr int kMain = params::kMainBus;
constexpr int kBlock = 256;
constexpr double kRate = 48000.0;

[[noreturn]] void die(const juce::String& msg) {
    std::fprintf(stderr, "patchgen: %s\n", msg.toRawUTF8());
    std::exit(1);
}

int indexOf(const juce::StringArray& names, const juce::String& name, const char* what) {
    const int i = names.indexOf(name);
    if (i < 0)
        die(juce::String("unknown ") + what + " '" + name + "'");
    return i;
}

// One patch under construction.
struct G {
    ModerProcessor& p;
    juce::String name, category, description;

    // Host parameter by plain value
    void set(const juce::String& id, float plain) {
        auto* param = p.state().getParameter(id);
        if (param == nullptr)
            die("unknown parameter " + id + " (" + name + ")");
        const auto range = param->getNormalisableRange();
        if (plain < range.start - 1.0e-4f || plain > range.end + 1.0e-4f)
            die(id + " = " + juce::String(plain) + " outside " + juce::String(range.start) + ".." + juce::String(range.end) + " (" + name + ")");
        param->setValueNotifyingHost(param->convertTo0to1(plain));
    }
    // Host parameter by choice name / "on" / "off"
    void set(const juce::String& id, const char* text) {
        auto* param = p.state().getParameter(id);
        if (param == nullptr)
            die("unknown parameter " + id + " (" + name + ")");
        const juce::String t(text);
        if (auto* c = dynamic_cast<juce::AudioParameterChoice*>(param)) {
            set(id, static_cast<float>(indexOf(c->choices, t, id.toRawUTF8())));
        } else if (dynamic_cast<juce::AudioParameterBool*>(param) != nullptr) {
            if (t != "on" && t != "off")
                die(id + ": on / off expected");
            param->setValueNotifyingHost(t == "on" ? 1.0f : 0.0f);
        } else {
            die(id + " is not a choice or switch");
        }
    }

    // Slots
    static int key(int osc, int slot) { return params::slotKey(osc, slot); }
    juce::String sid(int osc, int slot, const char* field) const { return params::slotId(osc, slot, field); }
    void slot(int osc, int s, const char* type) { set(sid(osc, s, "type"), type); }
    void basic(int osc, int s, const char* shape, const char* model = "Ideal") {
        slot(osc, s, "Basic");
        set(sid(osc, s, "shape"), shape);
        set(sid(osc, s, "model"), model);
    }
    void sset(int osc, int s, const char* field, float v) { set(sid(osc, s, field), v); }
    void sset(int osc, int s, const char* field, const char* v) { set(sid(osc, s, field), v); }
    void unison(int osc, int s, int voices, float detune, float spread = 0.8f, const char* curve = "Linear") {
        sset(osc, s, "unison", static_cast<float>(voices));
        sset(osc, s, "detune", detune);
        sset(osc, s, "spread", spread);
        sset(osc, s, "detune_curve", curve);
    }
    void source(int osc, int s, Kind kind, const juce::String& relative) {
        const auto f = ModerProcessor::presetRoot().getChildFile(relative);
        if (!f.exists())
            die("missing source " + f.getFullPathName() + " (" + name + ")");
        p.setSlotSource(key(osc, s), kind, f);
        pending.push_back({key(osc, s), kind});
    }
    void multisample(int osc, int s, const juce::String& relative) {
        slot(osc, s, "Multisample");
        source(osc, s, Kind::Multisample, "Multisamples/" + relative);
    }
    void wavetable(int osc, int s, const juce::String& relative, float index = 0.0f) {
        slot(osc, s, "Wavetable");
        source(osc, s, Kind::Wavetable, "Wavetables/" + relative);
        sset(osc, s, "index", index);
    }
    void waveform(int osc, int s, const juce::String& relative) {
        slot(osc, s, "Waveform");
        source(osc, s, Kind::Waveform, "Wavetables/" + relative);
    }
    void noise(int osc, int s, const char* type, float tone = 0.5f) {
        slot(osc, s, "Noise");
        sset(osc, s, "noise_type", type);
        sset(osc, s, "noise_tone", tone);
    }
    void granular(int osc, int s, const juce::String& relative, std::initializer_list<std::pair<const char*, float>> fields) {
        slot(osc, s, "Granular");
        source(osc, s, Kind::Granular, relative);
        for (const auto& [f, v] : fields) {
            int field = -1;
            for (int i = 0; i < params::kNumGranularFields; ++i)
                if (juce::String(params::granularFields[i].name) == f)
                    field = i;
            if (field < 0)
                die(juce::String("unknown granular field ") + f);
            p.setGranularValue(key(osc, s), field, v);
        }
    }

    // Phase distortion: the slot plays `v` (see moder::PdSettings)
    void pd(int osc, int s, const moder::PdSettings& v) {
        slot(osc, s, "Phase Dist");
        p.setPdSettings(key(osc, s), v);
    }

    // FM: `routes` are {to, from, amount} with from = 6 for the output; ops 0..5 = OP1..OP6
    struct Op { int op; float ratio; float level; float decay = 300.0f, sustain = 1.0f, release = 3000.0f, attack = 0.0f, detune = 0.0f, velocity = 0.0f; };
    void fm(int osc, int s, std::initializer_list<Op> ops, std::initializer_list<std::array<float, 3>> routes, float amount = 1.0f, float feedback = 0.0f) {
        slot(osc, s, "FM");
        const int k = key(osc, s);
        p.applyFmPreset(k, -1);
        for (int t = 0; t < params::kNumFmOps; ++t)
            p.setFmValue(k, t, params::FmLevel, 0.0f);
        for (const auto& o : ops) {
            const float coarse = std::floor(o.ratio);
            p.setFmValue(k, o.op, params::FmCoarse, o.ratio < 1.0f ? 0.0f : coarse);
            p.setFmValue(k, o.op, params::FmFine, o.ratio < 1.0f ? 0.0f : std::min(0.99f, (o.ratio - coarse) / std::max(1.0f, coarse)));
            p.setFmValue(k, o.op, params::FmLevel, o.level);
            p.setFmValue(k, o.op, params::FmAttack, o.attack);
            p.setFmValue(k, o.op, params::FmDecay, o.decay);
            p.setFmValue(k, o.op, params::FmSustain, o.sustain);
            p.setFmValue(k, o.op, params::FmRelease, o.release);
            p.setFmValue(k, o.op, params::FmDetune, o.detune);
            p.setFmValue(k, o.op, params::FmVelocity, o.velocity);
        }
        for (const auto& r : routes)
            p.setFmRoute(k, static_cast<int>(r[0]), static_cast<int>(r[1]), r[2]);
        sset(osc, s, "fm_amount", amount);
        sset(osc, s, "fm_feedback", feedback);
    }

    // FM in voice mode on a chip engine model: `ops` set the chip registers (the classic fields get a rough copy so
    // switching the model back to 6-op Classic still plays something)
    struct ChipOp { int op; int mul; int tl; int ar = 31, d1r = 0, sl = 0, d2r = 0, rr = 8; int dt1 = 0; int wave = 0; };
    void chipFm(int osc, int s, moder::FmChipModel model, std::initializer_list<ChipOp> ops, std::initializer_list<std::array<float, 3>> routes,
                float feedback = 0.0f) {
        slot(osc, s, "FM");
        const int k = key(osc, s);
        p.applyFmPreset(k, -1);
        for (int t = 0; t < params::kNumFmOps; ++t)
            p.setFmValue(k, t, params::FmLevel, 0.0f);
        for (const auto& o : ops) {
            p.setFmValue(k, o.op, params::FmCoarse, static_cast<float>(o.mul));
            p.setFmValue(k, o.op, params::FmLevel, juce::jlimit(0.0f, 1.0f, 1.0f - o.tl / 100.0f));
        }
        for (const auto& r : routes)
            p.setFmRoute(k, static_cast<int>(r[0]), static_cast<int>(r[1]), r[2]);
        sset(osc, s, "fm_amount", 1.0f);
        sset(osc, s, "fm_feedback", feedback);
        p.setFmModel(k, model);
        for (const auto& o : ops) {
            auto c = p.chipFields(k, o.op);
            c.mul = static_cast<std::uint8_t>(o.mul);
            c.tl = static_cast<std::uint8_t>(o.tl);
            c.ar = static_cast<std::uint8_t>(o.ar);
            c.d1r = static_cast<std::uint8_t>(o.d1r);
            c.sl = static_cast<std::uint8_t>(o.sl);
            c.d2r = static_cast<std::uint8_t>(o.d2r);
            c.rr = static_cast<std::uint8_t>(o.rr);
            c.dt1 = static_cast<std::int8_t>(o.dt1);
            c.wave = static_cast<std::uint8_t>(o.wave);
            p.setChipFields(k, o.op, c);
        }
    }

    // Physical model: exciter / resonator by name, the rest 0..1 as the knobs
    void physical(int osc, int s, const char* exciter, const char* resonator, float decay, float tone, float position = 0.2f,
                  float material = 0.0f, float force = 0.6f) {
        slot(osc, s, "Physical");
        sset(osc, s, "phys_exciter", exciter);
        sset(osc, s, "phys_resonator", resonator);
        sset(osc, s, "phys_decay", decay);
        sset(osc, s, "phys_tone", tone);
        sset(osc, s, "phys_position", position);
        sset(osc, s, "phys_material", material);
        sset(osc, s, "phys_force", force);
    }
    // The physical string options (after physical()): bridge by name, courses 1..3, body / tension / spread 0..1
    void physString(int osc, int s, const char* bridge, int courses, float body, float tension, float spread = 0.3f) {
        sset(osc, s, "phys_bridge", bridge);
        sset(osc, s, "phys_courses", static_cast<float>(courses));
        sset(osc, s, "phys_body", body);
        sset(osc, s, "phys_tension", tension);
        sset(osc, s, "phys_spread", spread);
    }

    // Spectral resynthesis of a sample / .sfz (relative to the preset root); fields by name, lenses as
    // {type, t0, t1, f0, f1, amount, param}
    struct Lens { const char* type; float t0 = 0.0f, t1 = 1.0f, f0 = 0.0f, f1 = 1.0f, amount = 1.0f, param = 0.0f; };
    void spectral(int osc, int s, const juce::String& relative, std::initializer_list<std::pair<const char*, float>> fields,
                  std::initializer_list<Lens> lenses = {}) {
        slot(osc, s, "Spectral");
        source(osc, s, Kind::Spectral, relative);
        const int k = key(osc, s);
        for (const auto& [f, v] : fields) {
            int field = -1;
            for (int i = 0; i < params::kNumSpectralFields; ++i)
                if (juce::String(params::spectralFields[i].name) == f)
                    field = i;
            if (field < 0)
                die(juce::String("unknown spectral field ") + f);
            p.setSpectralValue(k, field, v);
        }
        int l = 0;
        for (const auto& lens : lenses) {
            p.setLensValue(k, l, params::LnType, static_cast<float>(indexOf(params::lensTypes, lens.type, "lens type")));
            p.setLensValue(k, l, params::LnT0, lens.t0);
            p.setLensValue(k, l, params::LnT1, lens.t1);
            p.setLensValue(k, l, params::LnF0, lens.f0);
            p.setLensValue(k, l, params::LnF1, lens.f1);
            p.setLensValue(k, l, params::LnAmount, lens.amount);
            p.setLensValue(k, l, params::LnParam, lens.param);
            ++l;
        }
    }

    // WaveChain: sources relative to the preset root, then steps {source, seconds, semis, level, fade}; play = chainPlayModes
    struct Step { int source; float seconds; float semis = 0.0f; float level = 1.0f; float fade = 0.0f; };
    void waveChain(int osc, int s, std::initializer_list<const char*> sources, std::initializer_list<Step> steps, const char* play = "Loop") {
        slot(osc, s, "WaveChain");
        const int k = key(osc, s);
        p.resetWaveChain(k);
        for (const auto* rel : sources) {
            const auto f = ModerProcessor::presetRoot().getChildFile(rel);
            if (!f.exists())
                die("missing chain source " + f.getFullPathName() + " (" + name + ")");
            if (p.addWaveChainSource(k, f) < 0)
                die("wave chain full");
        }
        p.setChainValue(k, params::ChSteps, static_cast<float>(steps.size()));
        p.setChainValue(k, params::ChPlay, static_cast<float>(indexOf(params::chainPlayModes, play, "chain play")));
        p.setChainValue(k, params::ChLoopStart, 0.0f);
        p.setChainValue(k, params::ChLoopEnd, static_cast<float>(steps.size() - 1));
        int i = 0;
        for (const auto& st : steps) {
            p.setStepValue(k, i, params::StSource, static_cast<float>(st.source));
            p.setStepValue(k, i, params::StSeconds, st.seconds);
            p.setStepValue(k, i, params::StSemis, st.semis);
            p.setStepValue(k, i, params::StLevel, st.level);
            p.setStepValue(k, i, params::StFade, st.fade);
            ++i;
        }
        pending.push_back({k, Kind::WaveChain});
    }
    // One step field for every step of a chain, in step order (after waveChain())
    void chainSteps(int osc, int s, int field, std::initializer_list<float> values) {
        int i = 0;
        for (float v : values)
            p.setStepValue(key(osc, s), i++, field, v);
    }
    // Tempo-synced steps: each step lasts the given sixteenths
    void chainSync(int osc, int s, std::initializer_list<float> sixteenths) {
        p.setChainValue(key(osc, s), params::ChSync, 1.0f);
        chainSteps(osc, s, params::StSixteenths, sixteenths);
    }
    void chainLoop(int osc, int s, int start, int end) {
        p.setChainValue(key(osc, s), params::ChLoopStart, static_cast<float>(start));
        p.setChainValue(key(osc, s), params::ChLoopEnd, static_cast<float>(end));
    }

    // Custom wave: frames of additive harmonics (amplitude of harmonic 1, 2, ...), each normalised to peak 1
    void custom(int osc, int s, std::initializer_list<std::vector<float>> frames) {
        slot(osc, s, "Custom");
        std::vector<std::vector<float>> out;
        for (const auto& h : frames) {
            std::vector<float> cycle(2048, 0.0f);
            for (size_t n = 0; n < h.size(); ++n)
                for (int i = 0; i < 2048; ++i)
                    cycle[static_cast<size_t>(i)] += h[n] * std::sin(juce::MathConstants<float>::twoPi * static_cast<float>((n + 1) * i) / 2048.0f);
            float peak = 1.0e-6f;
            for (float v : cycle)
                peak = std::max(peak, std::abs(v));
            for (float& v : cycle)
                v /= peak;
            out.push_back(std::move(cycle));
        }
        p.setCustomFrames(key(osc, s), out);
    }

    // Envelopes / LFOs
    void env(int e, float a, float d, float s, float r, float hold = 0.0f) {
        set(params::envId(e, "attack"), a);
        set(params::envId(e, "hold"), hold);
        set(params::envId(e, "decay"), d);
        set(params::envId(e, "sustain"), s);
        set(params::envId(e, "release"), r);
    }
    void lfo(int l, const char* shape, float rate, const char* division = nullptr) {
        set(params::lfoId(l, "shape"), shape);
        set(params::lfoId(l, "rate"), rate);
        if (division != nullptr) {
            set(params::lfoId(l, "sync"), "on");
            set(params::lfoId(l, "division"), division);
        }
    }
    void lset(int l, const char* field, float v) { set(params::lfoId(l, field), v); }
    void lset(int l, const char* field, const char* v) { set(params::lfoId(l, field), v); }

    // Inserts on a path's lane; returns the pool slot (for modulation ids)
    int insert(int path, int lane, const char* kind, std::initializer_list<std::pair<const char*, float>> fields) {
        const int slot = p.addInsert(path, lane, indexOf(params::insertKinds, kind, "insert kind"));
        if (slot < 0)
            die("insert pool full");
        for (const auto& [f, v] : fields) {
            const int field = params::insertFieldIndex(f);
            if (field < 0)
                die(juce::String("unknown insert field ") + f);
            p.setInsertValue(path, slot, field, v);
        }
        return slot;
    }
    int filter(int path, int lane, const char* type, float cutoff, float res = 0.0f, float drive = 0.0f, float keytrack = 0.0f) {
        return insert(path, lane, "Filter", {{"filter", static_cast<float>(indexOf(params::filterTypes, type, "filter"))},
                                             {"cutoff", cutoff}, {"res", res}, {"drive", drive}, {"keytrack", keytrack}});
    }
    int dist(int path, int lane, const char* mode, float drive, float shape = 0.0f, float out = 0.0f, float mix = 1.0f) {
        return insert(path, lane, "Distortion", {{"dist_mode", static_cast<float>(indexOf(params::distortionModes, mode, "dist mode"))},
                                                 {"dist_drive", drive}, {"dist_shape", shape}, {"dist_out", out}, {"mix", mix}});
    }
    static juce::String fxDest(int path, int slot, const char* field) { return params::fxId(path, slot, field); }

    // Bus effects (bus 0..2, kMain): p values are normalised 0..1 as the FX knobs
    void fx(int bus, int type, int mode, float mix, std::initializer_list<float> values) {
        const int at = p.addBusFx(bus, type);
        if (at < 0)
            die("bus fx pool full");
        const int pool = p.busFxPoolSlot(bus, at);
        p.setBusFxValue(pool, params::BusFxMode, static_cast<float>(mode));
        p.setBusFxValue(pool, params::BusFxMix, mix);
        int k = params::BusFxP1;
        for (float v : values)
            p.setBusFxValue(pool, k++, v);
    }

    // Modulation: source by name ("Env 2", "LFO 1", "Velocity", "Mod Wheel", ...), destination id
    int mod(const char* source, const juce::String& dest, float amount, bool bipolar = false) {
        if (params::modDestById(dest) == nullptr)
            die("unknown mod destination " + dest + " (" + name + ")");
        const int m = p.addModRoute(indexOf(params::modSources, source, "mod source"), dest);
        if (m < 0)
            die("no free mod slot");
        set(params::modId(m, "amt"), amount);
        set(params::modId(m, "bipolar"), bipolar ? "on" : "off");
        return m;
    }

    // Arp sequencer pattern 1 (semitones, kArpSeqRest = rest)
    void arpSteps(int arpSeq, std::initializer_list<int> steps) {
        auto pat = ModerProcessor::defaultArpSeqPattern();
        size_t i = 0;
        for (int v : steps)
            pat[i++] = v;
        p.setArpSeqPattern(arpSeq - 1, 0, pat);
        set(params::arpSeqId(arpSeq, "length"), static_cast<float>(steps.size()));
    }
    void modSteps(int modSeq, std::initializer_list<float> levels) {
        auto pat = ModerProcessor::defaultModSeqPattern();
        size_t i = 0;
        for (float v : levels)
            pat[i++] = v;
        p.setModSeqPattern(modSeq - 1, 0, pat);
        set(params::modSeqId(modSeq, "length"), static_cast<float>(levels.size()));
    }

    // An oscillator's share of the mix (there is no oscillator level: it scales its switched-on slots' levels
    // once the patch is built, see applyOscLevels)
    void oscLevel(int osc, float v) { oscGain[static_cast<size_t>(osc - 1)] = v; }
    void applyOscLevels() {
        for (int o = 1; o <= params::kNumOscs; ++o) {
            const float k = oscGain[static_cast<size_t>(o - 1)];
            if (k == 1.0f)
                continue;
            for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
                if (juce::roundToInt(p.state().getRawParameterValue(sid(o, s, "type"))->load()) == params::TypeOff)
                    continue;
                set(sid(o, s, "level"), p.state().getRawParameterValue(sid(o, s, "level"))->load() * k);
            }
        }
    }

    // Voice lane 1 at full level for the slots patches use (the defaults are 50 %: headroom for
    // layering, but too quiet for one sound)
    void unityLane1() {
        set(params::laneId(kVoice, 0, "volume"), 1.0f);
        for (int o = 1; o <= 2; ++o) {
            for (int s = 0; s < 5; ++s)
                set(params::slotSendId(o, s, 0), 1.0f);
        }
    }

    struct Pending { int key; Kind kind; };
    std::vector<Pending> pending;
    int testNote = 60;
    float testSeconds = 1.5f;
    std::array<float, params::kNumOscs> oscGain{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
};

constexpr int R = moder::kArpSeqRest;

void keepAudioFlowing(ModerProcessor& p) {
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer none;
    p.processBlock(buffer, none);
}

void waitForSources(G& g) {
    for (const auto& [k, kind] : g.pending) {
        for (int i = 0; i < 1500; ++i) { // up to ~15 s
            const auto st = g.p.slotStatus(k, kind);
            if (!st.loading && (!st.name.empty() || !st.error.empty())) {
                if (!st.error.empty())
                    die(g.name + ": " + juce::String(st.error));
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            keepAudioFlowing(g.p);
        }
    }
    g.p.pollBakes();
    for (int i = 0; i < 20; ++i)
        keepAudioFlowing(g.p);
}

// RMS (dB) of a held note and its peak; silence in between notes is skipped
std::pair<double, double> measure(ModerProcessor& p, int note, float seconds) {
    juce::AudioBuffer<float> buffer(2, kBlock);
    const int blocks = static_cast<int>(seconds * kRate / kBlock);
    double sum = 0.0;
    long n = 0;
    float peak = 0.0f;
    for (int b = 0; b < blocks + 400; ++b) {
        juce::MidiBuffer midi;
        if (b == 0) {
            midi.addEvent(juce::MidiMessage::noteOn(1, note, 0.8f), 0);
            midi.addEvent(juce::MidiMessage::noteOn(1, note + 7, 0.8f), 0);
        }
        if (b == blocks) {
            midi.addEvent(juce::MidiMessage::noteOff(1, note), 0);
            midi.addEvent(juce::MidiMessage::noteOff(1, note + 7), 0);
        }
        p.processBlock(buffer, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) {
                const float v = buffer.getSample(c, i);
                if (!std::isfinite(v))
                    return {1000.0, 1000.0};
                peak = std::max(peak, std::abs(v));
                if (b < blocks) {
                    sum += double(v) * v;
                    ++n;
                }
            }
    }
    const double rms = std::sqrt(sum / static_cast<double>(std::max(1L, n)));
    return {20.0 * std::log10(std::max(rms, 1.0e-9)), 20.0 * std::log10(std::max<double>(peak, 1.0e-9))};
}

using Build = std::function<void(G&)>;
struct Def { const char* category; const char* name; const char* description; Build build; };

// Common helpers -------------------------------------------------------------------------------------------------

// The usual subtractive voice: a voice-lane filter driven by Env 2, velocity and the mod wheel; returns its slot
int subtractive(G& g, const char* type, float cutoff, float res, float envAmt, float drive = 0.0f, float keytrack = 0.5f) {
    const int f = g.filter(kVoice, 0, type, cutoff, res, drive, keytrack);
    if (envAmt != 0.0f)
        g.mod("Env 2", G::fxDest(kVoice, f, "cutoff"), envAmt);
    g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.12f);
    g.mod("Mod Wheel", G::fxDest(kVoice, f, "cutoff"), 0.3f);
    return f;
}
void vibratoWheel(G& g, int osc = 1, float depth = 0.12f) {
    g.lfo(2, "Sine", 5.2f);
    g.lset(2, "delay", 250.0f);
    g.lset(2, "fade", 400.0f);
    g.mod("LFO 2", params::oscId(osc, "fine"), depth, true);
}
void reverb(G& g, int mode, float mix, float decay = 0.45f, float tone = 0.6f) {
    g.fx(kMain, moderfx::FxReverb, mode, mix, {decay, tone, 0.2f, 1.0f, 0.8f});
}
void delay(G& g, int mode, float mix, float feedback = 0.35f, float division = 8.0f) {
    g.fx(kMain, moderfx::FxDelay, mode, mix, {0.5f, feedback, 0.5f, moderfx::fxmap::divisionValue(static_cast<int>(division)), 0.2f});
}
void chorus(G& g, int mode = moderfx::ChorusI, float mix = 0.5f) { g.fx(kMain, moderfx::FxChorus, mode, mix, {1.0f}); }

// The patches ----------------------------------------------------------------------------------------------------

// A phase distortion envelope: up to 8 (rate, level) steps, the sustain step (-1 = none); the end is the last step.
moder::PdEnvelope pdEnv(std::initializer_list<std::pair<int, int>> steps, int sustain) {
    moder::PdEnvelope e;
    int i = 0;
    for (const auto& [r, l] : steps) {
        e.rate[static_cast<size_t>(i)] = static_cast<std::uint8_t>(r);
        e.level[static_cast<size_t>(i)] = static_cast<std::uint8_t>(l);
        ++i;
    }
    e.end = std::max(0, i - 1);
    e.sustain = sustain;
    return e;
}
moder::PdLine pdLine(int wave1, int wave2, moder::PdEnvelope dco, moder::PdEnvelope dcw, moder::PdEnvelope dca, int dcwKf = 0, int dcaKf = 0) {
    moder::PdLine l;
    l.wave1 = wave1;
    l.wave2 = wave2;
    l.dco = dco;
    l.dcw = dcw;
    l.dca = dca;
    l.dcwKeyFollow = dcwKf;
    l.dcaKeyFollow = dcaKf;
    return l;
}

std::vector<Def> patches() {
    using namespace moderfx;
    std::vector<Def> d;

    // BASS ----------------------------------------------------------------------------------------------------
    d.push_back({"Bass", "Round Sub", "Sine with a triangle an octave up, a gentle lowpass. Sits under anything. Wheel: brighter.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.basic(1, 1, "Triangle");
                     g.sset(1, 1, "octave", 1.0f);
                     g.sset(1, 1, "level", 0.35f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 2.0f, 400.0f, 0.85f, 120.0f);
                     g.env(2, 1.0f, 300.0f, 0.2f, 150.0f);
                     subtractive(g, "LP 24", 600.0f, 0.1f, 0.12f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 40.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Juno Pluck Bass", "Juno DCO saw plus a square sub, JN lowpass snapped open by Env 2. The classic house bass.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Juno DCO");
                     g.basic(1, 1, "Pulse", "Juno DCO");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 600.0f, 0.6f, 90.0f);
                     g.env(2, 0.5f, 220.0f, 0.0f, 120.0f);
                     subtractive(g, "JN LP", 280.0f, 0.35f, 0.38f);
                     chorus(g, ChorusI, 0.35f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Reese Tide", "Two wide detuned saw stacks with a slow LFO breathing the lowpass. Drum and bass weight.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Curtis 3340");
                     g.unison(1, 0, 4, 18.0f, 0.5f);
                     g.basic(1, 1, "Saw", "Curtis 3340");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.5f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 5.0f, 500.0f, 1.0f, 200.0f);
                     const int f = subtractive(g, "MG LP 24", 700.0f, 0.2f, 0.0f, 0.3f);
                     g.lfo(1, "Triangle", 0.15f);
                     g.mod("LFO 1", G::fxDest(kVoice, f, "cutoff"), 0.12f, true);
                     g.mod("LFO 1", params::slotId(1, 0, "detune"), 0.15f, true);
                     g.set(params::voiceMode, "Legato");
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Acid Squelch", "One saw, a resonant 18 dB lowpass, accent from velocity, slides when legato. Turn the wheel for squelch.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Mini D");
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 300.0f, 0.7f, 60.0f);
                     g.env(2, 0.5f, 260.0f, 0.0f, 80.0f);
                     const int f = subtractive(g, "LP 18", 330.0f, 0.78f, 0.42f, 0.25f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "res"), 0.15f);
                     g.dist(kVoice, 0, "Soft", 14.0f, 0.2f, -6.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 70.0f);
                     delay(g, DelayPingPong, 0.15f, 0.3f, 4.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Vowel Monster", "A fuzz wavetable scanned by a synced LFO into a folding distortion and a talking formant filter. Wheel: more mouth.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Growl/Fuzz.wav", 0.2f);
                     g.unison(1, 0, 3, 12.0f, 0.4f);
                     g.basic(1, 1, "Sine");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.7f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 500.0f, 0.9f, 120.0f);
                     g.lfo(1, "Saw Down", 2.0f, "1/8");
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.6f);
                     g.dist(kVoice, 0, "Fold", 18.0f, 0.3f, -9.0f, 0.7f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.2f}, {"fm_sharp", 0.6f}, {"mix", 0.8f}});
                     g.mod("LFO 1", G::fxDest(kVoice, fm, "fm_vowel"), 0.5f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, fm, "fm_shift"), 0.4f);
                     g.filter(kVoice, 0, "LP 12", 5000.0f, 0.0f);
                     g.set(params::voiceMode, "Mono");
                     g.fx(kMain, FxCompressor, CompPeak, 1.0f, {0.6f, 0.4f, 0.3f, 0.4f, 0.25f});
                     g.testNote = 36;
                 }});

    // LEADS ---------------------------------------------------------------------------------------------------
    d.push_back({"Leads", "Mono Saw Lead", "Three slightly detuned saws, glide, delayed vibrato on the wheel. Plays any melody.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "OB SEM");
                     g.unison(1, 0, 3, 9.0f, 0.4f);
                     g.env(1, 3.0f, 400.0f, 0.85f, 220.0f);
                     g.env(2, 2.0f, 500.0f, 0.4f, 300.0f);
                     subtractive(g, "SM LP", 1800.0f, 0.2f, 0.22f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 90.0f);
                     vibratoWheel(g);
                     delay(g, DelayStereo, 0.18f, 0.3f);
                     reverb(g, ReverbPlate, 0.15f);
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "Square Whistle", "Hollow pulse with slow PWM and a touch of breath noise. Soft, singing, round.",
                 [](G& g) {
                     g.basic(1, 0, "Pulse", "SSM 2030");
                     g.sset(1, 0, "width", 0.35f);
                     g.noise(1, 1, "Pink", 0.6f);
                     g.sset(1, 1, "level", 0.06f);
                     g.env(1, 25.0f, 400.0f, 0.9f, 260.0f);
                     g.lfo(1, "Triangle", 0.4f);
                     g.mod("LFO 1", params::slotId(1, 0, "width"), 0.25f, true);
                     subtractive(g, "LP 12", 2600.0f, 0.1f, 0.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 60.0f);
                     vibratoWheel(g, 1, 0.18f);
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "Hyper Saw", "Nine-voice super-detuned saw with an octave stack, chorus, ping-pong delay and a big hall. Trance lift-off.",
                 [](G& g) {
                     g.basic(1, 0, "Saw");
                     g.unison(1, 0, 9, 35.0f, 1.0f, "Super");
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack", 2.0f);
                     g.sset(1, 0, "stack_interval", "Octaves");
                     g.env(1, 4.0f, 600.0f, 0.85f, 400.0f);
                     g.env(2, 1.0f, 900.0f, 0.5f, 400.0f);
                     subtractive(g, "LP 12", 3500.0f, 0.1f, 0.2f);
                     g.filter(kVoice, 0, "HP 12", 140.0f);
                     chorus(g, ChorusII, 0.35f);
                     delay(g, DelayPingPong, 0.22f, 0.4f, 5.0f);
                     reverb(g, ReverbVintageHall, 0.3f, 0.6f);
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "FM Brass Lead", "Two-operator FM: the modulator's envelope blooms the brass, velocity adds bite. Wheel: vibrato.",
                 [](G& g) {
                     g.fm(1, 0, {{0, 1.0f, 1.0f, 800.0f, 0.9f, 300.0f, 10.0f}, {1, 1.0f, 0.55f, 600.0f, 0.35f, 300.0f, 40.0f, 0.0f, 0.6f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}}, 1.0f, 0.15f);
                     g.env(1, 15.0f, 500.0f, 0.85f, 250.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 50.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "fm_amount"), 0.3f);
                     vibratoWheel(g, 1, 0.15f);
                     reverb(g, ReverbRoom, 0.18f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Ring Riot", "Saw through a key-tracked ring modulator whose ratio jumps with a sample-and-hold LFO, crushed and thrown into tape echoes.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Mini D");
                     g.basic(1, 1, "Pulse");
                     g.sset(1, 1, "semitones", 7.0f);
                     g.sset(1, 1, "level", 0.5f);
                     g.env(1, 2.0f, 300.0f, 0.8f, 200.0f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 0.0f}, {"ring_ratio", 1.5f}, {"mix", 0.7f}});
                     g.lfo(1, "S&H", 6.0f, "1/16");
                     g.mod("LFO 1", G::fxDest(kVoice, ring, "ring_ratio"), 0.3f, true);
                     g.dist(kVoice, 0, "Crush", 10.0f, 0.4f, -6.0f, 0.6f);
                     subtractive(g, "MG LP 24", 3000.0f, 0.3f, 0.0f);
                     g.set(params::voiceMode, "Mono");
                     g.fx(kMain, FxDelay, DelayTape, 0.3f, {0.5f, 0.5f, 0.4f, fxmap::divisionValue(8), 0.3f});
                     g.testNote = 67;
                 }});

    // PADS ----------------------------------------------------------------------------------------------------
    d.push_back({"Pads", "Warm Analog Pad", "Two detuned Juno saws, slow attack and release, JN lowpass and the BBD chorus. A pad that just works.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Juno DCO");
                     g.unison(1, 0, 2, 10.0f, 0.7f);
                     g.basic(1, 1, "Pulse", "Juno DCO");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.4f);
                     g.env(1, 600.0f, 1000.0f, 0.85f, 1500.0f);
                     g.env(2, 900.0f, 2000.0f, 0.5f, 1500.0f);
                     subtractive(g, "JN LP", 1100.0f, 0.15f, 0.15f);
                     chorus(g, ChorusII, 0.5f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Pads", "Glass Motion", "A bright table slowly scanned by two LFOs, unison spread wide. Shimmering and alive.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Evolving/BrightBlend.wav", 0.1f);
                     g.unison(1, 0, 5, 14.0f, 1.0f);
                     g.wavetable(1, 1, "Moder/Evolving/OvertoneScan.wav", 0.5f);
                     g.sset(1, 1, "octave", 1.0f);
                     g.sset(1, 1, "level", 0.4f);
                     g.env(1, 900.0f, 1500.0f, 0.9f, 2500.0f);
                     g.lfo(1, "Sine", 0.08f);
                     g.lfo(3, "Triangle", 0.13f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.4f, true);
                     g.mod("LFO 3", params::slotId(1, 1, "index"), 0.5f, true);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     g.fx(kMain, FxPhaser, 1, 0.3f, {0.2f, 0.6f, 0.3f, 0.6f});
                     reverb(g, ReverbVintageHall, 0.4f, 0.6f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Choir of Glass", "The vowel choir multisample under a slowly drifting formant filter, with an airy octave on top.",
                 [](G& g) {
                     g.multisample(1, 0, "Pads/VowelChoir.sfz");
                     g.basic(1, 1, "Sine");
                     g.sset(1, 1, "octave", 1.0f);
                     g.sset(1, 1, "level", 0.15f);
                     g.env(1, 500.0f, 1500.0f, 0.9f, 2000.0f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.5f}, {"fm_sharp", 0.4f}, {"mix", 0.5f}});
                     g.lfo(1, "Smooth Random", 0.2f);
                     g.mod("LFO 1", G::fxDest(kVoice, fm, "fm_vowel"), 0.4f, true);
                     chorus(g, ChorusII, 0.3f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Nebula Drift", "Nebula multisample with a sine sub, into the Cosmos reverb with a long swelling tail. Wheel opens the filter.",
                 [](G& g) {
                     g.multisample(1, 0, "Pads/Nebula.sfz");
                     g.basic(1, 1, "Sine");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.3f);
                     g.env(1, 1200.0f, 2000.0f, 0.9f, 3500.0f);
                     subtractive(g, "SM LP", 1500.0f, 0.15f, 0.0f);
                     g.fx(kMain, FxCosmos, 0, 0.45f, {0.45f, 0.4f, 0.1f, 0.4f, 0.8f});
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Granular Fog", "A slow tide pulled apart into a cloud of sprayed, pitch-scattered grains on octaves and fifths. Ambient weather.",
                 [](G& g) {
                     g.granular(1, 0, "Multisamples/Pads/SlowTide.sfz",
                                {{"speed", 0.2f}, {"size", 260.0f}, {"density", 14.0f}, {"spray", 0.4f}, {"pitch_rand", 12.0f},
                                 {"quant", 3.0f}, {"pan_rand", 1.0f}, {"window", 1.0f}, {"reverse", 0.3f}});
                     g.env(1, 1500.0f, 2000.0f, 0.9f, 4000.0f);
                     g.lfo(1, "Smooth Random", 0.1f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.4f, true);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     g.fx(kMain, FxCosmos, 0, 0.5f, {0.6f, 0.5f, 0.15f, 0.5f, 0.7f});
                     g.testSeconds = 3.0f;
                 }});

    // KEYS ----------------------------------------------------------------------------------------------------
    d.push_back({"Keys", "Tape Piano", "The reel-to-reel tape piano, a little room. Honest piano for sketches.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/Reel to Reel Tape Piano Stable.sfz");
                     g.env(1, 1.0f, 3000.0f, 1.0f, 400.0f);
                     reverb(g, ReverbRoom, 0.18f);
                 }});
    d.push_back({"Keys", "FM Tine Piano", "Classic FM electric piano: a 1:1 body and a bright 14:1 tine that fades fast. Velocity brings the bark.",
                 [](G& g) {
                     g.fm(1, 0,
                          {{0, 1.0f, 1.0f, 2500.0f, 0.0f, 600.0f}, {1, 1.0f, 0.45f, 1200.0f, 0.15f, 500.0f, 0.0f, 0.0f, 0.7f},
                           {2, 1.0f, 0.6f, 1800.0f, 0.0f, 500.0f, 0.0f, 4.0f}, {3, 14.0f, 0.25f, 180.0f, 0.0f, 200.0f, 0.0f, 0.0f, 0.8f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{2.0f, 6.0f, 0.6f}}, {{2.0f, 3.0f, 1.0f}}});
                     g.env(1, 1.0f, 3000.0f, 1.0f, 450.0f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.6f, {0.35f, 0.25f, 1.0f, 0.0f});
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbPlate, 0.15f);
                 }});
    d.push_back({"Keys", "Funk Clav", "Clavinet multisample through an envelope-snapped bandpass and a phaser. Play it short and on the beat.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/clavinet.sfz");
                     g.env(1, 1.0f, 800.0f, 0.6f, 80.0f);
                     g.env(2, 0.5f, 180.0f, 0.0f, 80.0f);
                     subtractive(g, "SM BP", 900.0f, 0.4f, 0.3f);
                     g.fx(kMain, FxPhaser, 1, 0.4f, {0.35f, 0.6f, 0.4f, 0.5f});
                 }});
    d.push_back({"Keys", "Drawbar Organ", "Sine drawbars at 16', 8', 5 1/3', 4' and 2', a key click and a rotary-ish tremolo + chorus.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.sset(1, 0, "octave", -1.0f);
                     g.sset(1, 0, "level", 0.7f);
                     g.basic(1, 1, "Sine");
                     g.basic(1, 2, "Sine");
                     g.sset(1, 2, "semitones", 7.0f);
                     g.sset(1, 2, "level", 0.6f);
                     g.basic(1, 3, "Sine");
                     g.sset(1, 3, "octave", 1.0f);
                     g.sset(1, 3, "level", 0.6f);
                     g.basic(1, 4, "Sine");
                     g.sset(1, 4, "octave", 2.0f);
                     g.sset(1, 4, "level", 0.4f);
                     g.noise(2, 0, "White", 0.9f);
                     g.oscLevel(2, 0.08f);
                     g.set(params::oscAmpEnvId(2), "Env 3");
                     g.env(3, 0.0f, 8.0f, 0.0f, 8.0f);
                     g.env(1, 3.0f, 100.0f, 1.0f, 60.0f);
                     g.dist(kVoice, 0, "Soft", 6.0f, 0.0f, -3.0f, 0.5f);
                     g.fx(kMain, FxChorus, ChorusI_II, 0.4f, {1.0f});
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.5f, {0.6f, 0.2f, 1.0f, 0.0f});
                     reverb(g, ReverbSpring, 0.15f);
                 }});
    d.push_back({"Keys", "Broken Music Box", "A music box that fell down the stairs: bit-crushed, wobbling in pitch, smeared through tape echoes and a ringing resonator.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/MusicBox.sfz");
                     g.env(1, 1.0f, 3000.0f, 1.0f, 900.0f);
                     g.lfo(1, "Smooth Random", 1.5f);
                     g.mod("LFO 1", params::oscId(1, "fine"), 0.12f, true);
                     g.mod("Random", params::oscId(1, "fine"), 0.1f, true);
                     g.dist(kVoice, 0, "Crush", 8.0f, 0.6f, -3.0f, 0.5f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 2.0f}, {"rs_tune", 12.0f}, {"rs_decay", 900.0f}, {"rs_bright", 0.6f}, {"mix", 0.3f}});
                     g.fx(kMain, FxDelay, DelayTape, 0.4f, {0.55f, 0.55f, 0.35f, fxmap::divisionValue(8), 0.4f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 72;
                 }});

    // PLUCKS --------------------------------------------------------------------------------------------------
    d.push_back({"Plucks", "Simple Pluck", "Saw through a lowpass that closes in a quarter second. Every track needs one.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Curtis 3340");
                     g.unison(1, 0, 2, 6.0f, 0.5f);
                     g.env(1, 1.0f, 500.0f, 0.0f, 300.0f);
                     g.env(2, 0.5f, 250.0f, 0.0f, 250.0f);
                     subtractive(g, "LP 24", 350.0f, 0.2f, 0.45f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     reverb(g, ReverbPlate, 0.15f);
                     g.testNote = 64;
                 }});
    d.push_back({"Plucks", "Kalimba", "A sine tick and a noise burst exciting a bar resonator: wooden thumb piano tones.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.noise(2, 0, "White", 0.7f);
                     g.oscLevel(2, 0.6f);
                     g.set(params::oscAmpEnvId(2), "Env 3");
                     g.env(1, 0.5f, 900.0f, 0.0f, 700.0f);
                     g.env(3, 0.0f, 15.0f, 0.0f, 15.0f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 2.0f}, {"rs_tune", 0.0f}, {"rs_decay", 700.0f}, {"rs_bright", 0.35f}, {"mix", 0.75f}});
                     g.filter(kVoice, 0, "LP 12", 4000.0f, 0.0f, 0.0f, 0.5f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 67;
                 }});
    d.push_back({"Plucks", "Harp Sparkle", "Triangle and a soft octave pulse, quick decay, ping-pong echoes on dotted eighths.",
                 [](G& g) {
                     g.basic(1, 0, "Triangle");
                     g.basic(1, 1, "Pulse");
                     g.sset(1, 1, "octave", 1.0f);
                     g.sset(1, 1, "width", 0.25f);
                     g.sset(1, 1, "level", 0.3f);
                     g.env(1, 1.0f, 1200.0f, 0.0f, 900.0f);
                     g.env(2, 0.5f, 400.0f, 0.1f, 400.0f);
                     subtractive(g, "LP 12", 2000.0f, 0.1f, 0.3f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.3f, {0.5f, 0.45f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 72;
                 }});
    d.push_back({"Plucks", "Rubber Band", "A pulse whose pitch drops from above on every note (Env 3), with a resonant snap. Bouncy and silly.",
                 [](G& g) {
                     g.basic(1, 0, "Pulse", "Mini D");
                     g.sset(1, 0, "width", 0.3f);
                     g.env(1, 1.0f, 450.0f, 0.0f, 200.0f);
                     g.env(2, 0.5f, 200.0f, 0.0f, 150.0f);
                     g.env(3, 0.0f, 90.0f, 0.0f, 90.0f);
                     g.mod("Env 3", params::oscPitchId(1), 0.12f);
                     subtractive(g, "MG LP 24", 500.0f, 0.55f, 0.35f);
                     delay(g, DelayStereo, 0.15f, 0.25f, 3.0f);
                     g.testNote = 60;
                 }});
    d.push_back({"Plucks", "Glitch Koto", "Metallic noise striking a harmonic resonator whose tuning is re-rolled on every note, then a disperser chirp. Unpredictable strings.",
                 [](G& g) {
                     g.noise(1, 0, "Metallic", 0.6f);
                     g.basic(1, 1, "Saw");
                     g.sset(1, 1, "level", 0.25f);
                     g.env(1, 0.5f, 1400.0f, 0.0f, 900.0f);
                     g.env(3, 0.0f, 25.0f, 0.0f, 25.0f);
                     const int rs = g.insert(kVoice, 0, "Resonator", {{"rs_mode", 0.0f}, {"rs_decay", 1200.0f}, {"rs_bright", 0.7f}, {"mix", 0.9f}});
                     g.mod("Random", G::fxDest(kVoice, rs, "rs_tune"), 0.25f, true);
                     g.fx(kMain, FxDisperser, 0, 0.35f, {0.85f, 0.2f, 0.5f, 0.0f});
                     delay(g, DelayPingPong, 0.25f, 0.4f, 4.0f);
                     g.testNote = 62;
                 }});

    // BELLS ---------------------------------------------------------------------------------------------------
    d.push_back({"Bells", "Glockenspiel", "The glockenspiel multisample with a plate. Bright and clean.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/Glockenspiel.sfz");
                     g.env(1, 0.5f, 3000.0f, 1.0f, 1500.0f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 79;
                 }});
    d.push_back({"Bells", "FM Bell", "Inharmonic 3.5:1 FM with a long modulator decay: the bell everyone reaches for.",
                 [](G& g) {
                     g.fm(1, 0, {{0, 1.0f, 1.0f, 4000.0f, 0.0f, 3000.0f}, {1, 3.5f, 0.5f, 2500.0f, 0.0f, 2000.0f, 0.0f, 0.0f, 0.5f},
                                 {2, 2.0f, 0.4f, 3000.0f, 0.0f, 2500.0f, 0.0f, 3.0f}, {3, 7.07f, 0.3f, 800.0f, 0.0f, 800.0f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{2.0f, 6.0f, 0.5f}}, {{2.0f, 3.0f, 1.0f}}});
                     g.env(1, 0.5f, 4000.0f, 1.0f, 2500.0f);
                     reverb(g, ReverbVintageHall, 0.3f, 0.5f);
                     g.testNote = 72;
                 }});
    d.push_back({"Bells", "Tower Bells", "Tubular bells in a large hall; slowly beating detune makes them breathe.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/TubularBell.sfz");
                     g.multisample(1, 1, "Bells/ChurchBell.sfz");
                     g.sset(1, 1, "level", 0.4f);
                     g.sset(1, 1, "octave", -1.0f);
                     g.env(1, 0.5f, 6000.0f, 1.0f, 4000.0f);
                     g.lfo(1, "Sine", 0.3f);
                     g.mod("LFO 1", params::oscId(1, "fine"), 0.03f, true);
                     reverb(g, ReverbVintageHall, 0.35f, 0.7f);
                     g.testNote = 67;
                 }});
    d.push_back({"Bells", "Gong Resonance", "Metallic noise into a bell resonator and a dual notch, swelling and ringing like a struck gong.",
                 [](G& g) {
                     g.noise(1, 0, "Metallic", 0.4f);
                     g.basic(1, 1, "Sine");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.3f);
                     g.env(1, 2.0f, 5000.0f, 0.0f, 4000.0f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 3.0f}, {"rs_decay", 4000.0f}, {"rs_bright", 0.4f}, {"mix", 0.95f}});
                     g.filter(kVoice, 0, "Dual Notch", 1200.0f, 0.3f);
                     g.fx(kMain, FxCosmos, 0, 0.35f, {0.35f, 0.2f, 0.0f, 0.3f, 0.7f});
                     g.testNote = 48;
                 }});
    d.push_back({"Bells", "Shimmer Shift", "String bells through a frequency shifter that walks upwards, into a ten-second Cosmos. Bells from another dimension.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/StringBells.sfz");
                     g.env(1, 1.0f, 4000.0f, 0.7f, 3000.0f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 2.0f}, {"ring_track", 1.0f}, {"ring_hz", 6.0f}, {"mix", 0.45f}});
                     g.lfo(1, "Triangle", 0.07f);
                     g.mod("LFO 1", G::fxDest(kVoice, ring, "ring_hz"), 0.3f, true);
                     g.mod("Mod Wheel", G::fxDest(kVoice, ring, "mix"), 0.5f);
                     g.fx(kMain, FxCosmos, 0, 0.55f, {0.6f, 0.6f, 0.2f, 0.6f, 0.9f});
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});

    // STRINGS -------------------------------------------------------------------------------------------------
    d.push_back({"Strings", "String Machine", "The Solina ensemble with the BBD chorus on I+II. Seventies disco and new wave strings.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/Solina.sfz");
                     g.env(1, 120.0f, 800.0f, 1.0f, 700.0f);
                     subtractive(g, "LP 12", 6000.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI_II, 0.5f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Strings", "Orchestral Section", "Orchestral strings with a slow-ish bow; the wheel opens the tone, velocity the attack.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/Orchestral.sfz");
                     g.env(1, 180.0f, 1000.0f, 1.0f, 900.0f);
                     g.mod("Velocity", params::envId(1, "attack"), -0.15f);
                     subtractive(g, "LP 12", 3500.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.3f, 0.55f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Strings", "Saw Ensemble", "Seven detuned saws, a slow filter swell and delayed vibrato. Classic synth strings.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "OB SEM");
                     g.unison(1, 0, 7, 16.0f, 1.0f, "Super");
                     g.env(1, 400.0f, 1000.0f, 0.9f, 1200.0f);
                     g.env(2, 700.0f, 1500.0f, 0.6f, 1200.0f);
                     subtractive(g, "JP-8 LP 12", 1800.0f, 0.1f, 0.15f);
                     vibratoWheel(g, 1, 0.08f);
                     chorus(g, ChorusII, 0.35f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Strings", "Bowed Metal", "Bowed metal multisample with a slow flanger and a resonator tuned an octave down. Dark sound-design strings.",
                 [](G& g) {
                     g.multisample(1, 0, "Pads/BowedMetal.sfz");
                     g.multisample(1, 1, "Strings/SlowStrings1.sfz");
                     g.sset(1, 1, "level", 0.5f);
                     g.env(1, 600.0f, 1500.0f, 0.9f, 2000.0f);
                     g.insert(kVoice, 0, "Flanger", {{"fl_rate", 0.08f}, {"fl_depth", 0.7f}, {"fl_feedback", 0.5f}, {"mix", 0.5f}});
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 1.0f}, {"rs_tune", -12.0f}, {"rs_decay", 1500.0f}, {"mix", 0.25f}});
                     reverb(g, ReverbVintageHall, 0.35f, 0.65f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Tension Cluster", "Every note becomes a minor cluster spread over sixteen voices whose detune breathes, into a disperser. Horror-score strings.",
                 [](G& g) {
                     g.basic(1, 0, "Saw");
                     g.unison(1, 0, 12, 40.0f, 1.0f, "Random");
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack", 3.0f);
                     g.sset(1, 0, "stack_interval", "Minor");
                     g.sset(1, 0, "stack_direction", "Centered");
                     g.sset(1, 0, "stack_assign", "Scatter");
                     g.env(1, 1500.0f, 2000.0f, 0.9f, 2500.0f);
                     g.lfo(1, "Smooth Random", 0.3f);
                     g.mod("LFO 1", params::slotId(1, 0, "detune"), 0.4f, true);
                     const int f = subtractive(g, "SM LP", 1400.0f, 0.3f, 0.0f);
                     g.lfo(3, "Sine", 0.05f);
                     g.mod("LFO 3", G::fxDest(kVoice, f, "cutoff"), 0.2f, true);
                     g.fx(kMain, FxDisperser, 0, 0.3f, {0.9f, 0.3f, 0.6f, 0.0f});
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});

    // BRASS ---------------------------------------------------------------------------------------------------
    d.push_back({"Brass", "Synth Brass", "Two saws a few cents apart, the filter envelope does the 'bwah'. The eighties stab.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Curtis 3340");
                     g.unison(1, 0, 2, 8.0f, 0.6f);
                     g.env(1, 30.0f, 500.0f, 0.8f, 250.0f);
                     g.env(2, 60.0f, 600.0f, 0.4f, 300.0f);
                     subtractive(g, "JP-8 LP 24", 700.0f, 0.15f, 0.35f);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbPlate, 0.15f);
                 }});
    d.push_back({"Brass", "Brass Ensemble", "The brass multisample, a breathy attack from velocity and a hall.",
                 [](G& g) {
                     g.multisample(1, 0, "Wind/SomeBrass.sfz");
                     g.env(1, 25.0f, 800.0f, 1.0f, 400.0f);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.25f);
                 }});
    d.push_back({"Brass", "Fifth Stab", "Square and saw stacked a fifth apart, punchy envelope, a little drive. Hit it on the off-beat.",
                 [](G& g) {
                     g.basic(1, 0, "Saw");
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack", 2.0f);
                     g.sset(1, 0, "stack_interval", "Oct + 5th");
                     g.basic(1, 1, "Pulse");
                     g.sset(1, 1, "semitones", 7.0f);
                     g.sset(1, 1, "level", 0.5f);
                     g.env(1, 2.0f, 350.0f, 0.0f, 250.0f);
                     g.env(2, 1.0f, 250.0f, 0.0f, 200.0f);
                     subtractive(g, "MG LP 24", 900.0f, 0.2f, 0.4f, 0.3f);
                     reverb(g, ReverbRoom, 0.25f);
                 }});
    d.push_back({"Brass", "Talking Horn", "Saw into a formant filter that opens 'ooh-aah' with each note, wheel for wah-wah vibrato. A horn with a mouth.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "SSM 2030");
                     g.unison(1, 0, 2, 6.0f, 0.4f);
                     g.env(1, 40.0f, 500.0f, 0.85f, 250.0f);
                     g.env(2, 120.0f, 700.0f, 0.3f, 300.0f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.0f}, {"fm_sharp", 0.7f}, {"mix", 0.9f}});
                     g.mod("Env 2", G::fxDest(kVoice, fm, "fm_vowel"), 0.6f);
                     g.lfo(1, "Sine", 4.5f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, fm, "fm_vowel"), 0.2f);
                     g.mod("LFO 1", G::fxDest(kVoice, fm, "fm_shift"), 0.1f, true);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 60.0f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 62;
                 }});
    d.push_back({"Brass", "Overdrive Fanfare", "Major-chord stacked saws per key, overdriven hard, flanged and gated by the Mod Seq into a stuttering fanfare.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Mini D");
                     g.unison(1, 0, 6, 20.0f, 1.0f);
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack", 3.0f);
                     g.sset(1, 0, "stack_interval", "Major");
                     g.env(1, 5.0f, 600.0f, 0.9f, 400.0f);
                     g.dist(kVoice, 0, "Asym", 20.0f, 0.3f, -12.0f);
                     subtractive(g, "JP-6 LP", 2500.0f, 0.3f, 0.0f);
                     g.insert(kVoice, 0, "Flanger", {{"fl_rate", 0.25f}, {"fl_depth", 0.8f}, {"fl_feedback", 0.6f}, {"mix", 0.5f}});
                     g.modSteps(1, {1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f});
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.mod("Mod Seq 1", params::slotId(1, 0, "level"), -0.8f);
                     reverb(g, ReverbVintageHall, 0.25f);
                 }});

    // ARPS ----------------------------------------------------------------------------------------------------
    d.push_back({"Arps", "Classic Up", "Hold a chord: an up arpeggio over two octaves in sixteenths, a plucky saw. Plays at the host tempo.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Juno DCO");
                     g.env(1, 1.0f, 220.0f, 0.0f, 120.0f);
                     g.env(2, 0.5f, 160.0f, 0.0f, 100.0f);
                     subtractive(g, "JN LP", 600.0f, 0.3f, 0.35f);
                     g.set(params::arpSeqId(1, "arp"), "Up");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Pulse Sequence", "A one-finger sequence (root, octave, fifth, ...) on a resonant pulse; the wheel opens it up.",
                 [](G& g) {
                     g.basic(1, 0, "Pulse", "SSM 2030");
                     g.sset(1, 0, "width", 0.3f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 180.0f, 0.0f, 100.0f);
                     g.env(2, 0.5f, 140.0f, 0.0f, 90.0f);
                     subtractive(g, "MG LP 24", 450.0f, 0.55f, 0.35f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0, 12, 7, 0, 12, 10, 0, 7, 0, 12, 7, 15, 0, 12, 10, 7});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayStereo, 0.18f, 0.3f, 8.0f);
                     g.testNote = 48;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Chip Runner", "SID-style pulse with the chip's own fast arpeggio and a ring-modulated triangle. Eight-bit energy.",
                 [](G& g) {
                     g.slot(1, 0, "SID");
                     g.sset(1, 0, "vco64_wave", "Pulse");
                     g.sset(1, 0, "vco64_arp", "Up");
                     g.slot(1, 1, "SID");
                     g.sset(1, 1, "vco64_wave", "Triangle");
                     g.sset(1, 1, "vco64_ring", "on");
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.5f);
                     g.env(1, 1.0f, 400.0f, 0.6f, 150.0f);
                     g.filter(kVoice, 0, "6581 LP", 3000.0f, 0.4f);
                     delay(g, DelayPingPong, 0.15f, 0.3f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Glass Scatter", "Random-order arpeggio over three octaves on a glassy FM bell, with a chance of skipped steps and long echoes.",
                 [](G& g) {
                     g.fm(1, 0, {{0, 1.0f, 1.0f, 700.0f, 0.0f, 600.0f}, {1, 4.0f, 0.35f, 300.0f, 0.0f, 300.0f, 0.0f, 0.0f, 0.5f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.env(1, 0.5f, 600.0f, 0.0f, 500.0f);
                     g.set(params::arpSeqId(1, "arp"), "Random");
                     g.set(params::arpSeqId(1, "octaves"), 3.0f);
                     g.set(params::arpSeqId(1, "chance"), 0.8f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.35f, {0.5f, 0.5f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 72;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Broken Machine", "A 13-step sequence with rests and wild leaps against sixteenths, sample-and-hold filter, bit crush and a ring mod. Polyrhythmic malfunction.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "Mini D");
                     g.basic(1, 1, "Pulse");
                     g.sset(1, 1, "semitones", 7.0f);
                     g.sset(1, 1, "octave", -1.0f);
                     g.sset(1, 1, "level", 0.4f);
                     g.env(1, 0.5f, 140.0f, 0.0f, 80.0f);
                     g.env(2, 0.5f, 100.0f, 0.0f, 60.0f);
                     const int f = subtractive(g, "SM BP", 900.0f, 0.6f, 0.3f);
                     g.lfo(1, "S&H", 8.0f, "1/16");
                     g.mod("LFO 1", G::fxDest(kVoice, f, "cutoff"), 0.3f, true);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.set(params::arpSeqId(1, "chance"), 0.85f);
                     g.arpSteps(1, {0, R, 12, -12, 7, R, 19, 0, R, -5, 24, 3, R});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     g.insert(kVoice, 0, "Ring", {{"ring_mode", 1.0f}, {"ring_ratio", 2.5f}, {"mix", 0.4f}});
                     g.dist(kVoice, 0, "Crush", 12.0f, 0.5f, -8.0f, 0.6f);
                     g.fx(kMain, FxDelay, DelayTape, 0.25f, {0.5f, 0.45f, 0.4f, fxmap::divisionValue(5), 0.3f});
                     g.testNote = 55;
                     g.testSeconds = 2.0f;
                 }});

    // FX ------------------------------------------------------------------------------------------------------
    d.push_back({"FX", "Wind Machine", "Pink noise through a resonant bandpass swept by slow random LFOs. The key sets the whistle's pitch.",
                 [](G& g) {
                     g.noise(1, 0, "Pink", 0.5f);
                     g.env(1, 800.0f, 1000.0f, 1.0f, 1500.0f);
                     const int f = g.filter(kVoice, 0, "BP 12", 800.0f, 0.75f, 0.0f, 1.0f);
                     g.lfo(1, "Smooth Random", 0.25f);
                     g.mod("LFO 1", G::fxDest(kVoice, f, "cutoff"), 0.2f, true);
                     g.mod("Mod Wheel", G::fxDest(kVoice, f, "res"), 0.2f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Riser", "White noise and a super-saw that sweep up over four seconds of held note. Builds and drops.",
                 [](G& g) {
                     g.noise(1, 0, "White", 0.7f);
                     g.sset(1, 0, "level", 0.6f);
                     g.basic(1, 1, "Saw");
                     g.unison(1, 1, 7, 30.0f, 1.0f, "Super");
                     g.sset(1, 1, "level", 0.5f);
                     g.env(1, 2000.0f, 1000.0f, 1.0f, 800.0f);
                     g.env(3, 4000.0f, 1000.0f, 1.0f, 800.0f);
                     g.mod("Env 3", params::oscPitchId(1), 0.5f);
                     const int f = g.filter(kVoice, 0, "LP 12", 300.0f, 0.3f);
                     g.mod("Env 3", G::fxDest(kVoice, f, "cutoff"), 0.6f);
                     g.fx(kMain, FxFlanger, FlangerPositive, 0.4f, {0.3f, 0.7f, 0.6f, 0.5f});
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"FX", "Laser Zap", "A square whose pitch dives four octaves in a tenth of a second. Pew.",
                 [](G& g) {
                     g.basic(1, 0, "Pulse");
                     g.basic(1, 1, "Saw");
                     g.sset(1, 1, "semitones", 7.0f);
                     g.sset(1, 1, "level", 0.4f);
                     g.set(params::oscId(1, "octave"), 2.0f);
                     g.env(1, 0.5f, 250.0f, 0.0f, 150.0f);
                     g.env(3, 0.0f, 110.0f, 0.0f, 110.0f);
                     g.mod("Env 3", params::oscPitchId(1), 0.9f);
                     g.mod("Velocity", params::envId(3, "decay"), 0.2f);
                     delay(g, DelayPingPong, 0.3f, 0.45f, 3.0f);
                     g.testNote = 60;
                 }});
    d.push_back({"FX", "Alien Radio", "Radio static and a data stream through a fixed-frequency ring mod and a sample-and-hold comb. Transmissions from somewhere else.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/RadioStatic.sfz");
                     g.multisample(1, 1, "Fx/DataStream.sfz");
                     g.sset(1, 1, "level", 0.6f);
                     g.env(1, 50.0f, 1000.0f, 1.0f, 1000.0f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 0.0f}, {"ring_track", 1.0f}, {"ring_hz", 300.0f}, {"mix", 0.6f}});
                     g.lfo(1, "S&H", 5.0f, "1/8");
                     g.mod("LFO 1", G::fxDest(kVoice, ring, "ring_hz"), 0.35f, true);
                     const int comb = g.filter(kVoice, 0, "Comb +", 600.0f, 0.7f, 0.0f, 1.0f);
                     g.lfo(3, "S&H", 3.0f, "1/4");
                     g.mod("LFO 3", G::fxDest(kVoice, comb, "cutoff"), 0.3f, true);
                     g.fx(kMain, FxDelay, DelayTape, 0.3f, {0.5f, 0.5f, 0.3f, fxmap::divisionValue(8), 0.5f});
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Event Horizon", "Space drone and a sub drop folding into a disperser, a ring shift sliding down and a vast Cosmos. Hold one low key and wait.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/SpaceDrone.sfz");
                     g.multisample(1, 1, "Fx/SubDrop.sfz");
                     g.sset(1, 1, "level", 0.5f);
                     g.basic(1, 2, "Sine");
                     g.sset(1, 2, "octave", -2.0f);
                     g.sset(1, 2, "level", 0.3f);
                     g.env(1, 2500.0f, 3000.0f, 1.0f, 5000.0f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 3.0f}, {"ring_track", 1.0f}, {"ring_hz", 3.0f}, {"mix", 0.4f}});
                     g.env(3, 6000.0f, 1000.0f, 1.0f, 3000.0f);
                     g.mod("Env 3", G::fxDest(kVoice, ring, "ring_hz"), 0.3f);
                     g.dist(kVoice, 0, "Fold", 9.0f, 0.0f, -6.0f, 0.4f);
                     g.fx(kMain, FxDisperser, 0, 0.4f, {0.95f, 0.4f, 0.7f, 0.0f});
                     g.fx(kMain, FxCosmos, 0, 0.6f, {0.8f, 0.7f, 0.3f, 0.6f, 0.6f});
                     g.testNote = 36;
                     g.testSeconds = 3.0f;
                 }});

    // MULTI-OSCILLATOR LAYERS ----------------------------------------------------------------------------------
    // Two (or more) oscillators per patch, mixing every slot type.
    using moder::FmChipModel;

    d.push_back({"Bass", "Plucked Sub", "Osc 1: a physical plucked string; Osc 2: a pure sine sub an octave down. Woody attack, solid floor. Wheel: brighter string.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.45f, 0.55f, 0.15f, 0.1f, 0.7f);
                     g.basic(2, 0, "Sine");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 900.0f, 0.5f, 150.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_tone"), 0.35f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.3f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Arcade Duo Bass", "Osc 1: a 4-op arcade FM chip bass; Osc 2: a SID pulse an octave down underneath. Two consoles in one cabinet.",
                 [](G& g) {
                     g.chipFm(1, 0, FmChipModel::Arcade4, {{0, 1, 0, 31, 6, 4, 2, 8}, {1, 1, 28, 31, 12, 8, 0, 8}, {2, 2, 40, 31, 14, 10, 0, 8}},
                              {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{1.0f, 2.0f, 0.6f}}}, 0.3f);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Pulse");
                     g.sset(2, 0, "width", 0.3f);
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.45f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 600.0f, 0.7f, 100.0f);
                     g.env(2, 0.5f, 200.0f, 0.0f, 100.0f);
                     subtractive(g, "6581 LP", 900.0f, 0.35f, 0.3f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Gnarl 808", "Osc 1: the Gnarl growl wavetable swept by Env 2; Osc 2: the deep 808 multisample with a noise click. Trap growl over a boom.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Growl/Gnarl.wav", 0.1f);
                     g.unison(1, 0, 2, 10.0f, 0.4f);
                     g.multisample(2, 0, "Bass/Deep808.sfz");
                     g.noise(2, 1, "White", 0.8f);
                     g.sset(2, 1, "level", 0.15f);
                     g.oscLevel(1, 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 1500.0f, 0.8f, 200.0f);
                     g.env(2, 1.0f, 500.0f, 0.1f, 200.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.dist(kVoice, 0, "Soft", 8.0f, 0.2f, -4.0f, 0.6f);
                     g.filter(kVoice, 0, "LP 12", 3500.0f, 0.1f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 60.0f);
                     g.testNote = 36;
                 }});

    d.push_back({"Leads", "Twin Engine", "Osc 1: a detuned analog saw stack; Osc 2: a single-cycle saw an octave up, a few cents sharp. Two engines, one voice.",
                 [](G& g) {
                     g.basic(1, 0, "Saw", "OB SEM");
                     g.unison(1, 0, 3, 10.0f, 0.5f);
                     g.waveform(2, 0, "Moder/Cycles/Saw.wav");
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.set(params::oscId(2, "fine"), 6.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 3.0f, 400.0f, 0.85f, 250.0f);
                     g.env(2, 2.0f, 600.0f, 0.4f, 300.0f);
                     subtractive(g, "JP-8 LP 24", 2000.0f, 0.2f, 0.25f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 70.0f);
                     vibratoWheel(g);
                     delay(g, DelayPingPong, 0.2f, 0.35f);
                     reverb(g, ReverbPlate, 0.15f);
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "Spectral Singer", "Osc 1: a sung 'aah' resynthesised spectrally and looped; Osc 2: a soft pulse giving it a pitch spine. A lead that sings.",
                 [](G& g) {
                     g.spectral(1, 0, "Multisamples/Voice/FemaleShortAah.sfz", {{"play", 0.0f}, {"speed", 0.5f}, {"diffuse", 0.2f}});
                     g.basic(2, 0, "Pulse", "SSM 2030");
                     g.sset(2, 0, "width", 0.35f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 30.0f, 500.0f, 0.9f, 350.0f);
                     subtractive(g, "LP 12", 3500.0f, 0.1f, 0.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 80.0f);
                     vibratoWheel(g, 1, 0.15f);
                     vibratoWheel(g, 2, 0.15f);
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 69;
                 }});
    d.push_back({"Leads", "Sculpted FM", "Osc 1: a sculpted custom wave morphing from hollow to bright; Osc 2: a two-operator FM edge. The wheel scans the sculpture.",
                 [](G& g) {
                     g.custom(1, 0, {{1.0f, 0.0f, 0.33f, 0.0f, 0.2f, 0.0f, 0.14f}, {1.0f, 0.5f, 0.33f, 0.25f, 0.2f, 0.16f, 0.14f, 0.12f, 0.1f}});
                     g.fm(2, 0, {{0, 2.0f, 1.0f, 600.0f, 0.6f, 300.0f}, {1, 3.0f, 0.4f, 400.0f, 0.2f, 300.0f, 0.0f, 0.0f, 0.5f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}}, 1.0f, 0.1f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 5.0f, 500.0f, 0.85f, 250.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 1.0f);
                     g.mod("Velocity", params::slotId(2, 0, "fm_amount"), 0.3f);
                     subtractive(g, "SM LP", 4000.0f, 0.15f, 0.0f);
                     g.set(params::voiceMode, "Legato");
                     delay(g, DelayStereo, 0.18f, 0.3f);
                     g.testNote = 72;
                 }});

    d.push_back({"Pads", "Vowel Grains", "Osc 1: the Vowels wavetable drifting between mouths; Osc 2: a granular cloud of the Aurora pad. Talking weather.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Synthesis/Vowels.wav", 0.3f);
                     g.unison(1, 0, 4, 12.0f, 1.0f);
                     g.granular(2, 0, "Multisamples/Pads/Aurora.sfz",
                                {{"speed", 0.3f}, {"size", 180.0f}, {"density", 12.0f}, {"spray", 0.3f}, {"pan_rand", 1.0f}, {"pitch_rand", 0.3f}});
                     g.oscLevel(2, 0.7f);
                     g.env(1, 1000.0f, 1500.0f, 0.9f, 2500.0f);
                     g.lfo(1, "Smooth Random", 0.15f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.4f, true);
                     subtractive(g, "LP 12", 3500.0f, 0.1f, 0.0f);
                     chorus(g, ChorusII, 0.3f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.65f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Frozen Choir", "Osc 1: the vowel choir frozen and smeared spectrally; Osc 2: two Juno saws for warmth. A choir held in ice.",
                 [](G& g) {
                     g.spectral(1, 0, "Multisamples/Pads/VowelChoir.sfz", {{"play", 0.0f}, {"speed", 0.25f}, {"diffuse", 0.4f}, {"stereo", 0.9f}},
                                {{"Smear", 0.0f, 1.0f, 0.0f, 1.0f, 0.7f, 0.5f}});
                     g.basic(2, 0, "Saw", "Juno DCO");
                     g.unison(2, 0, 2, 12.0f, 0.8f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 1200.0f, 2000.0f, 0.9f, 3000.0f);
                     g.env(2, 1500.0f, 2000.0f, 0.5f, 2500.0f);
                     subtractive(g, "JN LP", 1800.0f, 0.1f, 0.15f);
                     chorus(g, ChorusI_II, 0.4f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Chain Weaver", "Osc 1: a WaveChain looping through four wavetables with crossfades; Osc 2: pink air and a sine sub. Slowly shifting colours.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Wavetables/Moder/Basic/SineToSaw.wav", "Wavetables/Moder/Synthesis/Choir.wav", "Wavetables/Moder/Basic/SoftSquare.wav",
                                        "Wavetables/Moder/Synthesis/AdditiveBell.wav"},
                                 {{0, 1.5f, 0.0f, 1.0f, 0.8f}, {1, 1.5f, 0.0f, 1.0f, 0.8f}, {2, 1.5f, 0.0f, 0.8f, 0.8f}, {3, 1.5f, 12.0f, 0.6f, 0.8f}});
                     g.unison(1, 0, 3, 12.0f, 1.0f);
                     g.noise(2, 0, "Pink", 0.3f);
                     g.sset(2, 0, "level", 0.12f);
                     g.basic(2, 1, "Sine");
                     g.sset(2, 1, "octave", -1.0f);
                     g.sset(2, 1, "level", 0.3f);
                     g.env(1, 900.0f, 1500.0f, 0.9f, 2500.0f);
                     subtractive(g, "LP 12", 4500.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.6f);
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Keys", "Glass Grand", "Osc 1: the concert grand; Osc 2: a soft FM glass tine an octave up that fades fast. Piano with a halo.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/ConcertGrand.sfz");
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 1800.0f, 0.0f, 800.0f}, {1, 7.0f, 0.3f, 500.0f, 0.0f, 400.0f, 0.0f, 0.0f, 0.6f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 1.0f, 3000.0f, 1.0f, 500.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     chorus(g, ChorusI, 0.2f);
                     reverb(g, ReverbPlate, 0.2f);
                 }});
    d.push_back({"Keys", "Struck Reed", "Osc 1: a physical struck bar on a modal resonator; Osc 2: the reed electric piano. Mallet meets tine.",
                 [](G& g) {
                     g.physical(1, 0, "Strike", "Modal", 0.5f, 0.5f, 0.3f, 0.4f, 0.6f);
                     g.oscLevel(1, 0.5f);
                     g.multisample(2, 0, "Keys/ReedEP.sfz");
                     g.env(1, 1.0f, 2500.0f, 1.0f, 450.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.4f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.4f, {0.35f, 0.25f, 1.0f, 0.0f});
                     reverb(g, ReverbRoom, 0.2f);
                 }});
    d.push_back({"Keys", "Pixel Organ", "Osc 1: a SID triangle with its three voices detuned; Osc 2: a custom drawbar wave. A home organ from a game cartridge.",
                 [](G& g) {
                     g.slot(1, 0, "SID");
                     g.sset(1, 0, "vco64_wave", "Triangle");
                     g.sset(1, 0, "vco64_voices", 3.0f);
                     g.sset(1, 0, "vco64_detune", 0.3f);
                     g.custom(2, 0, {{1.0f, 0.8f, 0.6f, 0.7f, 0.0f, 0.4f, 0.0f, 0.5f}});
                     g.oscLevel(2, 0.6f);
                     g.env(1, 3.0f, 100.0f, 1.0f, 80.0f);
                     g.fx(kMain, FxChorus, ChorusI_II, 0.35f, {1.0f});
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.4f, {0.6f, 0.2f, 1.0f, 0.0f});
                     reverb(g, ReverbSpring, 0.15f);
                 }});

    d.push_back({"Plucks", "Guitar Ghost", "Osc 1: a physically plucked string; Osc 2: an acoustic guitar cycle under a closing filter. A guitar's shadow.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.4f, 0.65f, 0.12f, 0.0f, 0.7f);
                     g.waveform(2, 0, "Moder/Cycles/AcousticGuitar.wav");
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 900.0f, 0.0f, 600.0f);
                     g.env(2, 0.5f, 300.0f, 0.0f, 300.0f);
                     subtractive(g, "LP 12", 900.0f, 0.1f, 0.4f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 64;
                 }});
    d.push_back({"Plucks", "Dust Harp", "Osc 1: the harp one-shot torn into short sprayed grains; Osc 2: a clean triangle pluck. Harp heard through sand.",
                 [](G& g) {
                     g.granular(1, 0, "OneShots/Pitched/Harp.sfz",
                                {{"size", 60.0f}, {"density", 16.0f}, {"spray", 0.15f}, {"pan_rand", 0.8f}, {"reverse", 0.2f}});
                     g.basic(2, 0, "Triangle");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 1000.0f, 0.0f, 900.0f);
                     g.env(2, 0.5f, 400.0f, 0.0f, 400.0f);
                     subtractive(g, "LP 12", 2500.0f, 0.1f, 0.3f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.3f, {0.5f, 0.45f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 72;
                 }});
    d.push_back({"Plucks", "Chain Pluck", "Osc 1: a WaveChain that strikes a kalimba, then a marimba an octave up; Osc 2: a saw pluck. Every note is a little phrase.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Kalimba.sfz", "OneShots/Pitched/Marimba.sfz"},
                                 {{0, 0.15f}, {1, 0.15f, 12.0f, 0.7f}, {0, 0.3f, 7.0f, 0.5f}}, "Once");
                     g.basic(2, 0, "Saw", "Curtis 3340");
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 800.0f, 0.0f, 500.0f);
                     g.env(2, 0.5f, 220.0f, 0.0f, 200.0f);
                     subtractive(g, "LP 24", 600.0f, 0.2f, 0.4f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 67;
                 }});

    d.push_back({"Bells", "Console Chimes", "Osc 1: a 4-op console FM chip chime; Osc 2: the celesta multisample. Chimes from a sixteen-bit cutscene.",
                 [](G& g) {
                     g.chipFm(1, 0, FmChipModel::Console4, {{0, 2, 0, 31, 4, 10, 2, 5}, {1, 7, 30, 31, 8, 12, 2, 6}, {2, 1, 4, 31, 3, 10, 1, 5}, {3, 3, 36, 31, 10, 14, 2, 6}},
                              {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{2.0f, 6.0f, 0.6f}}, {{2.0f, 3.0f, 1.0f}}});
                     g.multisample(2, 0, "Bells/Celesta.sfz");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 0.5f, 4000.0f, 1.0f, 2000.0f);
                     reverb(g, ReverbVintageHall, 0.3f, 0.55f);
                     g.testNote = 72;
                 }});
    d.push_back({"Bells", "Spectral Bowl", "Osc 1: a singing bowl resynthesised with its partials shifted; Osc 2: a physical strike on a modal body. Glass and bronze.",
                 [](G& g) {
                     g.spectral(1, 0, "Multisamples/Bells/SingingBowl.sfz", {{"play", 0.0f}, {"speed", 0.5f}, {"diffuse", 0.1f}},
                                {{"Shift", 0.0f, 1.0f, 0.0f, 1.0f, 0.4f, 0.5f}});
                     g.physical(2, 0, "Strike", "Modal", 0.8f, 0.6f, 0.35f, 0.8f, 0.6f);
                     g.oscLevel(2, 0.6f);
                     g.env(1, 1.0f, 5000.0f, 1.0f, 3500.0f);
                     g.fx(kMain, FxCosmos, 0, 0.35f, {0.5f, 0.4f, 0.1f, 0.4f, 0.7f});
                     g.testNote = 67;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Prism Bells", "Osc 1: the additive bell wavetable, scanned by velocity; Osc 2: a metallic noise strike that dies in milliseconds. Bright, glassy, exact.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Synthesis/AdditiveBell.wav", 0.2f);
                     g.noise(2, 0, "Metallic", 0.7f);
                     g.oscLevel(2, 0.4f);
                     g.set(params::oscAmpEnvId(2), "Env 3");
                     g.env(3, 0.0f, 30.0f, 0.0f, 30.0f);
                     g.env(1, 0.5f, 3500.0f, 0.0f, 2500.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     reverb(g, ReverbPlate, 0.25f);
                     g.testNote = 79;
                 }});

    d.push_back({"Strings", "Bowed Section", "Osc 1: a physically bowed string; Osc 2: the orchestral strings multisample. Bow noise and body over a real section.",
                 [](G& g) {
                     g.physical(1, 0, "Bow", "String", 0.6f, 0.5f, 0.15f, 0.0f, 0.5f);
                     g.oscLevel(1, 0.45f);
                     g.multisample(2, 0, "Strings/Orchestral.sfz");
                     g.env(1, 200.0f, 1000.0f, 1.0f, 900.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_force"), 0.3f);
                     vibratoWheel(g, 1, 0.08f);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.3f, 0.6f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Strings", "Grain Ensemble", "Osc 1: slow strings stretched into a granular cloud; Osc 2: a wide unison saw. Strings that hover.",
                 [](G& g) {
                     g.granular(1, 0, "Multisamples/Strings/SlowStrings1.sfz",
                                {{"speed", 0.25f}, {"size", 220.0f}, {"density", 10.0f}, {"spray", 0.2f}, {"pan_rand", 0.9f}});
                     g.basic(2, 0, "Saw", "OB SEM");
                     g.unison(2, 0, 5, 14.0f, 1.0f, "Super");
                     g.oscLevel(2, 0.35f);
                     g.env(1, 500.0f, 1200.0f, 0.9f, 1500.0f);
                     g.env(2, 700.0f, 1500.0f, 0.6f, 1500.0f);
                     subtractive(g, "JP-8 LP 12", 2200.0f, 0.1f, 0.15f);
                     chorus(g, ChorusII, 0.3f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Strings", "Spectral Cello", "Osc 1: a single-cycle cello; Osc 2: the Solina ensemble resynthesised and smeared. Solo voice in a ghost machine.",
                 [](G& g) {
                     g.waveform(1, 0, "Moder/Cycles/Cello.wav");
                     g.spectral(2, 0, "Multisamples/Strings/Solina.sfz", {{"play", 0.0f}, {"diffuse", 0.3f}, {"stereo", 0.8f}},
                                {{"Smear", 0.0f, 1.0f, 0.0f, 1.0f, 0.5f, 0.3f}});
                     g.oscLevel(2, 0.6f);
                     g.env(1, 150.0f, 1000.0f, 0.95f, 900.0f);
                     vibratoWheel(g, 1, 0.1f);
                     subtractive(g, "LP 12", 3000.0f, 0.1f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 55;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Brass", "Blown Horn", "Osc 1: a physically blown tube; Osc 2: a filtered saw for the brass edge. Breath on the outside, buzz inside.",
                 [](G& g) {
                     g.physical(1, 0, "Blow", "Tube", 0.6f, 0.55f, 0.2f, 0.2f, 0.6f);
                     g.basic(2, 0, "Saw", "Curtis 3340");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 40.0f, 500.0f, 0.85f, 250.0f);
                     g.env(2, 60.0f, 600.0f, 0.4f, 300.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.3f);
                     subtractive(g, "JP-8 LP 24", 900.0f, 0.15f, 0.35f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 40.0f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 62;
                 }});
    d.push_back({"Brass", "Chip Fanfare", "Osc 1: a SID saw with three detuned voices; Osc 2: a PC FM chip brass. A victory jingle.",
                 [](G& g) {
                     g.slot(1, 0, "SID");
                     g.sset(1, 0, "vco64_wave", "Saw");
                     g.sset(1, 0, "vco64_voices", 3.0f);
                     g.sset(1, 0, "vco64_detune", 0.25f);
                     g.chipFm(2, 0, FmChipModel::Pc, {{0, 1, 0, 12, 4, 3, 0, 6}, {1, 1, 20, 10, 5, 5, 0, 6}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}}, 0.4f);
                     g.oscLevel(2, 0.7f);
                     g.env(1, 15.0f, 500.0f, 0.8f, 250.0f);
                     g.filter(kVoice, 0, "6581 LP", 3500.0f, 0.2f);
                     reverb(g, ReverbRoom, 0.2f);
                 }});
    d.push_back({"Brass", "Brass Morph", "Osc 1: the saw-to-square wavetable opened by Env 2; Osc 2: the brass multisample. Synth and section breathing together.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Basic/SawToSquare.wav", 0.0f);
                     g.unison(1, 0, 2, 8.0f, 0.6f);
                     g.oscLevel(1, 0.6f);
                     g.multisample(2, 0, "Wind/SomeBrass.sfz");
                     g.env(1, 30.0f, 700.0f, 0.9f, 350.0f);
                     g.env(2, 80.0f, 700.0f, 0.3f, 300.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.6f);
                     subtractive(g, "LP 12", 2500.0f, 0.1f, 0.25f);
                     reverb(g, ReverbVintageHall, 0.25f);
                 }});

    d.push_back({"Arps", "Duo Arp", "Osc 1: a resonant pulse; Osc 2: an FM bell a fifth up. Hold a chord: up-down over two octaves in sixteenths.",
                 [](G& g) {
                     g.basic(1, 0, "Pulse", "Juno DCO");
                     g.sset(1, 0, "width", 0.35f);
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 500.0f, 0.0f, 400.0f}, {1, 3.0f, 0.3f, 250.0f, 0.0f, 200.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.set(params::oscId(2, "semi"), 7.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 1.0f, 220.0f, 0.0f, 120.0f);
                     g.env(2, 0.5f, 160.0f, 0.0f, 100.0f);
                     subtractive(g, "JN LP", 700.0f, 0.35f, 0.35f);
                     g.set(params::arpSeqId(1, "arp"), "Up/Down");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Bit Sculpture", "Osc 1: a sculpted custom wave; Osc 2: a SID pulse with ring mod. A one-finger chip sequence; the wheel opens it.",
                 [](G& g) {
                     g.custom(1, 0, {{1.0f, 0.0f, 0.6f, 0.0f, 0.4f, 0.0f, 0.3f, 0.0f, 0.2f}});
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Pulse");
                     g.sset(2, 0, "vco64_ring", "on");
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 180.0f, 0.0f, 100.0f);
                     g.env(2, 0.5f, 140.0f, 0.0f, 90.0f);
                     subtractive(g, "6581 LP", 800.0f, 0.45f, 0.35f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0, 12, 3, 7, 0, 15, 7, 10});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayStereo, 0.18f, 0.3f, 6.0f);
                     g.testNote = 55;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Grain Scatter", "Osc 1: grains of the FM glass keys; Osc 2: a hardsync wavetable. Random arpeggio over three octaves, echoes everywhere.",
                 [](G& g) {
                     g.granular(1, 0, "Multisamples/Keys/FMGlass.sfz", {{"size", 90.0f}, {"density", 10.0f}, {"spray", 0.1f}, {"pan_rand", 0.7f}});
                     g.wavetable(2, 0, "Moder/Basic/HardSync.wav", 0.3f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 500.0f, 0.0f, 400.0f);
                     g.lfo(1, "S&H", 4.0f, "1/16");
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.4f, true);
                     g.set(params::arpSeqId(1, "arp"), "Random");
                     g.set(params::arpSeqId(1, "octaves"), 3.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.filter(kVoice, 0, "LP 12", 5000.0f, 0.1f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.35f, {0.5f, 0.5f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 72;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"FX", "Chain Reaction", "Osc 1: a WaveChain of impacts, metal hits and lasers looping; Osc 2: filtered brown noise. Hold a key, things break.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Impact.sfz", "OneShots/Fixed/MetalHit.sfz", "OneShots/Fixed/Laser.sfz", "OneShots/Fixed/BitGlitch.sfz"},
                                 {{0, 0.4f}, {1, 0.25f, 0.0f, 0.8f}, {2, 0.2f, 0.0f, 0.7f}, {3, 0.15f, 0.0f, 0.7f}, {1, 0.3f, -5.0f, 0.8f}});
                     g.noise(2, 0, "Brown", 0.0f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 1.0f, 1000.0f, 1.0f, 600.0f);
                     g.dist(kVoice, 0, "Crush", 8.0f, 0.4f, -4.0f, 0.4f);
                     g.fx(kMain, FxDelay, DelayTape, 0.3f, {0.5f, 0.5f, 0.4f, fxmap::divisionValue(8), 0.4f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Spectral Storm", "Osc 1: thunder resynthesised and scattered spectrally; Osc 2: a granular rain cloud. Weather from the inside.",
                 [](G& g) {
                     g.spectral(1, 0, "Multisamples/Fx/Thunder.sfz", {{"play", 0.0f}, {"speed", 0.4f}, {"jitter", 0.3f}, {"stereo", 1.0f}},
                                {{"Scatter", 0.0f, 1.0f, 0.0f, 1.0f, 0.6f, 0.3f}});
                     g.granular(2, 0, "Multisamples/Fx/RainLoop.sfz", {{"size", 120.0f}, {"density", 14.0f}, {"spray", 0.6f}, {"pan_rand", 1.0f}});
                     g.oscLevel(2, 0.6f);
                     g.env(1, 800.0f, 1500.0f, 1.0f, 2500.0f);
                     g.fx(kMain, FxCosmos, 0, 0.45f, {0.6f, 0.5f, 0.15f, 0.5f, 0.7f});
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"FX", "Robot Choir", "Osc 1: the vocalised multisample; Osc 2: a feedback FM growl; both through a ring modulator. Machines learning to sing.",
                 [](G& g) {
                     g.multisample(1, 0, "Voice/Vocalized.sfz");
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 2000.0f, 0.8f, 800.0f}, {1, 1.5f, 0.5f, 1500.0f, 0.5f, 800.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{1.0f, 1.0f, 0.5f}}},
                          1.0f, 0.4f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 200.0f, 1000.0f, 1.0f, 1200.0f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 0.0f}, {"ring_ratio", 0.5f}, {"mix", 0.4f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, ring, "mix"), 0.5f);
                     g.lfo(1, "Triangle", 0.2f);
                     g.mod("LFO 1", G::fxDest(kVoice, ring, "ring_ratio"), 0.2f, true);
                     g.fx(kMain, FxChorus, ChorusII, 0.4f, {1.0f});
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 2.5f;
                 }});

    // WAVECHAIN BLENDS: a WaveChain on Osc 1 with other slot types beside it ----------------------------------
    d.push_back({"Bass", "Chain Thump", "Osc 1: a WaveChain that hits a taiko, then an FM bass; Osc 2: a sine sub. A bass with a drum built in.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Taiko.sfz", "OneShots/Pitched/FmBass.sfz"}, {{0, 0.06f, 0.0f, 0.7f}, {1, 0.8f, -12.0f, 1.0f, 0.3f}}, "Once");
                     g.basic(2, 0, "Sine");
                     g.sset(2, 0, "octave", -1.0f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 600.0f, 0.6f, 200.0f);
                     g.env(2, 0.5f, 250.0f, 0.0f, 200.0f);
                     subtractive(g, "MG LP 24", 900.0f, 0.15f, 0.3f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Growl Relay", "Osc 1: a WaveChain ping-ponging between three growl wavetables; Osc 2: a square sub. Talking bass that never settles.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Wavetables/Moder/Growl/Talker.wav", "Wavetables/Moder/Growl/Reese.wav", "Wavetables/Moder/Growl/VowelGrowl.wav"},
                                 {{0, 0.25f, 0.0f, 1.0f, 0.5f}, {1, 0.25f, 0.0f, 1.0f, 0.5f}, {2, 0.25f, 0.0f, 1.0f, 0.5f}}, "Ping-Pong");
                     g.basic(2, 0, "Pulse");
                     g.sset(2, 0, "octave", -1.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 2.0f, 500.0f, 0.9f, 200.0f);
                     g.env(2, 2.0f, 400.0f, 0.4f, 200.0f);
                     subtractive(g, "LP 24", 1200.0f, 0.3f, 0.25f, 0.3f);
                     g.dist(kVoice, 0, "Soft", 4.0f);
                     g.testNote = 36;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Leads", "Reed Relay", "Osc 1: a WaveChain from a reed horn into a looping pipe flute; Osc 2: a pulse an octave down. A lead that breathes in, then sings.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/ReedHorn.sfz", "OneShots/Pitched/PipeFlute.sfz"}, {{0, 0.12f}, {1, 0.6f, 0.0f, 0.9f, 0.4f}});
                     g.p.setChainValue(G::key(1, 0), params::ChLoopStart, 1.0f);
                     g.basic(2, 0, "Pulse", "Curtis 3340");
                     g.sset(2, 0, "octave", -1.0f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 15.0f, 400.0f, 0.9f, 300.0f);
                     subtractive(g, "LP 12", 3500.0f, 0.15f, 0.0f);
                     vibratoWheel(g);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Sync Ladder", "Osc 1: a WaveChain climbing sync and laser wavetables a fifth at a time; Osc 2: a detuned saw. Each held note goes up the stairs.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Wavetables/Moder/Basic/HardSync.wav", "Wavetables/Moder/Growl/LaserSync.wav", "Wavetables/Moder/Basic/SyncSquare.wav"},
                                 {{0, 0.2f}, {1, 0.2f, 7.0f, 0.9f}, {2, 0.2f, 12.0f, 0.8f}, {1, 0.4f, 19.0f, 0.7f, 0.3f}}, "Once");
                     g.basic(2, 0, "Saw");
                     g.unison(2, 0, 2, 15.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 2.0f, 500.0f, 0.8f, 250.0f);
                     subtractive(g, "JP-8 LP 24", 4000.0f, 0.2f, 0.0f);
                     delay(g, DelayPingPong, 0.25f, 0.4f, 6.0f);
                     g.testNote = 64;
                 }});

    d.push_back({"Pads", "Vowel Procession", "Osc 1: a WaveChain looping ah, oo and ee one-shots with long crossfades; Osc 2: a spectral freeze of the vowel choir. Voices passing by.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/ChoirAa.sfz", "OneShots/Pitched/ChoirOo.sfz", "OneShots/Pitched/FormantEe.sfz"},
                                 {{0, 0.9f, 0.0f, 1.0f, 0.9f}, {1, 0.9f, 0.0f, 1.0f, 0.9f}, {2, 0.9f, 0.0f, 0.8f, 0.9f}});
                     g.unison(1, 0, 3, 10.0f, 1.0f);
                     g.spectral(2, 0, "Multisamples/Pads/VowelChoir.sfz", {{"play", 0.0f}, {"speed", 0.3f}, {"stereo", 1.0f}});
                     g.oscLevel(2, 0.5f);
                     g.env(1, 1200.0f, 1500.0f, 0.9f, 3000.0f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI_II, 0.4f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Gamelan Haze", "Osc 1: a WaveChain looping gamelan and bowl strikes; Osc 2: a granular cloud of the aurora pad. Bronze dissolving in fog.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Gamelan.sfz", "OneShots/Pitched/Bowl.sfz"},
                                 {{0, 1.2f, 0.0f, 0.8f, 0.6f}, {1, 1.2f, 7.0f, 0.6f, 0.6f}, {0, 1.2f, 12.0f, 0.5f, 0.6f}});
                     g.granular(2, 0, "Multisamples/Pads/Aurora.sfz", {{"size", 200.0f}, {"density", 10.0f}, {"spray", 0.4f}, {"pan_rand", 0.8f}});
                     g.env(1, 1500.0f, 2000.0f, 1.0f, 3500.0f);
                     g.fx(kMain, FxCosmos, 0, 0.35f, {0.5f, 0.4f, 0.1f, 0.5f, 0.6f});
                     g.testSeconds = 3.5f;
                 }});
    d.push_back({"Pads", "Tidal Chain", "Osc 1: a WaveChain drifting through additive and FM wavetables; Osc 2: the slow tide multisample; Osc 3: pink noise. Wide and moving.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Wavetables/Moder/Synthesis/SpectralTilt.wav", "Wavetables/Moder/Synthesis/FMRatioSweep.wav", "Wavetables/Moder/Synthesis/Phaser.wav"},
                                 {{0, 2.0f, 0.0f, 1.0f, 1.0f}, {1, 2.0f, 0.0f, 0.7f, 1.0f}, {2, 2.0f, 0.0f, 0.9f, 1.0f}});
                     g.unison(1, 0, 5, 18.0f, 1.0f);
                     g.multisample(2, 0, "Pads/SlowTide.sfz");
                     g.oscLevel(2, 0.6f);
                     g.noise(3, 0, "Pink", 0.4f);
                     g.oscLevel(3, 0.08f);
                     g.env(1, 2000.0f, 2000.0f, 1.0f, 4000.0f);
                     subtractive(g, "SM LP", 3500.0f, 0.1f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.5f, 0.8f);
                     g.testSeconds = 4.0f;
                 }});

    d.push_back({"Keys", "Hammer Chain", "Osc 1: a WaveChain that strikes the clavi then lets an FM tine ring; Osc 2: the felt piano. A hybrid upright with a funky edge.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Clavi.sfz", "OneShots/Pitched/FmTine.sfz"}, {{0, 0.05f, 0.0f, 0.7f}, {1, 2.0f, 0.0f, 0.8f, 0.2f}}, "Once");
                     g.multisample(2, 0, "Keys/FeltPiano.sfz");
                     g.oscLevel(2, 0.7f);
                     g.env(1, 0.5f, 1800.0f, 0.0f, 400.0f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbRoom, 0.25f);
                     g.testNote = 60;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Organ Steps", "Osc 1: a WaveChain toggling full and percussive organ one-shots; Osc 2: the drawbar wavetable. An organ whose registration rocks back and forth.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/OrganFull.sfz", "OneShots/Pitched/OrganPerc.sfz"}, {{0, 0.6f, 0.0f, 1.0f, 0.5f}, {1, 0.6f, 0.0f, 1.0f, 0.5f}});
                     g.wavetable(2, 0, "Moder/Basic/Drawbars.wav", 0.4f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 5.0f, 100.0f, 1.0f, 120.0f);
                     g.fx(kMain, FxChorus, ChorusII, 0.4f, {1.0f});
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Plucks", "Dulcimer Walk", "Osc 1: a WaveChain plucking dulcimer, banjo and koto up a broken chord; Osc 2: a physical string. One key, a little strum.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Dulcimer.sfz", "OneShots/Pitched/Banjo.sfz", "OneShots/Pitched/Koto.sfz"},
                                 {{0, 0.09f}, {1, 0.09f, 4.0f, 0.8f}, {2, 0.09f, 7.0f, 0.8f}, {0, 0.8f, 12.0f, 0.6f}}, "Once");
                     g.physical(2, 0, "Pluck", "String", 0.4f, 0.6f, 0.15f, 0.1f, 0.6f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 1500.0f, 0.0f, 500.0f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     delay(g, DelayPingPong, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 62;
                 }});
    d.push_back({"Plucks", "Sitar Spark", "Osc 1: a WaveChain from a sitar into a wobble pluck an octave up; Osc 2: an FM metallic ping. Bright and buzzing.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Sitar.sfz", "OneShots/Pitched/WobblePluck.sfz"}, {{0, 0.25f}, {1, 0.6f, 12.0f, 0.5f, 0.2f}}, "Once");
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 400.0f, 0.0f, 300.0f}, {1, 3.5f, 0.6f, 150.0f, 0.0f, 200.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 1200.0f, 0.0f, 400.0f);
                     g.env(2, 0.5f, 300.0f, 0.0f, 200.0f);
                     subtractive(g, "LP 24", 1500.0f, 0.2f, 0.4f);
                     delay(g, DelayStereo, 0.25f, 0.35f, 6.0f);
                     g.testNote = 62;
                 }});

    // Physical strings: the string options (bridge, courses, body, tension) on one physical slot each
    d.push_back({"Plucks", "Koto Bend", "A physical string on a small wooden body with high tension: every pluck starts sharp and settles. Wheel: more bend.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.55f, 0.6f, 0.1f, 0.05f, 0.75f);
                     g.physString(1, 0, "Flat", 1, 0.25f, 0.6f);
                     g.env(1, 0.5f, 4000.0f, 1.0f, 700.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.25f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_tension"), 0.4f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 67;
                 }});
    d.push_back({"Plucks", "Oud Courses", "Paired physical strings, a little detuned, on a large wooden body; plucked mid-string, dark and round. Wheel: wider pairs.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.5f, 0.45f, 0.18f, 0.0f, 0.65f);
                     g.physString(1, 0, "Flat", 2, 0.62f, 0.15f, 0.25f);
                     g.env(1, 0.5f, 4000.0f, 1.0f, 600.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.3f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_spread"), 0.5f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 57;
                 }});
    d.push_back({"Plucks", "Jawari Sitar", "A physical string plucked near the end on a buzzing bridge: the buzz rides the whole decay. Wheel: brighter.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.8f, 0.7f, 0.08f, 0.1f, 0.8f);
                     g.physString(1, 0, "Buzz", 1, 0.2f, 0.25f);
                     g.env(1, 0.5f, 6000.0f, 1.0f, 1200.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.2f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_tone"), 0.25f);
                     reverb(g, ReverbPlate, 0.25f);
                     g.testNote = 62;
                 }});
    d.push_back({"Plucks", "Mandolin Pair", "Two bright physical strings per note on a small wooden body, picked hard near the bridge. Wheel: the pairs drift apart.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.42f, 0.72f, 0.12f, 0.05f, 0.8f);
                     g.physString(1, 0, "Flat", 2, 0.3f, 0.1f, 0.3f);
                     g.env(1, 0.5f, 3000.0f, 1.0f, 400.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.2f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_spread"), 0.5f);
                     delay(g, DelayPingPong, 0.15f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.15f);
                     g.testNote = 69;
                 }});
    d.push_back({"Plucks", "Banjo Rattle", "A physical string on a drum-head body with a loose, rattling bridge: bright, twangy and short. Wheel: from drum toward wood.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.55f, 0.75f, 0.08f, 0.05f, 0.85f);
                     g.physString(1, 0, "Rattle", 1, 0.9f, 0.2f);
                     g.env(1, 0.5f, 2500.0f, 1.0f, 300.0f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.2f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_body"), -0.4f);
                     reverb(g, ReverbRoom, 0.12f);
                     g.testNote = 64;
                 }});

    d.push_back({"Bells", "Bronze Cascade", "Osc 1: a WaveChain ringing gamelan, triangle and tubular bell a fifth apart; Osc 2: a modal physical strike. Temple bells tumbling.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Gamelan.sfz", "OneShots/Fixed/TriangleHit.sfz", "OneShots/Pitched/Tubular.sfz"},
                                 {{0, 0.2f}, {1, 0.2f, 0.0f, 0.4f}, {2, 2.0f, 7.0f, 0.7f, 0.3f}}, "Once");
                     g.physical(2, 0, "Strike", "Modal", 0.7f, 0.6f, 0.3f, 0.6f, 0.6f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 3000.0f, 0.0f, 2000.0f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.3f, {0.5f, 0.45f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.4f);
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Metal Garden", "Osc 1: a WaveChain looping FM metal and glass strikes; Osc 2: a console FM chip bell. Wind chimes that keep on swinging.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/FmMetal.sfz", "OneShots/Pitched/Glass.sfz", "OneShots/Pitched/FmGlock.sfz"},
                                 {{0, 0.5f, 0.0f, 0.8f, 0.3f}, {1, 0.35f, 5.0f, 0.7f, 0.3f}, {2, 0.4f, 12.0f, 0.5f, 0.3f}, {1, 0.5f, -5.0f, 0.6f, 0.3f}});
                     g.chipFm(2, 0, FmChipModel::Console4, {{0, 2, 0, 31, 4, 10, 2, 5}, {1, 7, 30, 31, 8, 12, 2, 6}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.3f);
                     g.env(1, 1.0f, 2000.0f, 0.8f, 2500.0f);
                     reverb(g, ReverbVintageHall, 0.4f);
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});

    d.push_back({"Strings", "Bow Exchange", "Osc 1: a WaveChain passing marcato into the slow strings; Osc 2: a bowed physical string. An attack that blooms into a section.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Multisamples/Strings/MarcatoHigh.sfz", "Multisamples/Strings/SlowStrings1.sfz"}, {{0, 0.25f}, {1, 3.0f, 0.0f, 1.0f, 0.5f}}, "Once");
                     g.physical(2, 0, "Bow", "String", 0.6f, 0.5f, 0.2f, 0.0f, 0.5f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 10.0f, 500.0f, 1.0f, 900.0f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     vibratoWheel(g, 1, 0.08f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Ensemble Drift", "Osc 1: a WaveChain looping Solina and saw-stack waves; Osc 2: seven supersaws. A string machine with a slow pulse.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Multisamples/Strings/Solina.sfz", "Wavetables/Moder/Synthesis/SawStack.wav"},
                                 {{0, 1.5f, 0.0f, 1.0f, 0.8f}, {1, 1.5f, 0.0f, 0.6f, 0.8f}});
                     g.basic(2, 0, "Saw");
                     g.unison(2, 0, 7, 20.0f, 1.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 400.0f, 1000.0f, 1.0f, 1500.0f);
                     subtractive(g, "JN LP", 4000.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI_II, 0.5f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Brass", "Horn Relay", "Osc 1: a WaveChain from a brass stab into a sustaining reed horn; Osc 2: detuned saws with a filter swell. Punchy, then brassy.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/BrassStab.sfz", "OneShots/Pitched/ReedHorn.sfz"}, {{0, 0.15f}, {1, 0.7f, 0.0f, 0.9f, 0.3f}});
                     g.p.setChainValue(G::key(1, 0), params::ChLoopStart, 1.0f);
                     g.basic(2, 0, "Saw", "Curtis 3340");
                     g.unison(2, 0, 3, 12.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 15.0f, 400.0f, 0.85f, 300.0f);
                     g.env(2, 40.0f, 500.0f, 0.4f, 300.0f);
                     subtractive(g, "LP 24", 1200.0f, 0.1f, 0.4f);
                     reverb(g, ReverbPlate, 0.2f);
                 }});

    d.push_back({"Arps", "Percussion Line", "Hold a chord: an up arpeggio in sixteenths, each step a WaveChain of tabla, woodblock and timbale; Osc 2: a sine body. Pitched percussion.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Tabla.sfz", "OneShots/Fixed/Woodblock.sfz", "OneShots/Pitched/Marimba.sfz"},
                                 {{0, 0.04f, 0.0f, 0.6f}, {1, 0.03f, 0.0f, 0.4f}, {2, 0.5f}}, "Once");
                     g.basic(2, 0, "Sine");
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 200.0f, 0.0f, 120.0f);
                     g.set(params::arpSeqId(1, "arp"), "Up");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     delay(g, DelayPingPong, 0.25f, 0.35f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Banjo Machine", "A one-finger sequence on a WaveChain of banjo and kalimba; Osc 2: a chip square. Bluegrass from a game cartridge.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Banjo.sfz", "OneShots/Pitched/Kalimba.sfz"}, {{0, 0.08f}, {1, 0.4f, 12.0f, 0.5f}}, "Once");
                     g.basic(2, 0, "Pulse");
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 250.0f, 0.0f, 150.0f);
                     g.env(2, 0.5f, 150.0f, 0.0f, 100.0f);
                     subtractive(g, "LP 12", 1500.0f, 0.1f, 0.35f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0, 12, 7, R, 0, 5, 7, 12});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"FX", "Junk Shop", "Osc 1: a WaveChain looping spring boing, guiro, static and a pitch drop; Osc 2: dust noise. Hold a key and rummage.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/SpringBoing.sfz", "OneShots/Fixed/Guiro.sfz", "OneShots/Fixed/StaticBurst.sfz", "OneShots/Fixed/PitchDrop.sfz"},
                                 {{0, 0.35f}, {1, 0.3f, 0.0f, 0.8f}, {2, 0.25f, 0.0f, 0.6f}, {3, 0.4f, 0.0f, 0.8f}});
                     g.noise(2, 0, "Dust", 0.5f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 1.0f, 1000.0f, 1.0f, 600.0f);
                     g.fx(kMain, FxDelay, DelayTape, 0.3f, {0.5f, 0.5f, 0.4f, fxmap::divisionValue(8), 0.4f});
                     reverb(g, ReverbSpring, 0.3f);
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Ritual Drums", "Osc 1: a WaveChain looping taiko, cabasa and timbale with a pitch walk; Osc 2: a spectral smear of the space drone. A ceremony far away.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Taiko.sfz", "OneShots/Fixed/Cabasa.sfz", "OneShots/Fixed/Timbale.sfz"},
                                 {{0, 0.45f}, {1, 0.15f, 0.0f, 0.6f}, {2, 0.3f, 0.0f, 0.7f}, {1, 0.15f, 0.0f, 0.5f}, {0, 0.45f, -3.0f, 0.9f}});
                     g.spectral(2, 0, "Multisamples/Fx/SpaceDrone.sfz", {{"play", 0.0f}, {"speed", 0.3f}, {"stereo", 1.0f}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 1.0f, 1000.0f, 1.0f, 1500.0f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.7f);
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});

    // NEW TABLES: five per category on the Analog / Metallic / Texture / Geometry wavetables and the generated
    // single cycles, each layering two or more oscillators or slots of different types ------------------------
    d.push_back({"Bass", "Ladder Drive", "Osc 1: the 4-pole ladder-sweep wavetable opened by Env 2; Osc 2: an FM-bass single cycle an octave down. Mono, gliding, driven. Wheel: wider sweep.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/LadderSweep.wav", 0.15f);
                     g.waveform(2, 0, "Moder/Cycles/FMBass.wav");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.5f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 500.0f, 0.8f, 120.0f);
                     g.env(2, 0.5f, 280.0f, 0.1f, 150.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.35f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.15f);
                     g.dist(kVoice, 0, "Soft", 3.0f, 0.0f, -2.0f, 0.6f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 50.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Tube Sub Stack", "Osc 1: a sine sub and the biased tube wavetable in two slots; Osc 2: brown noise for grit. Velocity pushes the bias. Wheel: more tube.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.wavetable(1, 1, "Moder/Analog/TubeBias.wav", 0.2f);
                     g.sset(1, 1, "level", 0.6f);
                     g.noise(2, 0, "Brown", 0.2f);
                     g.oscLevel(2, 0.06f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 2.0f, 600.0f, 0.85f, 150.0f);
                     g.env(2, 1.0f, 350.0f, 0.2f, 150.0f);
                     g.mod("Velocity", params::slotId(1, 1, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 1, "index"), 0.4f);
                     subtractive(g, "MG LP 24", 700.0f, 0.15f, 0.3f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Kepler Wobble", "Osc 1: the Kepler orbit wavetable swung by a synced LFO (perihelion kicks); Osc 2: a two-op FM sub. Through a squash. Wheel: faster orbit.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Kepler.wav", 0.3f);
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 800.0f, 0.8f, 200.0f}, {1, 1.0f, 0.25f, 400.0f, 0.3f, 200.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 2.0f, 400.0f, 0.9f, 150.0f);
                     g.lfo(1, "Triangle", 2.0f, "1/8");
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.4f);
                     subtractive(g, "LP 24", 1500.0f, 0.2f, 0.0f);
                     g.fx(kMain, FxSquash, 0, 0.5f, {0.5f, 0.4f, 0.6f, 1.0f, 0.5f, 0.6f, 0.5f, 0.4f, 0.5f, 0.5f, 0.5f});
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Bass", "Membrane 808", "Osc 1: a long sine sub; Osc 2: the membrane-mode wavetable as a click that only Env 3 lets through. An 808 with a drum skin. Wheel: strike nearer the rim.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.wavetable(2, 0, "Moder/Metallic/Membrane.wav", 0.2f);
                     g.sset(2, 0, "level", 0.0f);
                     g.env(1, 0.5f, 1800.0f, 0.0f, 400.0f);
                     g.env(3, 0.0f, 90.0f, 0.0f, 60.0f);
                     g.mod("Env 3", params::slotId(2, 0, "level"), 0.7f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.7f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     g.dist(kVoice, 0, "Soft", 2.5f, 0.0f, -1.0f, 0.5f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 60.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Chip Crossmod", "Osc 1: an arcade 4-op FM bass; Osc 2: the crossmod wavetable stepped by Mod Seq 1. Game-over funk. Wheel: deeper steps.",
                 [](G& g) {
                     g.chipFm(1, 0, FmChipModel::Arcade4, {{0, 1, 0, 31, 8, 4, 2, 8}, {1, 1, 30, 31, 14, 8, 0, 8}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}}, 0.3f);
                     g.wavetable(2, 0, "Moder/Analog/CrossMod.wav", 0.0f);
                     g.oscLevel(2, 0.45f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.env(1, 0.5f, 400.0f, 0.7f, 120.0f);
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.modSteps(1, {0.0f, 0.6f, 0.2f, 0.9f, 0.0f, 0.4f, 0.8f, 0.3f});
                     g.mod("Mod Seq 1", params::slotId(2, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     subtractive(g, "8580 LP", 1800.0f, 0.3f, 0.2f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Leads", "Van der Lead", "Osc 1: the Van der Pol oscillator wavetable, sine to relaxation as you press harder (aftertouch); Osc 2: a sync-lead cycle an octave up. Wheel: vibrato.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/VanDerPol.wav", 0.25f);
                     g.waveform(2, 0, "Moder/Cycles/SyncLead.wav");
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 5.0f, 400.0f, 0.9f, 250.0f);
                     g.mod("Aftertouch", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.25f);
                     subtractive(g, "JP-8 LP 24", 4500.0f, 0.15f, 0.0f);
                     vibratoWheel(g, 1, 0.15f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 60.0f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Comparator Scream", "Osc 1: the comparator wavetable swept by an LFO; Osc 2: three Mini-D saws; hard clipped and through a formant. Wheel: the vowel opens.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/Comparator.wav", 0.3f);
                     g.basic(2, 0, "Saw", "Mini D");
                     g.unison(2, 0, 3, 14.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 3.0f, 400.0f, 0.85f, 200.0f);
                     g.lfo(1, "Triangle", 0.7f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.35f, true);
                     g.dist(kVoice, 0, "Hard", 6.0f, 0.2f, -6.0f, 0.5f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.1f}, {"fm_sharp", 0.5f}, {"mix", 0.6f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, fm, "fm_vowel"), 0.7f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.1f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 30.0f);
                     reverb(g, ReverbPlate, 0.18f);
                     g.testNote = 64;
                 }});
    d.push_back({"Leads", "Koch Whistle", "Osc 1: the Koch snowflake wavetable growing finer with Env 2; Osc 2: a blown physical tube for the breath. A shimmer behind. Wheel: more breath.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Koch.wav", 0.0f);
                     g.physical(2, 0, "Blow", "Tube", 0.6f, 0.6f, 0.2f, 0.1f, 0.5f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 25.0f, 500.0f, 0.85f, 400.0f);
                     g.env(2, 60.0f, 900.0f, 0.4f, 400.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     vibratoWheel(g, 1, 0.1f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 80.0f);
                     g.fx(kMain, FxShimmer, 0, 0.22f, {fxmap::expInv(5.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(19), 0.6f});
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "Soft Sync Duo", "Osc 1: two slots, soft-sync and through-zero linear-FM wavetables, scanned in contrary motion; Osc 2: a SID saw + pulse. Wheel: further apart.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/SoftSync.wav", 0.2f);
                     g.wavetable(1, 1, "Moder/Analog/LinearFM.wav", 0.6f);
                     g.sset(1, 1, "level", 0.6f);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Saw + Pulse");
                     g.oscLevel(2, 0.3f);
                     g.env(1, 3.0f, 500.0f, 0.85f, 250.0f);
                     g.lfo(1, "Sine", 0.4f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.25f, true);
                     g.mod("LFO 1", params::slotId(1, 1, "index"), -0.25f, true);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 1, "index"), -0.4f);
                     subtractive(g, "SM LP", 3500.0f, 0.25f, 0.2f);
                     g.set(params::voiceMode, "Legato");
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 64;
                 }});
    d.push_back({"Leads", "Rose Organ Lead", "Osc 1: the rose-curve wavetable stacked in octave + fifth; Osc 2: the organ single cycle. Tremolo and chorus like a spinning speaker. Wheel: more petals.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Rose.wav", 0.15f);
                     g.unison(1, 0, 3, 4.0f, 0.6f);
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack_interval", "Oct + 5th");
                     g.waveform(2, 0, "Moder/Cycles/Organ.wav");
                     g.oscLevel(2, 0.6f);
                     g.oscLevel(1, 0.6f);
                     g.env(1, 4.0f, 200.0f, 1.0f, 150.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "level"), 0.2f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.4f, {0.55f, 0.3f, 1.0f, 0.0f});
                     chorus(g, ChorusII, 0.4f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 67;
                 }});

    d.push_back({"Pads", "Smoke Signals", "Osc 1: the smoke texture wavetable drifting; Osc 2: grains of the nebula pad. Into a shimmer that climbs an octave and a fifth. Wheel: thicker smoke.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Smoke.wav", 0.0f);
                     g.unison(1, 0, 4, 12.0f, 1.0f);
                     g.granular(2, 0, "Multisamples/Pads/Nebula.sfz", {{"size", 220.0f}, {"density", 10.0f}, {"spray", 0.4f}, {"pan_rand", 0.8f}});
                     g.oscLevel(2, 0.6f);
                     g.env(1, 1500.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "Smooth Random", 0.12f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.8f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     subtractive(g, "LP 12", 4500.0f, 0.0f, 0.0f);
                     g.fx(kMain, FxShimmer, 0, 0.35f, {fxmap::expInv(8.0f, 0.5f, 60.0f), 0.5f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.55f});
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Torus Drift", "Osc 1: five voices on the torus-knot wavetable, wandering; Osc 2: the aurora pad frozen spectrally. A slow cosmos. Wheel: brighter knots.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/TorusKnot.wav", 0.2f);
                     g.unison(1, 0, 5, 16.0f, 1.0f);
                     g.spectral(2, 0, "Multisamples/Pads/Aurora.sfz", {{"play", 0.0f}, {"speed", 0.25f}, {"stereo", 1.0f}},
                                {{"Freeze", 0.0f, 1.0f, 0.0f, 1.0f, 0.5f, 0.0f}});
                     g.oscLevel(2, 0.5f);
                     g.env(1, 1800.0f, 2000.0f, 1.0f, 3500.0f);
                     g.lfo(1, "Smooth Random", 0.08f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     subtractive(g, "SM LP", 3000.0f, 0.1f, 0.0f);
                     g.fx(kMain, FxCosmos, 0, 0.4f, {0.6f, 0.5f, 0.1f, 0.6f, 0.6f});
                     g.testSeconds = 3.5f;
                 }});
    d.push_back({"Pads", "Singing Bowls", "Osc 1: the singing-bowl wavetable; Osc 2: the sampled singing bowl; Osc 3: a breath of pink noise; a bell resonator rings it all. Wheel: brighter bowls.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/SingingBowl.wav", 0.3f);
                     g.multisample(2, 0, "Bells/SingingBowl.sfz");
                     g.oscLevel(2, 0.6f);
                     g.noise(3, 0, "Pink", 0.5f);
                     g.oscLevel(3, 0.05f);
                     g.env(1, 900.0f, 2000.0f, 1.0f, 4000.0f);
                     g.lfo(1, "Sine", 0.1f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 3.0f}, {"rs_decay", 2500.0f}, {"rs_bright", 0.5f}, {"mix", 0.25f}});
                     reverb(g, ReverbVintageHall, 0.45f, 0.75f);
                     g.testNote = 55;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Breath Choir", "Osc 1: the breath texture wavetable; Osc 2: the ooh choir; a formant filter drifting between vowels. Wheel: more air.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Breath.wav", 0.2f);
                     g.unison(1, 0, 3, 10.0f, 1.0f);
                     g.multisample(2, 0, "Voice/ChoirOoh.sfz");
                     g.oscLevel(2, 0.7f);
                     g.oscLevel(1, 0.6f);
                     g.env(1, 1000.0f, 1500.0f, 1.0f, 2500.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.7f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.3f}, {"fm_sharp", 0.4f}, {"mix", 0.5f}});
                     g.lfo(1, "Smooth Random", 0.15f);
                     g.mod("LFO 1", G::fxDest(kVoice, fm, "fm_vowel"), 0.3f, true);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Lissajous Field", "Osc 1: the Lissajous wavetable; Osc 2: the lemniscate a fifth up; two LFOs scan them at different speeds through a phaser. Macro 1: opens the filter. Wheel: faster.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Lissajous.wav", 0.0f);
                     g.unison(1, 0, 3, 12.0f, 1.0f);
                     g.wavetable(2, 0, "Moder/Geometry/Lemniscate.wav", 0.5f);
                     g.set(params::oscId(2, "semi"), 7.0f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 1400.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "Triangle", 0.09f);
                     g.lfo(3, "Sine", 0.13f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.9f);
                     g.mod("LFO 3", params::slotId(2, 0, "index"), 0.45f, true);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.3f);
                     g.mod("Mod Wheel", params::lfoId(3, "rate"), 0.3f);
                     const int f = g.filter(kVoice, 0, "JP-6 LP", 2500.0f, 0.15f);
                     g.mod("Macro 1", G::fxDest(kVoice, f, "cutoff"), 0.5f);
                     g.fx(kMain, FxPhaser, 1, 0.35f, {0.15f, 0.6f, 0.3f, 0.6f});
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Keys", "Tine Glass EP", "Osc 1: the tine wavetable, struck harder with velocity; Osc 2: the tine electric piano. Stereo tremolo. Wheel: more glass.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Tine.wav", 0.6f);
                     g.multisample(2, 0, "Keys/TineEP.sfz");
                     g.oscLevel(1, 0.35f);
                     g.env(1, 0.5f, 2500.0f, 0.4f, 500.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), -0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "level"), 0.4f);
                     g.filter(kVoice, 0, "LP 12", 8000.0f, 0.0f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.5f, {0.4f, 0.3f, 1.0f, 0.0f});
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Stretched Upright", "Osc 1: the upright piano; Osc 2: the stretched-partial wavetable, more inharmonic as you go up the keyboard (Note). A piano with steel strings. Wheel: more steel.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/UprightPiano.sfz");
                     g.wavetable(2, 0, "Moder/Metallic/Inharmonic.wav", 0.1f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 3000.0f, 0.3f, 600.0f);
                     g.mod("Note", params::slotId(2, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     g.filter(kVoice, 0, "LP 12", 9000.0f, 0.0f);
                     reverb(g, ReverbRoom, 0.22f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Organ Cycles", "Three oscillators of generated single cycles: organ, hollow an octave up, glass two up. A tonewheel-style registration. Macro 1: the glass bar. Wheel: more hollow.",
                 [](G& g) {
                     g.waveform(1, 0, "Moder/Cycles/Organ.wav");
                     g.waveform(2, 0, "Moder/Cycles/Hollow.wav");
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.5f);
                     g.waveform(3, 0, "Moder/Cycles/Glass.wav");
                     g.set(params::oscId(3, "octave"), 2.0f);
                     g.sset(3, 0, "level", 0.1f);
                     g.mod("Macro 1", params::slotId(3, 0, "level"), 0.5f);
                     g.env(1, 3.0f, 100.0f, 1.0f, 100.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.45f, {0.45f, 0.25f, 1.0f, 0.0f});
                     chorus(g, ChorusI_II, 0.35f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Tape Sat Rhodes", "Osc 1: a two-op FM electric piano; Osc 2: the tape-saturation wavetable, pushed by velocity. Squashed and echoed on tape. Wheel: more saturation.",
                 [](G& g) {
                     g.fm(1, 0, {{0, 1.0f, 1.0f, 1800.0f, 0.2f, 500.0f}, {1, 1.0f, 0.4f, 600.0f, 0.0f, 400.0f, 0.0f, 0.0f, 0.6f}, {2, 14.0f, 0.12f, 120.0f, 0.0f, 100.0f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{0.0f, 2.0f, 0.5f}}});
                     g.wavetable(2, 0, "Moder/Analog/TapeSat.wav", 0.1f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 2200.0f, 0.35f, 500.0f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     g.fx(kMain, FxSquash, 0, 0.35f, {0.4f, 0.5f, 0.5f, 0.8f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f});
                     g.fx(kMain, FxDelay, DelayTape, 0.18f, {0.5f, 0.3f, 0.4f, fxmap::divisionValue(8), 0.3f});
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Reuleaux Clav", "Osc 1: the Reuleaux-polygon wavetable snapped shut by Env 2; Osc 2: a physical string on a buzzing bridge. A funky, rattling clav. Wheel: more buzz.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Reuleaux.wav", 0.0f);
                     g.physical(2, 0, "Pluck", "String", 0.35f, 0.7f, 0.06f, 0.0f, 0.7f);
                     g.physString(2, 0, "Buzz", 1, 0.1f, 0.1f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 1400.0f, 0.2f, 150.0f);
                     g.env(2, 0.5f, 250.0f, 0.0f, 120.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.7f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     subtractive(g, "SM LP", 2500.0f, 0.3f, 0.3f);
                     g.fx(kMain, FxPhaser, 0, 0.25f, {0.3f, 0.5f, 0.3f, 0.5f});
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Plucks", "Gamelan Pluck", "Osc 1: the gamelan wavetable, octave-stretched by velocity; Osc 2: a struck modal resonator. Ping-pong echoes. Wheel: brighter bronze.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Gamelan.wav", 0.3f);
                     g.physical(2, 0, "Strike", "Modal", 0.5f, 0.6f, 0.25f, 0.5f, 0.6f);
                     g.oscLevel(2, 0.45f);
                     g.env(1, 0.5f, 1400.0f, 0.0f, 600.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.4f);
                     delay(g, DelayPingPong, 0.25f, 0.4f, 6.0f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Plucks", "Rain Harp", "Osc 1: the rain texture wavetable, drops gathering with velocity; Osc 2: a soft triangle body. Short and glistening. Wheel: heavier rain.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Rain.wav", 0.2f);
                     g.basic(2, 0, "Triangle");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 0.5f, 1100.0f, 0.0f, 500.0f);
                     g.env(2, 0.5f, 400.0f, 0.0f, 300.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     subtractive(g, "LP 12", 2500.0f, 0.1f, 0.4f);
                     delay(g, DelayStereo, 0.2f, 0.35f, 6.0f);
                     reverb(g, ReverbPlate, 0.25f);
                     g.testNote = 69;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Plucks", "Bounce Pluck", "Osc 1: the bouncing-ball wavetable, the ball settling with Env 2; Osc 2: a 4-bit chip triangle cycle. Toy-box bounce. Wheel: livelier ball.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Bounce.wav", 1.0f);
                     g.waveform(2, 0, "Moder/Cycles/Chip4Bit.wav");
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 800.0f, 0.0f, 300.0f);
                     g.env(2, 0.5f, 350.0f, 0.0f, 200.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), -0.8f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), -0.4f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     delay(g, DelayPingPong, 0.2f, 0.3f, 6.0f);
                     g.testNote = 67;
                 }});
    d.push_back({"Plucks", "Shard Koto", "Osc 1: a taut physical string; Osc 2: the shards texture wavetable, splintering with velocity; a harmonic resonator. Wheel: more tension.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.5f, 0.65f, 0.1f, 0.05f, 0.7f);
                     g.physString(1, 0, "Flat", 1, 0.3f, 0.35f);
                     g.wavetable(2, 0, "Moder/Texture/Shards.wav", 0.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 3000.0f, 1.0f, 600.0f);
                     g.env(2, 0.5f, 300.0f, 0.0f, 200.0f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.6f);
                     g.mod("Env 2", params::slotId(2, 0, "level"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "phys_tension"), 0.5f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 0.0f}, {"rs_decay", 800.0f}, {"rs_bright", 0.6f}, {"mix", 0.2f}});
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 64;
                 }});
    d.push_back({"Plucks", "Hilbert Mallet", "Osc 1: the Hilbert-curve wavetable folding finer with Env 2; Osc 2: a PC FM chip mallet on a pulse-sine wave. Wheel: deeper curve.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Hilbert.wav", 0.1f);
                     g.chipFm(2, 0, FmChipModel::Pc, {{0, 1, 0, 31, 6, 8, 0, 8, 0, 3}, {1, 4, 28, 31, 12, 10, 0, 8}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.45f);
                     g.env(1, 0.5f, 900.0f, 0.0f, 400.0f);
                     g.env(2, 0.5f, 300.0f, 0.0f, 200.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 67;
                 }});

    d.push_back({"Bells", "Carillon Tower", "Osc 1: the carillon wavetable (hum, prime, minor third), struck brighter with velocity; Osc 2: the church bell; a shimmer tail. Wheel: brighter strike.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Carillon.wav", 0.5f);
                     g.multisample(2, 0, "Bells/ChurchBell.sfz");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 0.5f, 4000.0f, 0.0f, 3000.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.4f);
                     g.fx(kMain, FxShimmer, 0, 0.3f, {fxmap::expInv(7.0f, 0.5f, 60.0f), 0.35f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(24), 0.5f});
                     g.testNote = 67;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Gong Bath", "Osc 1: the gong wavetable blooming slowly; Osc 2: metallic noise; Osc 3: a low modal strike. Wide in the cosmos. Wheel: more shimmer.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Gong.wav", 0.1f);
                     g.noise(2, 0, "Metallic", 0.6f);
                     g.oscLevel(2, 0.05f);
                     g.physical(3, 0, "Strike", "Modal", 0.85f, 0.4f, 0.4f, 0.7f, 0.7f);
                     g.set(params::oscId(3, "octave"), -1.0f);
                     g.oscLevel(3, 0.4f);
                     g.env(1, 5.0f, 6000.0f, 0.0f, 4000.0f);
                     g.lfo(1, "Saw Up", 0.15f);
                     g.lset(1, "trigger", "One Shot");
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.7f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.fx(kMain, FxCosmos, 0, 0.4f, {0.7f, 0.3f, 0.1f, 0.5f, 0.6f});
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Bells", "Wind Chimes", "Osc 1: the wind-chime wavetable, each note a different set of rods (random); Osc 2: grains of crotales. Wheel: more wind.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/WindChime.wav", 0.0f);
                     g.granular(2, 0, "Multisamples/Bells/Crotales.sfz", {{"size", 80.0f}, {"density", 8.0f}, {"spray", 0.3f}, {"pan_rand", 0.9f}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 3000.0f, 0.0f, 2500.0f);
                     g.mod("Random", params::slotId(1, 0, "index"), 1.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.25f, {0.5f, 0.4f, 0.6f, fxmap::divisionValue(8), 0.0f});
                     reverb(g, ReverbVintageHall, 0.4f);
                     g.testNote = 79;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Plate Bell", "Osc 1: the plate-mode wavetable, aspect changing with the note; Osc 2: a 2-op FM bell at 3.5; a touch of ring modulation. Wheel: more ring.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Plate.wav", 0.2f);
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 2500.0f, 0.0f, 2000.0f}, {1, 3.5f, 0.5f, 1200.0f, 0.0f, 1000.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 3500.0f, 0.0f, 2500.0f);
                     g.mod("Note", params::slotId(1, 0, "index"), 0.5f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 0.0f}, {"ring_ratio", 0.71f}, {"mix", 0.1f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, ring, "mix"), 0.5f);
                     reverb(g, ReverbPlate, 0.35f);
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Cowbell Ritual", "Osc 1: the cowbell wavetable; Osc 2: a WaveChain knocking cowbell, clave and woodblock; Osc 3: the FM bell cycle. A pitched procession. Wheel: brighter.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Cowbell.wav", 0.3f);
                     g.waveChain(2, 0, {"OneShots/Fixed/Cowbell.sfz", "OneShots/Fixed/Clave.sfz", "OneShots/Fixed/Woodblock.sfz"},
                                 {{0, 0.25f, 0.0f, 0.6f}, {1, 0.25f, 0.0f, 0.4f}, {2, 0.25f, 0.0f, 0.4f}});
                     g.oscLevel(2, 0.3f);
                     g.waveform(3, 0, "Moder/Cycles/BellFM.wav");
                     g.oscLevel(3, 0.3f);
                     g.env(1, 0.5f, 1500.0f, 0.0f, 800.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.2f);
                     reverb(g, ReverbRoom, 0.3f);
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Strings", "Bowed Metal Ensemble", "Osc 1: five voices on the bowed-metal wavetable, ringing harder with aftertouch; Osc 2: the celli section. Steel and gut. Wheel: more ring.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/BowedMetal.wav", 0.2f);
                     g.unison(1, 0, 5, 12.0f, 1.0f);
                     g.multisample(2, 0, "Strings/Celli.sfz");
                     g.oscLevel(1, 0.4f);
                     g.env(1, 250.0f, 1000.0f, 1.0f, 1200.0f);
                     g.mod("Aftertouch", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     subtractive(g, "LP 12", 4500.0f, 0.0f, 0.0f);
                     vibratoWheel(g, 1, 0.08f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Pendulum Strings", "Osc 1: seven super-detuned voices on the pendulum wavetable, the swing widening slowly; Osc 2: the violin section. Wheel: wider swing.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Pendulum.wav", 0.3f);
                     g.unison(1, 0, 7, 18.0f, 1.0f, "Super");
                     g.multisample(2, 0, "Strings/Violins.sfz");
                     g.oscLevel(1, 0.4f);
                     g.env(1, 500.0f, 1000.0f, 1.0f, 1500.0f);
                     g.lfo(1, "Sine", 0.12f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     subtractive(g, "JN LP", 5000.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Spirograph Section", "Osc 1: the spirograph wavetable; Osc 2: a bowed physical string in three detuned courses. A synthetic section with real bow noise. Wheel: more loops.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Spirograph.wav", 0.2f);
                     g.unison(1, 0, 3, 10.0f, 1.0f);
                     g.physical(2, 0, "Bow", "String", 0.6f, 0.5f, 0.2f, 0.0f, 0.5f);
                     g.physString(2, 0, "Flat", 3, 0.5f, 0.0f, 0.4f);
                     g.oscLevel(2, 0.5f);
                     g.env(1, 300.0f, 800.0f, 1.0f, 1000.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     vibratoWheel(g, 1, 0.08f);
                     chorus(g, ChorusII, 0.35f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Vinyl Quartet", "Osc 1: the chamber strings; Osc 2: the vinyl texture wavetable; Osc 3: dust. An old record of a quartet. Macro 1: more wear. Wheel: brighter.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/ChamberStrings.sfz");
                     g.wavetable(2, 0, "Moder/Texture/Vinyl.wav", 0.2f);
                     g.oscLevel(2, 0.15f);
                     g.noise(3, 0, "Dust", 0.5f);
                     g.oscLevel(3, 0.08f);
                     g.mod("Macro 1", params::slotId(2, 0, "index"), 0.7f);
                     g.mod("Macro 1", params::slotId(3, 0, "level"), 0.4f);
                     g.env(1, 200.0f, 800.0f, 1.0f, 900.0f);
                     subtractive(g, "SP LP", 3500.0f, 0.1f, 0.0f);
                     g.filter(kVoice, 0, "HP 12", 180.0f, 0.0f);
                     reverb(g, ReverbRoom, 0.25f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Slope Strings", "Osc 1: seven voices on the filter-slope wavetable, 6 to 24 dB with Env 2; Osc 2: the supersaw cycle an octave up. A string machine. Wheel: steeper.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/SlopeMorph.wav", 0.0f);
                     g.unison(1, 0, 7, 20.0f, 1.0f);
                     g.waveform(2, 0, "Moder/Cycles/SuperSaw.wav");
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 350.0f, 800.0f, 1.0f, 1200.0f);
                     g.env(2, 600.0f, 1500.0f, 0.5f, 1000.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.4f);
                     chorus(g, ChorusI_II, 0.5f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Brass", "Brass Cycles", "Osc 1: three voices on the generated brass cycle; Osc 2: the ladder-fold wavetable folded by Env 2. A synth section with a bite. Wheel: more fold.",
                 [](G& g) {
                     g.waveform(1, 0, "Moder/Cycles/Brass.wav");
                     g.unison(1, 0, 3, 10.0f);
                     g.wavetable(2, 0, "Moder/Analog/LadderFold.wav", 0.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 30.0f, 500.0f, 0.85f, 300.0f);
                     g.env(2, 50.0f, 600.0f, 0.3f, 300.0f);
                     g.mod("Env 2", params::slotId(2, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     subtractive(g, "JP-8 LP 24", 1200.0f, 0.15f, 0.4f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 60;
                 }});
    d.push_back({"Brass", "Tuba Orbit", "Osc 1: the tuba; Osc 2: the cycloid wavetable an octave down, rolling with an LFO. Mono with glide. Wheel: faster roll.",
                 [](G& g) {
                     g.multisample(1, 0, "Wind/Tuba.sfz");
                     g.wavetable(2, 0, "Moder/Geometry/Cycloid.wav", 0.3f);
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 20.0f, 500.0f, 0.9f, 200.0f);
                     g.lfo(1, "Sine", 0.5f);
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.5f);
                     subtractive(g, "LP 24", 1400.0f, 0.1f, 0.2f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 70.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 41;
                 }});
    d.push_back({"Brass", "Horn Clip", "Osc 1: the clipped-filter wavetable, Env 2 and velocity opening the clip; Osc 2: a blown physical tube. Squashed for punch. Wheel: harder.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/ClipFilter.wav", 0.1f);
                     g.physical(2, 0, "Blow", "Tube", 0.65f, 0.5f, 0.2f, 0.25f, 0.65f);
                     g.oscLevel(2, 0.45f);
                     g.env(1, 25.0f, 600.0f, 0.85f, 250.0f);
                     g.env(2, 40.0f, 700.0f, 0.35f, 300.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.2f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.filter(kVoice, 0, "LP 12", 5000.0f, 0.0f);
                     g.fx(kMain, FxSquash, 0, 0.4f, {0.5f, 0.4f, 0.5f, 1.0f, 0.5f, 0.5f, 0.6f, 0.5f, 0.5f, 0.5f, 0.5f});
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 62;
                 }});
    d.push_back({"Brass", "Reed Section", "Osc 1: the reed single cycle with two voices; Osc 2: the alto sax; a formant for the mouthpiece. Wheel: vibrato.",
                 [](G& g) {
                     g.waveform(1, 0, "Moder/Cycles/Reed.wav");
                     g.unison(1, 0, 2, 8.0f, 0.6f);
                     g.multisample(2, 0, "Wind/AltoSax.sfz");
                     g.oscLevel(1, 0.45f);
                     g.env(1, 20.0f, 400.0f, 0.9f, 250.0f);
                     g.env(2, 30.0f, 500.0f, 0.4f, 300.0f);
                     g.insert(kVoice, 0, "Formant", {{"fm_vowel", 0.6f}, {"fm_sharp", 0.3f}, {"mix", 0.35f}});
                     subtractive(g, "LP 12", 2500.0f, 0.1f, 0.3f);
                     vibratoWheel(g, 1, 0.12f);
                     vibratoWheel(g, 2, 0.12f);
                     reverb(g, ReverbRoom, 0.22f);
                     g.testNote = 62;
                 }});
    d.push_back({"Brass", "Diode Fanfare", "Osc 1: the diode-ring wavetable stacked as a major chord; Osc 2: a three-voice SID saw. One key, a fanfare. Wheel: more ring.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Analog/DiodeRing.wav", 0.1f);
                     g.unison(1, 0, 3, 3.0f, 0.7f);
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack_interval", "Major");
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Saw");
                     g.sset(2, 0, "vco64_voices", 3.0f);
                     g.sset(2, 0, "vco64_detune", 0.2f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 15.0f, 500.0f, 0.8f, 300.0f);
                     g.env(2, 20.0f, 500.0f, 0.3f, 250.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     subtractive(g, "LP 24", 1800.0f, 0.1f, 0.4f);
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 60;
                 }});

    d.push_back({"Arps", "Gear Train", "Osc 1: the gear wavetable, Mod Seq 1 shifting teeth each step; Osc 2: a 25 % pulse cycle. Hold a chord: up two octaves in sixteenths. Wheel: deeper teeth.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Gear.wav", 0.0f);
                     g.waveform(2, 0, "Moder/Cycles/Pulse25.wav");
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 200.0f, 0.0f, 120.0f);
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.modSteps(1, {0.0f, 0.3f, 0.6f, 0.9f, 0.45f, 0.15f});
                     g.mod("Mod Seq 1", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.set(params::arpSeqId(1, "arp"), "Up");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.filter(kVoice, 0, "LP 12", 5000.0f, 0.1f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Cricket Sequence", "Osc 1: the crickets texture wavetable; Osc 2: a sine body. A one-finger sequence with rests, chirping at night. Wheel: more crickets.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Crickets.wav", 0.2f);
                     g.basic(2, 0, "Sine");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 250.0f, 0.0f, 150.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.7f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0, 7, R, 12, 3, R, 10, 7});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.filter(kVoice, 0, "HP 12", 250.0f, 0.0f);
                     delay(g, DelayPingPong, 0.3f, 0.4f, 6.0f);
                     reverb(g, ReverbVintageHall, 0.25f);
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Dragon Steps", "Osc 1: the dragon-curve wavetable, a new fold every step (S&H); Osc 2: a console FM chip. Random arpeggio over two octaves. Wheel: more folds.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Dragon.wav", 0.3f);
                     g.chipFm(2, 0, FmChipModel::Console4, {{0, 1, 0, 31, 8, 10, 2, 8}, {1, 3, 30, 31, 12, 12, 2, 8}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 220.0f, 0.0f, 120.0f);
                     g.lfo(1, "S&H", 4.0f, "1/16");
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.4f, true);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.set(params::arpSeqId(1, "arp"), "Random");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.filter(kVoice, 0, "LP 12", 5500.0f, 0.1f);
                     delay(g, DelayStereo, 0.25f, 0.4f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Glint Runner", "Osc 1: the glint wavetable; Osc 2: the triangle cycle. Up and down three octaves into a shimmer. Wheel: the glints climb.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/Glint.wav", 0.2f);
                     g.waveform(2, 0, "Moder/Cycles/Triangle.wav");
                     g.oscLevel(2, 0.6f);
                     g.oscLevel(1, 0.5f);
                     g.env(1, 0.5f, 250.0f, 0.0f, 150.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.7f);
                     g.set(params::arpSeqId(1, "arp"), "Up/Down");
                     g.set(params::arpSeqId(1, "octaves"), 3.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.fx(kMain, FxShimmer, 0, 0.25f, {fxmap::expInv(4.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.6f});
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Fizz Machine", "Osc 1: the fizz texture wavetable; Osc 2: the sub-mix wavetable (saw plus square sub). A gated eighth-note figure with rests. Wheel: more fizz.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Fizz.wav", 0.1f);
                     g.wavetable(2, 0, "Moder/Analog/SubMix.wav", 0.6f);
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.6f);
                     g.oscLevel(1, 0.4f);
                     g.env(1, 0.5f, 300.0f, 0.0f, 120.0f);
                     g.env(2, 0.5f, 180.0f, 0.0f, 100.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.7f);
                     g.set(params::arpSeqId(1, "division"), "1/8");
                     g.arpSteps(1, {0, 0, R, 12, 0, R, 7, 10});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     subtractive(g, "MS LP", 1200.0f, 0.3f, 0.4f);
                     delay(g, DelayTape, 0.2f, 0.35f, 8.0f);
                     g.testNote = 48;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"FX", "Water Works", "Osc 1: the water texture wavetable bubbling with an LFO; Osc 2: the underwater multisample; Osc 3: blue noise spray. Wheel: more bubbles.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Water.wav", 0.3f);
                     g.multisample(2, 0, "Fx/Underwater.sfz");
                     g.oscLevel(2, 0.5f);
                     g.noise(3, 0, "Blue", 0.6f);
                     g.oscLevel(3, 0.04f);
                     g.env(1, 300.0f, 1000.0f, 1.0f, 1500.0f);
                     g.lfo(1, "Smooth Random", 1.5f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.5f, true);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.5f);
                     g.filter(kVoice, 0, "SM LP", 3000.0f, 0.3f);
                     reverb(g, ReverbVintageHall, 0.4f);
                     g.testNote = 55;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Fire Starter", "Osc 1: the fire texture wavetable, crackle rising as it catches; Osc 2: brown noise rumble; Osc 3: grains of thunder. Wheel: bigger fire.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Fire.wav", 0.0f);
                     g.noise(2, 0, "Brown", 0.1f);
                     g.oscLevel(2, 0.15f);
                     g.granular(3, 0, "Multisamples/Fx/Thunder.sfz", {{"size", 150.0f}, {"density", 8.0f}, {"spray", 0.7f}, {"pan_rand", 1.0f}});
                     g.oscLevel(3, 0.4f);
                     g.env(1, 800.0f, 1500.0f, 1.0f, 2000.0f);
                     g.lfo(1, "Saw Up", 0.25f);
                     g.lset(1, "trigger", "One Shot");
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.7f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.fx(kMain, FxCosmos, 0, 0.3f, {0.5f, 0.4f, 0.1f, 0.5f, 0.5f});
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"FX", "Butterfly Effect", "Osc 1: the butterfly-curve wavetable fluttering at random; Osc 2: the space drone scattered spectrally; a ring modulator over the bus. Wheel: deeper ring.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Geometry/Butterfly.wav", 0.3f);
                     g.unison(1, 0, 3, 15.0f, 1.0f);
                     g.spectral(2, 0, "Multisamples/Fx/SpaceDrone.sfz", {{"play", 0.0f}, {"speed", 0.3f}, {"stereo", 1.0f}},
                                {{"Scatter", 0.0f, 1.0f, 0.0f, 1.0f, 0.5f, 0.4f}});
                     g.oscLevel(2, 0.5f);
                     g.env(1, 600.0f, 1500.0f, 1.0f, 2500.0f);
                     g.lfo(1, "Smooth Random", 0.8f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.6f, true);
                     g.fx(kMain, FxRingMod, FxWaveSine, 0.2f, {fxmap::expInv(220.0f, 20.0f, 5000.0f), 0.3f, fxmap::expInv(0.3f, 0.05f, 20.0f), 0.4f});
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testNote = 55;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"FX", "Static Transmission", "Osc 1: the static texture wavetable; Osc 2: the radio-static multisample; Osc 3: a ring-modulated SID pulse; a band-pass tuner wandering. Wheel: more signal.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Texture/Static.wav", 0.4f);
                     g.multisample(2, 0, "Fx/RadioStatic.sfz");
                     g.oscLevel(2, 0.4f);
                     g.slot(3, 0, "SID");
                     g.sset(3, 0, "vco64_wave", "Pulse");
                     g.sset(3, 0, "vco64_ring", "on");
                     g.oscLevel(3, 0.2f);
                     g.mod("Mod Wheel", params::slotId(3, 0, "level"), 0.6f);
                     g.env(1, 50.0f, 800.0f, 1.0f, 800.0f);
                     const int f = g.filter(kVoice, 0, "SM BP", 1500.0f, 0.2f);
                     g.lfo(1, "Smooth Random", 0.6f);
                     g.mod("LFO 1", G::fxDest(kVoice, f, "cutoff"), 0.25f, true);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.5f, true);
                     g.fx(kMain, FxDelay, DelayTape, 0.25f, {0.5f, 0.45f, 0.4f, fxmap::divisionValue(8), 0.4f});
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Spring Chirp Machine", "Osc 1: the spring-chirp wavetable whipped by a fast Env 2; Osc 2: a WaveChain of spring boings and lasers. Into a spring reverb. Wheel: longer chirps.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Metallic/SpringChirp.wav", 0.0f);
                     g.waveChain(2, 0, {"OneShots/Fixed/SpringBoing.sfz", "OneShots/Fixed/Laser.sfz"}, {{0, 0.4f, 0.0f, 0.8f}, {1, 0.3f, 0.0f, 0.6f}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 1200.0f, 0.6f, 800.0f);
                     g.env(2, 0.5f, 150.0f, 0.0f, 100.0f);
                     g.mod("Env 2", params::slotId(1, 0, "index"), 0.8f);
                     g.mod("Mod Wheel", params::envId(2, "decay"), 0.4f);
                     reverb(g, ReverbSpring, 0.4f);
                     g.testSeconds = 2.5f;
                 }});

    // GO WILD: five more per category, leaning on slot warps, chaotic wavetables, spectral lenses, odd arp modes
    // and layered oscillators ---------------------------------------------------------------------------------
    d.push_back({"Bass", "Fold Sub Quake", "Osc 1: a sine sub folded by a warp that Env 2 and velocity push open; Osc 2: brown-noise rumble. Squashed hard. Wheel: deeper fold.",
                 [](G& g) {
                     g.basic(1, 0, "Sine");
                     g.sset(1, 0, "warp_mode", "Fold");
                     g.sset(1, 0, "warp_amount", 0.1f);
                     g.noise(2, 0, "Brown", 0.1f);
                     g.oscLevel(2, 0.05f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 700.0f, 0.85f, 150.0f);
                     g.env(2, 0.5f, 300.0f, 0.15f, 150.0f);
                     g.mod("Env 2", params::slotId(1, 0, "warp_amount"), 0.45f);
                     g.mod("Velocity", params::slotId(1, 0, "warp_amount"), 0.2f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "warp_amount"), 0.4f);
                     g.filter(kVoice, 0, "LP 24", 3500.0f, 0.1f);
                     g.fx(kMain, FxSquash, 0, 0.5f, {0.6f, 0.4f, 0.6f, 1.0f, 0.5f, 0.6f, 0.5f, 0.4f, 0.5f, 0.5f, 0.5f});
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 40.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Bytebeat Bass", "Osc 1: the bytebeat wavetable stepped by Mod Seq 1 every sixteenth; Osc 2: a SID triangle sub. Through the 6581 filter. Wheel: wilder steps.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Digital/ByteBeat.wav", 0.1f);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Triangle");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 0.5f, 400.0f, 0.75f, 120.0f);
                     g.env(2, 0.5f, 220.0f, 0.1f, 120.0f);
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.modSteps(1, {0.0f, 0.5f, 0.15f, 0.8f, 0.3f, 0.0f, 0.65f, 0.4f});
                     g.mod("Mod Seq 1", params::slotId(1, 0, "index"), 0.35f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     subtractive(g, "6581 LP", 1400.0f, 0.4f, 0.35f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Bass", "Hoover Dive", "Osc 1: five super-detuned voices on the hoover wavetable, diving in pitch on every note (Env 3); Osc 2: a pulse sub. Mono with long glide. Wheel: slower dive.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Growl/Hoover.wav", 0.4f);
                     g.unison(1, 0, 5, 25.0f, 1.0f, "Super");
                     g.basic(2, 0, "Pulse", "Mini D");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.5f);
                     g.oscLevel(1, 0.6f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 2.0f, 600.0f, 0.9f, 200.0f);
                     g.env(3, 0.0f, 180.0f, 0.0f, 100.0f);
                     g.mod("Env 3", params::oscPitchId(1), 0.15f);
                     g.mod("Mod Wheel", params::envId(3, "decay"), 0.4f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.3f);
                     subtractive(g, "MG LP 24", 2200.0f, 0.15f, 0.2f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 140.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Upright Rattle", "Osc 1: the upright bass; Osc 2: a physical plucked string on a rattling bridge an octave down. Slap-back room. Wheel: tighter strings.",
                 [](G& g) {
                     g.multisample(1, 0, "Bass/Upright.sfz");
                     g.physical(2, 0, "Pluck", "String", 0.45f, 0.45f, 0.12f, 0.0f, 0.7f);
                     g.physString(2, 0, "Rattle", 1, 0.6f, 0.2f);
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 2500.0f, 0.4f, 200.0f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "phys_tension"), 0.5f);
                     g.filter(kVoice, 0, "LP 12", 3000.0f, 0.0f);
                     reverb(g, ReverbRoom, 0.12f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Lorenz Attractor", "Osc 1: the Lorenz-attractor wavetable, never the same twice (smooth random); Osc 2: a two-op FM sub; asymmetric drive. Wheel: faster chaos.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/Lorenz.wav", 0.3f);
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 700.0f, 0.8f, 200.0f}, {1, 2.0f, 0.2f, 300.0f, 0.2f, 200.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.55f);
                     g.set(params::oscId(1, "octave"), -1.0f);
                     g.env(1, 1.0f, 500.0f, 0.85f, 150.0f);
                     g.lfo(1, "Smooth Random", 1.2f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.5f, true);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.5f);
                     g.dist(kVoice, 0, "Asym", 4.0f, 0.3f, -3.0f, 0.5f);
                     subtractive(g, "SM LP", 1800.0f, 0.25f, 0.2f);
                     g.set(params::voiceMode, "Mono");
                     g.testNote = 36;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Leads", "Talkbox Riot", "Osc 1: the talkbox lead; Osc 2: the talker growl wavetable; a formant filter chattering in eighths. Wheel: the mouth opens wider.",
                 [](G& g) {
                     g.multisample(1, 0, "Lead/TalkBox.sfz");
                     g.wavetable(2, 0, "Moder/Growl/Talker.wav", 0.3f);
                     g.oscLevel(2, 0.45f);
                     g.env(1, 3.0f, 400.0f, 0.9f, 200.0f);
                     g.lfo(1, "Triangle", 4.0f, "1/8");
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.4f, true);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 1.0f}, {"fm_sharp", 0.55f}, {"mix", 0.6f}});
                     g.mod("LFO 1", G::fxDest(kVoice, fm, "fm_vowel"), 0.25f, true);
                     g.mod("Mod Wheel", G::fxDest(kVoice, fm, "fm_vowel"), 0.5f);
                     g.mod("Velocity", G::fxDest(kVoice, fm, "mix"), 0.2f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 40.0f);
                     delay(g, DelayPingPong, 0.18f, 0.3f, 6.0f);
                     g.testNote = 64;
                 }});
    d.push_back({"Leads", "Chebyshev Laser", "Osc 1: the Chebyshev wavetable with a Chebyshev warp on top, zapping up an octave on every note; Osc 2: the crush-sync table. Wheel: more harmonics.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Synthesis/Chebyshev.wav", 0.3f);
                     g.sset(1, 0, "warp_mode", "Chebyshev");
                     g.sset(1, 0, "warp_amount", 0.2f);
                     g.wavetable(2, 0, "Moder/Hybrid/CrushSync.wav", 0.4f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 2.0f, 400.0f, 0.85f, 250.0f);
                     g.env(3, 0.0f, 120.0f, 0.0f, 80.0f);
                     g.mod("Env 3", params::oscPitchId(1), -0.25f);
                     g.mod("Env 3", params::oscPitchId(2), -0.25f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "warp_amount"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.3f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.1f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 25.0f);
                     delay(g, DelayPingPong, 0.25f, 0.4f, 6.0f);
                     reverb(g, ReverbPlate, 0.15f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Theremin Ghost", "Osc 1: the etherwave lead; Osc 2: a pure sine; glide on every note and a slow wide vibrato, deep in the cosmos. Aftertouch: brighter. Wheel: faster vibrato.",
                 [](G& g) {
                     g.multisample(1, 0, "Lead/Etherwave.sfz");
                     g.basic(2, 0, "Sine");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 60.0f, 400.0f, 1.0f, 600.0f);
                     vibratoWheel(g, 1, 0.2f);
                     g.mod("LFO 2", params::oscId(2, "fine"), 0.2f, true);
                     g.mod("Mod Wheel", params::lfoId(2, "rate"), 0.15f);
                     const int f = g.filter(kVoice, 0, "LP 12", 3500.0f, 0.1f);
                     g.mod("Aftertouch", G::fxDest(kVoice, f, "cutoff"), 0.4f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.15f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 280.0f);
                     g.set("voice_glide_always", "on");
                     g.fx(kMain, FxCosmos, 0, 0.35f, {0.55f, 0.3f, 0.15f, 0.5f, 0.6f});
                     g.testNote = 72;
                 }});
    d.push_back({"Leads", "Bitflip Hero", "Osc 1: the bit-flip wavetable; Osc 2: a SID pulse running its own octave arpeggio. An 8-bit guitar hero. Wheel: more bits flip.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Digital/BitFlip.wav", 0.2f);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Pulse");
                     g.sset(2, 0, "vco64_arp", "Up");
                     g.sset(2, 0, "vco64_arp_speed", 0.6f);
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 1.0f, 300.0f, 0.85f, 200.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.2f);
                     vibratoWheel(g, 1, 0.1f);
                     subtractive(g, "8580 LP", 5000.0f, 0.2f, 0.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 20.0f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Mandelbrot Scream", "Osc 1: five voices on the Mandelbrot wavetable, zooming with an LFO; folded, then through a screaming flanger. Wheel: more flange.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/Mandelbrot.wav", 0.2f);
                     g.unison(1, 0, 5, 18.0f, 0.9f);
                     g.basic(2, 0, "Saw", "Curtis 3340");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 2.0f, 400.0f, 0.85f, 250.0f);
                     g.lfo(1, "Triangle", 0.35f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.45f, true);
                     g.dist(kVoice, 0, "Fold", 5.0f, 0.3f, -6.0f, 0.5f);
                     const int fl = g.insert(kVoice, 0, "Flanger", {{"fl_rate", 0.25f}, {"fl_depth", 0.7f}, {"fl_feedback", 0.75f}, {"mix", 0.2f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, fl, "mix"), 0.5f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.2f);
                     g.filter(kVoice, 0, "LP 12", 6500.0f, 0.1f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 35.0f);
                     reverb(g, ReverbPlate, 0.18f);
                     g.testNote = 64;
                 }});

    d.push_back({"Pads", "Cathedral Breath", "Osc 1: the cathedral pad; Osc 2: a granular cloud of the humming choir. Into a shimmer an octave and a twelfth up. Wheel: more breath.",
                 [](G& g) {
                     g.multisample(1, 0, "Pads/Cathedral.sfz");
                     g.granular(2, 0, "Multisamples/Voice/ChoirMmm.sfz", {{"size", 300.0f}, {"density", 8.0f}, {"spray", 0.5f}, {"pan_rand", 1.0f}, {"window", 5.0f}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 1200.0f, 1500.0f, 1.0f, 3500.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     subtractive(g, "SM LP", 3500.0f, 0.1f, 0.0f);
                     g.fx(kMain, FxShimmer, 0, 0.35f, {fxmap::expInv(9.0f, 0.5f, 60.0f), 0.45f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(19), 0.5f});
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Aurora Weave", "Osc 1: six voices on the aurora wavetable; Osc 2: the weave texture a fifth up; two slow LFOs braid them. Wide in the cosmos. Wheel: brighter weave.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Evolving/Aurora.wav", 0.0f);
                     g.unison(1, 0, 6, 14.0f, 1.0f);
                     g.wavetable(2, 0, "Moder/Texture/Weave.wav", 0.3f);
                     g.set(params::oscId(2, "semi"), 7.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 1600.0f, 2000.0f, 1.0f, 3500.0f);
                     g.lfo(1, "Sine", 0.07f);
                     g.lfo(3, "Triangle", 0.11f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.9f);
                     g.mod("LFO 3", params::slotId(2, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     subtractive(g, "JP-6 LP", 4000.0f, 0.1f, 0.0f);
                     g.fx(kMain, FxCosmos, 0, 0.4f, {0.65f, 0.5f, 0.1f, 0.6f, 0.6f});
                     g.testSeconds = 3.5f;
                 }});
    d.push_back({"Pads", "Rossler Bloom", "Osc 1: the Rossler-attractor wavetable spiralling slowly; Osc 2: the fold-bloom pad smeared spectrally. Macro 1: longer smear. Wheel: faster spiral.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/Rossler.wav", 0.2f);
                     g.unison(1, 0, 4, 12.0f, 1.0f);
                     g.spectral(2, 0, "Multisamples/Pads/FoldBloom.sfz", {{"play", 0.0f}, {"speed", 0.4f}, {"stereo", 1.0f}},
                                {{"Smear", 0.0f, 1.0f, 0.0f, 1.0f, 0.7f, 0.5f}});
                     g.oscLevel(2, 0.55f);
                     g.oscLevel(1, 0.6f);
                     g.env(1, 1500.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "Smooth Random", 0.1f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.7f);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.4f);
                     g.mod("Macro 1", params::slotId(2, 0, "level"), 0.4f);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.75f);
                     g.testSeconds = 3.5f;
                 }});
    d.push_back({"Pads", "Rule 30 Rain", "Osc 1: the Rule 30 cellular-automaton wavetable, a new generation every half note; Osc 2: the rain loop; a comb warp drips through it. Wheel: heavier rain.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/Rule30.wav", 0.2f);
                     g.unison(1, 0, 3, 10.0f, 1.0f);
                     g.sset(1, 0, "warp_mode", "Comb");
                     g.sset(1, 0, "warp_amount", 0.25f);
                     g.multisample(2, 0, "Fx/RainLoop.sfz");
                     g.oscLevel(2, 0.25f);
                     g.oscLevel(1, 0.7f);
                     g.env(1, 900.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "S&H", 1.0f, "1/2");
                     g.lset(1, "smooth", 0.6f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.4f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     g.mod("Velocity", params::slotId(1, 0, "warp_amount"), 0.2f);
                     subtractive(g, "SM LP", 3500.0f, 0.15f, 0.0f);
                     delay(g, DelayTape, 0.2f, 0.4f, 8.0f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Galaxy Choir", "Osc 1: the galaxy wavetable stacked octave + fifth; Osc 2: the women's choir. A shimmer climbing an octave and a twelfth. Wheel: more galaxy.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Evolving/Galaxy.wav", 0.2f);
                     g.unison(1, 0, 3, 10.0f, 1.0f);
                     g.sset(1, 0, "stack_on", "on");
                     g.sset(1, 0, "stack_interval", "Oct + 5th");
                     g.multisample(2, 0, "Voice/WomenChoirAah.sfz");
                     g.oscLevel(1, 0.35f);
                     g.env(1, 1100.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "Sine", 0.09f);
                     g.mod("LFO 1", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "level"), 0.5f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     g.fx(kMain, FxShimmer, 0, 0.3f, {fxmap::expInv(8.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(19), 0.55f});
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Keys", "Felt Lullaby", "Osc 1: the felt piano; Osc 2: the lullaby wavetable softly underneath; wobbly tape echoes. A late-night upright. Wheel: more lullaby.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/FeltPiano.sfz");
                     g.wavetable(2, 0, "Moder/Evolving/Lullaby.wav", 0.2f);
                     g.oscLevel(2, 0.15f);
                     g.env(1, 0.5f, 3500.0f, 0.3f, 800.0f);
                     g.lfo(1, "Sine", 0.2f);
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     const int f = g.filter(kVoice, 0, "LP 12", 4500.0f, 0.0f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.25f);
                     g.fx(kMain, FxDelay, DelayTape, 0.2f, {0.5f, 0.35f, 0.3f, fxmap::divisionValue(10), 0.4f});
                     reverb(g, ReverbRoom, 0.25f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Glitched Harpsichord", "Osc 1: the harpsichord; Osc 2: the stutter wavetable stepped by Mod Seq 1, gated in by velocity. Baroque, broken. Wheel: more glitch.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/Harpsichord.sfz");
                     g.wavetable(2, 0, "Moder/Digital/Stutter.wav", 0.0f);
                     g.sset(2, 0, "level", 0.15f);
                     g.env(1, 0.5f, 2500.0f, 0.3f, 400.0f);
                     g.set(params::modSeqId(1, "division"), "1/32");
                     g.modSteps(1, {0.0f, 0.9f, 0.3f, 0.6f, 0.1f, 1.0f, 0.4f});
                     g.mod("Mod Seq 1", params::slotId(2, 0, "index"), 0.8f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.15f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.filter(kVoice, 0, "LP 12", 9000.0f, 0.0f);
                     delay(g, DelayPingPong, 0.15f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Saloon Tape", "Osc 1: the honky-tonk; Osc 2: vinyl dust; tape wow on the pitch and a slapback tape echo. A dusty saloon on cassette. Wheel: more dust.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/HonkyTonk.sfz");
                     g.noise(2, 0, "Dust", 0.4f);
                     g.oscLevel(2, 0.03f);
                     g.env(1, 0.5f, 3000.0f, 0.35f, 500.0f);
                     g.lfo(1, "Smooth Random", 0.6f);
                     g.mod("LFO 1", params::oscId(1, "fine"), 0.06f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.filter(kVoice, 0, "HP 12", 120.0f, 0.0f);
                     const int f = g.filter(kVoice, 0, "SP LP", 6000.0f, 0.0f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.2f);
                     g.fx(kMain, FxCompressor, CompPeak, 1.0f, {0.5f, 0.4f, 0.3f, 0.4f, 0.5f});
                     g.fx(kMain, FxDelay, DelayTape, 0.2f, {fxmap::expInv(110.0f, 10.0f, 2000.0f), 0.15f, 0.4f, 0.0f, 0.2f});
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Drawbar Overdrive", "Osc 1: the drawbar organ; Osc 2: the drawbar wavetable, pulled out by the wheel; overdriven and spun through a fast tremolo and chorus. Velocity: more drive.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/DrawbarOrgan.sfz");
                     g.wavetable(2, 0, "Moder/Basic/Drawbars.wav", 0.2f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 3.0f, 100.0f, 1.0f, 80.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.7f);
                     const int ds = g.dist(kVoice, 0, "Soft", 5.0f, 0.1f, -4.0f, 0.5f);
                     g.mod("Velocity", G::fxDest(kVoice, ds, "dist_drive"), 0.2f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     g.fx(kMain, FxTremolo, FxWaveSine, 0.35f, {fxmap::expInv(6.5f, 0.1f, 20.0f), 0.3f, 1.0f, 0.0f});
                     chorus(g, ChorusI_II, 0.4f);
                     reverb(g, ReverbRoom, 0.18f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Kalimba EP", "Osc 1: the FM tine piano; Osc 2: the kalimba wavetable, plucked harder with velocity. Half thumb piano, half Rhodes, phased. Wheel: more kalimba.",
                 [](G& g) {
                     g.multisample(1, 0, "Keys/FMTine.sfz");
                     g.wavetable(2, 0, "Moder/Acoustic/Kalimba.wav", 0.4f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 2500.0f, 0.35f, 500.0f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     g.filter(kVoice, 0, "LP 12", 8000.0f, 0.0f);
                     g.fx(kMain, FxPhaser, 1, 0.3f, {0.25f, 0.5f, 0.3f, 0.6f});
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Plucks", "Sympathetic Buzz", "Osc 1: a physical string in two courses on a buzzing jawari bridge; Osc 2: the buzz-bridge wavetable; a harmonic resonator for the sympathetic strings. Wheel: more buzz.",
                 [](G& g) {
                     g.physical(1, 0, "Pluck", "String", 0.7f, 0.65f, 0.08f, 0.1f, 0.7f);
                     g.physString(1, 0, "Buzz", 2, 0.4f, 0.25f, 0.2f);
                     g.wavetable(2, 0, "Moder/Acoustic/BuzzBridge.wav", 0.3f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 4000.0f, 1.0f, 900.0f);
                     g.env(2, 0.5f, 600.0f, 0.0f, 300.0f);
                     g.mod("Env 2", params::slotId(2, 0, "level"), 0.4f);
                     g.mod("Velocity", params::slotId(1, 0, "phys_force"), 0.3f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.6f);
                     g.insert(kVoice, 0, "Resonator", {{"rs_mode", 0.0f}, {"rs_decay", 2000.0f}, {"rs_bright", 0.55f}, {"mix", 0.25f}});
                     g.fx(kMain, FxCompressor, CompPeak, 1.0f, {0.45f, 0.45f, 0.2f, 0.45f, 0.5f});
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 62;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Plucks", "Steel Pan Drops", "Osc 1: the steel-drum wavetable; Osc 2: a struck modal resonator. Dotted ping-pong echoes. Wheel: harder mallets.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Acoustic/SteelDrum.wav", 0.3f);
                     g.physical(2, 0, "Strike", "Modal", 0.45f, 0.55f, 0.3f, 0.35f, 0.6f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 1200.0f, 0.0f, 500.0f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.35f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "phys_force"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.3f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.25f, {0.5f, 0.4f, 0.55f, fxmap::divisionValue(9), 0.0f});
                     reverb(g, ReverbPlate, 0.18f);
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Plucks", "Pizzicato Glitch", "Osc 1: string pizzicato; Osc 2: the downsample wavetable jumping at random each sixteenth; crushed a little. Wheel: more bits lost.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/Pizzicato.sfz");
                     g.wavetable(2, 0, "Moder/Digital/Downsample.wav", 0.2f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 900.0f, 0.0f, 300.0f);
                     g.lfo(1, "S&H", 4.0f, "1/16");
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.4f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     g.dist(kVoice, 0, "Crush", 4.0f, 0.3f, -2.0f, 0.25f);
                     g.fx(kMain, FxCompressor, CompPeak, 1.0f, {0.5f, 0.4f, 0.2f, 0.4f, 0.4f});
                     delay(g, DelayPingPong, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 64;
                 }});
    d.push_back({"Plucks", "Marimba Fold", "Osc 1: the marimba wavetable, folded harder the harder you play; Osc 2: a struck bar. Wooden, then metallic. Wheel: more fold.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Acoustic/Marimba.wav", 0.3f);
                     g.sset(1, 0, "warp_mode", "Fold");
                     g.sset(1, 0, "warp_amount", 0.0f);
                     g.physical(2, 0, "Strike", "Modal", 0.4f, 0.5f, 0.2f, 0.2f, 0.6f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 900.0f, 0.0f, 400.0f);
                     g.mod("Velocity", params::slotId(1, 0, "warp_amount"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "warp_amount"), 0.4f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     delay(g, DelayStereo, 0.15f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 64;
                 }});
    d.push_back({"Plucks", "Harp of Primes", "Osc 1: the prime-gaps wavetable; Osc 2: a physical string in three courses. A harp tuned by number theory into a shimmer. Wheel: further along the primes.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/PrimeGaps.wav", 0.1f);
                     g.physical(2, 0, "Pluck", "String", 0.6f, 0.6f, 0.15f, 0.0f, 0.6f);
                     g.physString(2, 0, "Flat", 3, 0.5f, 0.1f, 0.4f);
                     g.oscLevel(1, 0.6f);
                     g.env(1, 0.5f, 1800.0f, 0.0f, 900.0f);
                     g.env(2, 0.5f, 600.0f, 0.2f, 300.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.7f);
                     subtractive(g, "LP 12", 4500.0f, 0.1f, 0.3f);
                     g.fx(kMain, FxCompressor, CompPeak, 1.0f, {0.5f, 0.4f, 0.2f, 0.4f, 0.4f});
                     g.fx(kMain, FxShimmer, 0, 0.25f, {fxmap::expInv(5.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.6f});
                     g.testNote = 64;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Bells", "Tubular Storm", "Osc 1: the tubular bells; Osc 2: the stiff-bar wavetable; Osc 3: metallic noise. Into a long cosmos tail. Wheel: more storm.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/TubularBell.sfz");
                     g.wavetable(2, 0, "Moder/Metallic/StiffBar.wav", 0.3f);
                     g.oscLevel(2, 0.35f);
                     g.noise(3, 0, "Metallic", 0.5f);
                     g.sset(3, 0, "level", 0.0f);
                     g.env(1, 0.5f, 5000.0f, 0.0f, 3500.0f);
                     g.mod("Mod Wheel", params::slotId(3, 0, "level"), 0.08f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.3f);
                     g.fx(kMain, FxCosmos, 0, 0.35f, {0.7f, 0.2f, 0.1f, 0.5f, 0.6f});
                     g.testNote = 60;
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Bells", "Warped Music Box", "Osc 1: the music box; Osc 2: vinyl crackle; the pitch wobbling like a stretched tape, echoes on tape. Wheel: faster flutter.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/MusicBox.sfz");
                     g.multisample(2, 0, "Fx/VinylCrackle.sfz");
                     g.oscLevel(2, 0.1f);
                     g.env(1, 0.5f, 3000.0f, 0.0f, 2000.0f);
                     g.lfo(1, "Sine", 0.6f);
                     g.mod("LFO 1", params::oscId(1, "fine"), 0.06f, true);
                     g.lfo(3, "Smooth Random", 2.0f);
                     g.mod("LFO 3", params::oscId(1, "fine"), 0.05f, true);
                     const int f = g.filter(kVoice, 0, "SP LP", 5000.0f, 0.0f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.2f);
                     g.mod("Mod Wheel", params::lfoId(3, "rate"), 0.4f);
                     g.fx(kMain, FxDelay, DelayTape, 0.25f, {0.5f, 0.4f, 0.3f, fxmap::divisionValue(8), 0.3f});
                     reverb(g, ReverbRoom, 0.25f);
                     g.testNote = 79;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Temple Shift", "Osc 1: the temple bell; Osc 2: the anvil wavetable; a frequency shifter pulls the partials out of tune. Wheel: further shifted.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/TempleBell.sfz");
                     g.wavetable(2, 0, "Moder/Metallic/Anvil.wav", 0.2f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 4500.0f, 0.0f, 3000.0f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.4f);
                     const int ring = g.insert(kVoice, 0, "Ring", {{"ring_mode", 2.0f}, {"ring_track", 1.0f}, {"ring_hz", 7.0f}, {"mix", 0.3f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, ring, "mix"), 0.5f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testNote = 60;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Crystal Ladder", "Osc 1: a four-op FM bell on inharmonic ratios (1, 3.5, 7.1, 11.3); Osc 2: the crystal wavetable. Shimmer climbs two octaves. Wheel: more crystal.",
                 [](G& g) {
                     g.fm(1, 0, {{0, 1.0f, 1.0f, 3000.0f, 0.0f, 2500.0f}, {1, 3.5f, 0.45f, 1500.0f, 0.0f, 1200.0f, 0.0f, 0.0f, 0.5f},
                                 {2, 7.1f, 0.3f, 800.0f, 0.0f, 800.0f, 0.0f, 3.0f}, {3, 11.3f, 0.2f, 400.0f, 0.0f, 400.0f}},
                          {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}, {{1.0f, 2.0f, 0.6f}}, {{0.0f, 3.0f, 0.4f}}});
                     g.wavetable(2, 0, "Moder/Evolving/Crystal.wav", 0.3f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 3500.0f, 0.0f, 2500.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.4f);
                     g.fx(kMain, FxShimmer, 0, 0.3f, {fxmap::expInv(7.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(24), 0.55f});
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Bonang Circuit", "Osc 1: the bonang (Javanese gong-kettles); Osc 2: a console FM chip bell an octave up; dotted echoes. Wheel: brighter chip.",
                 [](G& g) {
                     g.multisample(1, 0, "Bells/Bonang.sfz");
                     g.chipFm(2, 0, FmChipModel::Console4, {{0, 2, 0, 31, 5, 10, 2, 6}, {1, 7, 32, 31, 9, 12, 2, 6}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.25f);
                     g.env(1, 0.5f, 2500.0f, 0.0f, 1500.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     const int f = g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.25f);
                     g.fx(kMain, FxDelay, DelayPingPong, 0.2f, {0.5f, 0.35f, 0.5f, fxmap::divisionValue(9), 0.0f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Strings", "Ponticello Fog", "Osc 1: strings sul ponticello; Osc 2: a granular cloud of the tremolo section, sprayed wide. Glassy and uneasy. Wheel: thicker fog.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/SulPonticello.sfz");
                     g.granular(2, 0, "Multisamples/Strings/Tremolo.sfz", {{"size", 180.0f}, {"density", 12.0f}, {"spray", 0.6f}, {"pan_rand", 1.0f}, {"pitch_rand", 0.3f}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 500.0f, 1000.0f, 1.0f, 1800.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.5f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Solina Dream", "Osc 1: the Solina string machine; Osc 2: seven Juno saws; through the I+II chorus and a slow phaser. Wheel: more saws.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/Solina.sfz");
                     g.basic(2, 0, "Saw", "Juno DCO");
                     g.unison(2, 0, 7, 16.0f, 1.0f);
                     g.oscLevel(2, 0.2f);
                     g.env(1, 300.0f, 800.0f, 1.0f, 1200.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     subtractive(g, "JN LP", 4500.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI_II, 0.45f);
                     g.fx(kMain, FxPhaser, 2, 0.3f, {0.1f, 0.6f, 0.3f, 0.6f});
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Cello Engine", "Osc 1: the solo cello; Osc 2: a physical bowed string, rosin harder with velocity and aftertouch. Legato with portamento. Wheel: vibrato.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/SoloCello.sfz");
                     g.physical(2, 0, "Bow", "String", 0.6f, 0.45f, 0.15f, 0.0f, 0.5f);
                     g.physString(2, 0, "Flat", 1, 0.7f, 0.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 120.0f, 600.0f, 1.0f, 600.0f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.mod("Aftertouch", params::slotId(2, 0, "phys_force"), 0.3f);
                     vibratoWheel(g, 1, 0.12f);
                     g.mod("LFO 2", params::oscId(2, "fine"), 0.12f, true);
                     subtractive(g, "LP 12", 4000.0f, 0.0f, 0.0f);
                     g.set(params::voiceMode, "Legato");
                     g.set(params::glideTime, 90.0f);
                     reverb(g, ReverbVintageHall, 0.3f);
                     g.testNote = 48;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Strings", "Spectral Orchestra", "Osc 1: the orchestral strings resynthesised, harmonized and combed; Osc 2: the full section dry. Macro 1: more comb. Wheel: more harmonizing.",
                 [](G& g) {
                     g.spectral(1, 0, "Multisamples/Strings/Orchestral.sfz", {{"play", 0.0f}, {"speed", 0.5f}, {"stereo", 1.0f}},
                                {{"Harmonize", 0.0f, 1.0f, 0.0f, 1.0f, 0.5f, 0.3f}, {"Comb", 0.0f, 1.0f, 0.2f, 1.0f, 0.3f, 0.4f}});
                     g.multisample(2, 0, "Strings/FullStrings.sfz");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 400.0f, 1000.0f, 1.0f, 1500.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "level"), 0.3f);
                     g.mod("Macro 1", params::slotId(2, 0, "level"), -0.4f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.35f, 0.65f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Strings", "Harmonics Lattice", "Osc 1: string harmonics; Osc 2: the glass-bow wavetable an octave up, scanned slowly; shimmer above. Flageolet heaven. Wheel: more glass.",
                 [](G& g) {
                     g.multisample(1, 0, "Strings/Harmonics.sfz");
                     g.wavetable(2, 0, "Moder/Acoustic/GlassBow.wav", 0.2f);
                     g.unison(2, 0, 3, 8.0f, 1.0f);
                     g.set(params::oscId(2, "octave"), 1.0f);
                     g.oscLevel(2, 0.2f);
                     g.env(1, 400.0f, 1000.0f, 1.0f, 2000.0f);
                     g.lfo(1, "Sine", 0.1f);
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.3f, true);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.mod("Velocity", params::slotId(2, 0, "index"), 0.2f);
                     g.fx(kMain, FxShimmer, 0, 0.3f, {fxmap::expInv(8.0f, 0.5f, 60.0f), 0.45f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.5f});
                     g.testNote = 67;
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Brass", "French Horn Dusk", "Osc 1: the French horn; Osc 2: the muted-horn wavetable opening with Env 2; a hall at sunset. Wheel: brassier.",
                 [](G& g) {
                     g.multisample(1, 0, "Wind/FrenchHorn.sfz");
                     g.wavetable(2, 0, "Moder/Acoustic/MutedHorn.wav", 0.1f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 40.0f, 600.0f, 0.9f, 400.0f);
                     g.env(2, 60.0f, 800.0f, 0.3f, 400.0f);
                     g.mod("Env 2", params::slotId(2, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.5f);
                     subtractive(g, "LP 12", 2200.0f, 0.0f, 0.25f);
                     reverb(g, ReverbVintageHall, 0.35f, 0.65f);
                     g.testNote = 55;
                 }});
    d.push_back({"Brass", "Trombone Slide", "Osc 1: the trombone, every note slid into from the last; Osc 2: the brass cycle an octave down. Mono. Wheel: vibrato.",
                 [](G& g) {
                     g.multisample(1, 0, "Wind/Trombone.sfz");
                     g.waveform(2, 0, "Moder/Cycles/Brass.wav");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.2f);
                     g.env(1, 20.0f, 500.0f, 0.9f, 250.0f);
                     g.env(2, 30.0f, 600.0f, 0.4f, 300.0f);
                     vibratoWheel(g, 1, 0.15f);
                     g.mod("LFO 2", params::oscId(2, "fine"), 0.15f, true);
                     subtractive(g, "LP 12", 2000.0f, 0.0f, 0.3f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 180.0f);
                     g.set("voice_glide_always", "on");
                     reverb(g, ReverbRoom, 0.22f);
                     g.testNote = 48;
                 }});
    d.push_back({"Brass", "Poly Brass Stab", "Osc 1: the poly brass; Osc 2: three OB-style saws; a snappy JP-8 lowpass blat on every note. Eighties stabs. Wheel: brighter.",
                 [](G& g) {
                     g.multisample(1, 0, "Synth/PolyBrass.sfz");
                     g.basic(2, 0, "Saw", "OB SEM");
                     g.unison(2, 0, 3, 12.0f, 0.8f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 8.0f, 400.0f, 0.7f, 250.0f);
                     g.env(2, 5.0f, 250.0f, 0.2f, 200.0f);
                     subtractive(g, "JP-8 LP 24", 900.0f, 0.15f, 0.5f);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbPlate, 0.2f);
                     g.testNote = 60;
                 }});
    d.push_back({"Brass", "Muted Trumpet Noir", "Osc 1: the muted trumpet; Osc 2: the vox-o cycle as a growl underneath; smoky tape echo and plate. Wheel: the growl opens.",
                 [](G& g) {
                     g.multisample(1, 0, "Wind/MutedTrumpet.sfz");
                     g.waveform(2, 0, "Moder/Cycles/VoxO.wav");
                     g.sset(2, 0, "level", 0.1f);
                     g.env(1, 15.0f, 500.0f, 0.85f, 300.0f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     const int fm = g.insert(kVoice, 0, "Formant", {{"fm_vowel", 3.0f}, {"fm_sharp", 0.4f}, {"mix", 0.25f}});
                     g.mod("Mod Wheel", G::fxDest(kVoice, fm, "fm_vowel"), -0.4f);
                     const int f = g.filter(kVoice, 0, "LP 12", 3500.0f, 0.0f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.25f);
                     vibratoWheel(g, 1, 0.08f);
                     g.fx(kMain, FxDelay, DelayTape, 0.2f, {0.5f, 0.35f, 0.3f, fxmap::divisionValue(10), 0.3f});
                     reverb(g, ReverbPlate, 0.25f);
                     g.testNote = 62;
                 }});
    d.push_back({"Brass", "Warp Section", "Osc 1: the CZ saw wavetable bent by a warp Env 2 opens; Osc 2: the brass section. A synth-brass hybrid, squashed. Wheel: more bend.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Synthesis/CZSaw.wav", 0.3f);
                     g.unison(1, 0, 3, 10.0f, 0.8f);
                     g.sset(1, 0, "warp_mode", "Bend +");
                     g.sset(1, 0, "warp_amount", 0.1f);
                     g.multisample(2, 0, "Wind/BrassSection.sfz");
                     g.oscLevel(1, 0.4f);
                     g.env(1, 25.0f, 500.0f, 0.85f, 300.0f);
                     g.env(2, 40.0f, 600.0f, 0.25f, 300.0f);
                     g.mod("Env 2", params::slotId(1, 0, "warp_amount"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "warp_amount"), 0.35f);
                     subtractive(g, "SM LP", 1800.0f, 0.1f, 0.35f);
                     g.fx(kMain, FxSquash, 0, 0.35f, {0.45f, 0.5f, 0.5f, 0.9f, 0.5f, 0.5f, 0.55f, 0.5f, 0.5f, 0.5f, 0.5f});
                     reverb(g, ReverbVintageHall, 0.22f);
                     g.testNote = 60;
                 }});

    d.push_back({"Arps", "Converge Bells", "Osc 1: the additive-bell wavetable; Osc 2: a two-op FM bell. The arpeggio converges from both ends of the chord over two octaves. Wheel: brighter.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Synthesis/AdditiveBell.wav", 0.2f);
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 900.0f, 0.0f, 600.0f}, {1, 3.5f, 0.35f, 400.0f, 0.0f, 300.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 400.0f, 0.0f, 300.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "index"), 0.2f);
                     g.set(params::arpSeqId(1, "arp"), "Converge");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.fx(kMain, FxShimmer, 0, 0.25f, {fxmap::expInv(5.0f, 0.5f, 60.0f), 0.35f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.6f});
                     g.testNote = 67;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Hypersaw Gate", "Osc 1: the hypersaw; Osc 2: a sine sub. A trance-gate sequence with rests and octave jumps, Mod Seq 1 accenting the filter. Wheel: opens up.",
                 [](G& g) {
                     g.multisample(1, 0, "Synth/HyperSaw.sfz");
                     g.basic(2, 0, "Sine");
                     g.set(params::oscId(2, "octave"), -1.0f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 180.0f, 0.6f, 80.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.set(params::arpSeqId(1, "gate"), 0.6f);
                     g.arpSteps(1, {0, 0, 12, R, 0, 7, R, 12, 0, R, 0, 12, 7, R, 0, 3});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     g.env(2, 0.5f, 150.0f, 0.1f, 80.0f);
                     const int f = subtractive(g, "JP-8 LP 24", 1500.0f, 0.25f, 0.35f);
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.modSteps(1, {1.0f, 0.2f, 0.5f, 0.2f, 0.8f, 0.2f, 0.4f, 0.6f});
                     g.mod("Mod Seq 1", G::fxDest(kVoice, f, "cutoff"), 0.2f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 9.0f);
                     reverb(g, ReverbPlate, 0.15f);
                     g.testNote = 57;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Collatz Machine", "Osc 1: the Collatz wavetable, a new step every sixteenth; Osc 2: a SID pulse. Random order with a 70 % chance per step. Wheel: wilder steps.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Misc/Collatz.wav", 0.0f);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Pulse");
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 220.0f, 0.0f, 120.0f);
                     g.set(params::modSeqId(1, "division"), "1/16");
                     g.modSteps(1, {0.0f, 0.25f, 0.75f, 0.5f, 1.0f, 0.125f, 0.625f});
                     g.mod("Mod Seq 1", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.4f);
                     g.set(params::arpSeqId(1, "arp"), "Random");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "chance"), 0.7f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.filter(kVoice, 0, "6581 LP", 4000.0f, 0.3f);
                     delay(g, DelayStereo, 0.25f, 0.4f, 6.0f);
                     g.testNote = 60;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Rubber Bounce", "Osc 1: the rubber mono bass; Osc 2: a SID triangle. Down the chord in swung eighths, the filter snapping on every step. Wheel: more snap.",
                 [](G& g) {
                     g.multisample(1, 0, "Bass/RubberMono.sfz");
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Triangle");
                     g.oscLevel(2, 0.3f);
                     g.env(1, 0.5f, 300.0f, 0.0f, 120.0f);
                     g.env(2, 0.5f, 160.0f, 0.0f, 100.0f);
                     g.set(params::arpSeqId(1, "arp"), "Down");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/8");
                     g.set(params::arpSeqId(1, "swing"), 0.35f);
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     const int f = g.filter(kVoice, 0, "MS LP", 900.0f, 0.45f, 0.1f, 0.5f);
                     g.mod("Env 2", G::fxDest(kVoice, f, "cutoff"), 0.4f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, f, "res"), 0.3f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.15f);
                     delay(g, DelayTape, 0.2f, 0.3f, 8.0f);
                     g.testNote = 48;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Kalimba Cascade", "Osc 1: the kalimba wavetable; Osc 2: a struck modal bar. Up and down three octaves in swung sixteenths into a shimmer. Wheel: brighter tines.",
                 [](G& g) {
                     g.wavetable(1, 0, "Moder/Acoustic/Kalimba.wav", 0.3f);
                     g.physical(2, 0, "Strike", "Modal", 0.35f, 0.55f, 0.25f, 0.15f, 0.55f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 350.0f, 0.0f, 200.0f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "index"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.set(params::arpSeqId(1, "arp"), "Up & Down");
                     g.set(params::arpSeqId(1, "octaves"), 3.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.set(params::arpSeqId(1, "swing"), 0.25f);
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.fx(kMain, FxShimmer, 0, 0.22f, {fxmap::expInv(4.0f, 0.5f, 60.0f), 0.35f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.6f});
                     g.testNote = 64;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"FX", "Shepard Ascent", "Osc 1: the Shepard riser, endlessly climbing; Osc 2: the spiral wavetable turning with a slow saw LFO. Wide cosmos. Wheel: faster spiral.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/ShepardRiser.sfz");
                     g.wavetable(2, 0, "Moder/Evolving/Spiral.wav", 0.0f);
                     g.unison(2, 0, 4, 14.0f, 1.0f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 400.0f, 1000.0f, 1.0f, 2500.0f);
                     g.lfo(1, "Saw Up", 0.15f);
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 1.0f);
                     g.mod("Mod Wheel", params::lfoId(1, "rate"), 0.4f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     g.fx(kMain, FxCosmos, 0, 0.4f, {0.6f, 0.4f, 0.1f, 0.6f, 0.6f});
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"FX", "Teleporter", "Osc 1: the teleport sweep; Osc 2: a SID pulse diving two octaves on every note; a ring modulator over the bus. Wheel: longer dive.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/Teleport.sfz");
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Tri + Pulse");
                     g.oscLevel(2, 0.3f);
                     g.env(1, 1.0f, 1500.0f, 0.6f, 1200.0f);
                     g.env(3, 0.0f, 600.0f, 0.0f, 300.0f);
                     g.mod("Env 3", params::oscPitchId(2), 0.5f);
                     g.mod("Mod Wheel", params::envId(3, "decay"), 0.4f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.15f);
                     g.fx(kMain, FxRingMod, FxWaveSine, 0.25f, {fxmap::expInv(330.0f, 20.0f, 5000.0f), 0.3f, fxmap::expInv(2.0f, 0.05f, 20.0f), 0.5f});
                     delay(g, DelayPingPong, 0.25f, 0.45f, 6.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"FX", "Machine Room", "Osc 1: the machine hum; Osc 2: the gravel texture stepped by Mod Seq 1; a band-pass on the beat. Industrial ambience. Wheel: the band-pass sings.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/MachineHum.sfz");
                     g.wavetable(2, 0, "Moder/Texture/Gravel.wav", 0.2f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 300.0f, 1000.0f, 1.0f, 1500.0f);
                     g.set(params::modSeqId(1, "division"), "1/8");
                     g.modSteps(1, {1.0f, 0.2f, 0.6f, 0.1f, 0.9f, 0.3f, 0.5f, 0.0f});
                     g.mod("Mod Seq 1", params::slotId(2, 0, "index"), 0.6f);
                     const int f = g.filter(kVoice, 0, "SM BP", 1200.0f, 0.4f);
                     g.mod("Mod Seq 1", G::fxDest(kVoice, f, "cutoff"), 0.25f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, f, "res"), 0.4f);
                     g.mod("Velocity", G::fxDest(kVoice, f, "cutoff"), 0.15f);
                     g.fx(kMain, FxDelay, DelayTape, 0.25f, {0.5f, 0.5f, 0.35f, fxmap::divisionValue(8), 0.4f});
                     reverb(g, ReverbRoom, 0.3f);
                     g.testNote = 48;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"FX", "Glitch Storm", "Osc 1: the glitch stutter; Osc 2: the scramble wavetable jumping at random thirty-second notes; bit-crushed. Wheel: more crush.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/GlitchStutter.sfz");
                     g.wavetable(2, 0, "Moder/Digital/Scramble.wav", 0.3f);
                     g.oscLevel(2, 0.35f);
                     g.env(1, 1.0f, 1000.0f, 0.8f, 500.0f);
                     g.lfo(1, "S&H", 8.0f, "1/32");
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.5f, true);
                     g.mod("LFO 1", params::slotId(2, 0, "pan"), 0.6f, true);
                     const int cr = g.dist(kVoice, 0, "Crush", 4.0f, 0.3f, -3.0f, 0.3f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, cr, "mix"), 0.6f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     delay(g, DelayPingPong, 0.2f, 0.4f, 9.0f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"FX", "Ocean Organ", "Osc 1: ocean waves; Osc 2: the organ-pipe wavetable, swelling with the tide (slow LFO). A sea organ in the cosmos. Wheel: higher tide.",
                 [](G& g) {
                     g.multisample(1, 0, "Fx/OceanWaves.sfz");
                     g.wavetable(2, 0, "Moder/Acoustic/OrganPipe.wav", 0.2f);
                     g.unison(2, 0, 3, 8.0f, 1.0f);
                     g.sset(2, 0, "level", 0.15f);
                     g.env(1, 1000.0f, 1500.0f, 1.0f, 3000.0f);
                     g.lfo(1, "Sine", 0.12f);
                     g.mod("LFO 1", params::slotId(2, 0, "level"), 0.15f);
                     g.mod("LFO 1", params::slotId(2, 0, "index"), 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.mod("Velocity", params::slotId(1, 0, "level"), 0.2f);
                     g.filter(kVoice, 0, "LP 12", 5000.0f, 0.0f);
                     g.fx(kMain, FxCosmos, 0, 0.4f, {0.7f, 0.4f, 0.1f, 0.6f, 0.5f});
                     g.testNote = 48;
                     g.testSeconds = 3.0f;
                 }});

    // WAVECHAIN, SET 2: two per category on the set-4 one-shots, chains with synced steps, per-step pan, pinned
    // (non key-tracked) steps and loop ranges, beside other slot types ----------------------------------------
    d.push_back({"Bass", "Cajon Sub", "Osc 1: a WaveChain that knocks a cajon, then drops into an FM bass an octave down; Osc 2: the FM-bass single cycle. A bass with a box drum in its attack. Wheel: brighter.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Cajon.sfz", "OneShots/Pitched/FmBass.sfz"}, {{0, 0.05f, 0.0f, 0.8f}, {1, 1.0f, -12.0f, 1.0f, 0.3f}}, "Once");
                     g.waveform(2, 0, "Moder/Cycles/FMBass.wav");
                     g.sset(2, 0, "octave", -1.0f);
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 700.0f, 0.7f, 180.0f);
                     g.env(2, 0.5f, 220.0f, 0.0f, 150.0f);
                     subtractive(g, "MG LP 24", 700.0f, 0.2f, 0.35f);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 30.0f);
                     g.testNote = 36;
                 }});
    d.push_back({"Bass", "Udu Drop", "Osc 1: a WaveChain from an udu bloop through a muted guitar into a sub drop; Osc 2: the upright bass. Earthy, round and short. Wheel: more growl.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Udu.sfz", "OneShots/Pitched/MutedGuitar.sfz", "OneShots/Pitched/SubDrop.sfz"},
                                 {{0, 0.08f, 0.0f, 0.7f}, {1, 0.12f, -12.0f, 1.0f, 0.2f}, {2, 1.0f, 0.0f, 0.9f, 0.3f}}, "Once");
                     g.multisample(2, 0, "Bass/Upright.sfz");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 0.5f, 900.0f, 0.5f, 200.0f);
                     g.env(2, 0.5f, 300.0f, 0.0f, 150.0f);
                     subtractive(g, "LP 24", 900.0f, 0.15f, 0.3f);
                     const int dr = g.dist(kVoice, 0, "Soft", 3.0f, 0.0f, 0.0f, 0.3f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, dr, "mix"), 0.6f);
                     g.testNote = 36;
                 }});

    d.push_back({"Leads", "Harmonica Run", "Osc 1: a WaveChain from a harmonica scoop into a looping clarinet sustain; Osc 2: a hollow pulse. A reedy, breathing lead. Wheel: vibrato.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Harmonica.sfz", "OneShots/Pitched/Clarinet.sfz"},
                                 {{0, 0.2f}, {1, 0.5f, 0.0f, 0.9f, 0.4f}, {0, 0.5f, 0.0f, 0.7f, 0.4f}});
                     g.chainLoop(1, 0, 1, 2);
                     g.basic(2, 0, "Pulse", "Curtis 3340");
                     g.oscLevel(2, 0.25f);
                     g.env(1, 12.0f, 400.0f, 0.9f, 250.0f);
                     subtractive(g, "LP 12", 4000.0f, 0.1f, 0.0f);
                     vibratoWheel(g);
                     g.set(params::voiceMode, "Mono");
                     g.set(params::glideTime, 60.0f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 67;
                 }});
    d.push_back({"Leads", "Coin Hero", "Osc 1: a WaveChain that blips a coin, then stutters a chip pluck in synced sixteenths; Osc 2: a SID pulse. A level-up lead. Wheel: crunchier.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/CoinBlip.sfz", "OneShots/Pitched/ChipPluck.sfz"},
                                 {{0, 0.1f, 0.0f, 0.5f}, {1, 0.1f}, {1, 0.1f, 12.0f, 0.7f}, {1, 0.1f, 7.0f, 0.8f}}, "Loop");
                     g.chainSync(1, 0, {2.0f, 1.0f, 1.0f, 1.0f});
                     g.chainLoop(1, 0, 1, 3);
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Pulse");
                     g.oscLevel(2, 0.4f);
                     g.env(1, 0.5f, 300.0f, 0.8f, 150.0f);
                     g.filter(kVoice, 0, "6581 LP", 5000.0f, 0.2f);
                     const int cr = g.dist(kVoice, 0, "Crush", 3.0f, 0.3f, -2.0f, 0.0f);
                     g.mod("Mod Wheel", G::fxDest(kVoice, cr, "mix"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "level"), 0.2f);
                     g.set(params::voiceMode, "Mono");
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     g.testNote = 72;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"Pads", "Harmonium Mist", "Osc 1: a WaveChain ping-ponging harmonium, a hum and accordion with long crossfades; Osc 2: a granular cloud of the hummed choir. Wheel: more cloud.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Harmonium.sfz", "OneShots/Pitched/VocalHum.sfz", "OneShots/Pitched/Accordion.sfz"},
                                 {{0, 1.0f, 0.0f, 1.0f, 0.9f}, {1, 1.0f, 0.0f, 0.9f, 0.9f}, {2, 1.0f, 0.0f, 0.8f, 0.9f}}, "Ping-Pong");
                     g.chainSteps(1, 0, params::StPan, {-0.4f, 0.0f, 0.4f});
                     g.unison(1, 0, 3, 8.0f, 1.0f);
                     g.granular(2, 0, "Multisamples/Voice/ChoirMmm.sfz", {{"size", 250.0f}, {"density", 8.0f}, {"spray", 0.3f}, {"pan_rand", 0.7f}});
                     g.oscLevel(2, 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.env(1, 900.0f, 1500.0f, 0.9f, 2500.0f);
                     subtractive(g, "LP 12", 3000.0f, 0.0f, 0.0f);
                     chorus(g, ChorusI_II, 0.35f);
                     reverb(g, ReverbVintageHall, 0.45f, 0.7f);
                     g.testSeconds = 3.0f;
                 }});
    d.push_back({"Pads", "Hang Cloud", "Osc 1: a WaveChain looping hang drum, crotale and a mark-tree glissando, panned around; Osc 2: a spectral freeze of the nebula pad. Into a shimmer. Wheel: more nebula.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/HangDrum.sfz", "OneShots/Pitched/Crotale.sfz", "OneShots/Fixed/MarkTree.sfz"},
                                 {{0, 1.0f, 0.0f, 1.0f, 0.5f}, {1, 0.8f, 12.0f, 0.5f, 0.5f}, {0, 1.0f, 7.0f, 0.8f, 0.5f}, {2, 1.2f, 0.0f, 0.3f, 0.6f}});
                     g.chainSteps(1, 0, params::StPan, {0.0f, -0.6f, 0.3f, 0.6f});
                     g.spectral(2, 0, "Multisamples/Pads/Nebula.sfz", {{"play", 0.0f}, {"speed", 0.3f}, {"stereo", 1.0f}});
                     g.oscLevel(2, 0.35f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.env(1, 300.0f, 2000.0f, 1.0f, 3500.0f);
                     g.fx(kMain, FxShimmer, 0, 0.3f, {fxmap::expInv(8.0f, 0.5f, 60.0f), 0.4f, fxmap::shimmerSemisValue(12), fxmap::shimmerSemisValue(7), 0.6f});
                     g.testSeconds = 3.5f;
                 }});

    d.push_back({"Keys", "Bark and Reed", "Osc 1: a WaveChain that barks a driven FM tine, then settles on a reed piano; Osc 2: the tine EP. Velocity barks harder. Wheel: auto-pan.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/EpBark.sfz", "OneShots/Pitched/ReedPiano.sfz"}, {{0, 0.08f}, {1, 2.0f, 0.0f, 0.9f, 0.3f}}, "Once");
                     g.multisample(2, 0, "Keys/TineEP.sfz");
                     g.oscLevel(2, 0.6f);
                     g.mod("Velocity", params::slotId(1, 0, "level"), 0.3f);
                     g.env(1, 0.5f, 2500.0f, 0.0f, 400.0f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     g.lfo(1, "Sine", 5.0f);
                     g.lset(1, "amount", 0.0f);
                     g.mod("LFO 1", params::slotId(1, 0, "pan"), 0.4f, true);
                     g.mod("LFO 1", params::slotId(2, 0, "pan"), -0.5f, true);
                     g.mod("Mod Wheel", params::lfoId(1, "amount"), 1.0f);
                     chorus(g, ChorusI, 0.3f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Keys", "Toy Box Piano", "Osc 1: a WaveChain striking a toy piano, a music box an octave up behind it; Osc 2: a small struck modal bar. Nursery keys with a wobble. Wheel: wobble.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/ToyPiano.sfz", "OneShots/Pitched/MusicBox.sfz"}, {{0, 0.12f}, {1, 1.5f, 12.0f, 0.5f, 0.3f}}, "Once");
                     g.physical(2, 0, "Strike", "Modal", 0.4f, 0.65f, 0.25f, 0.25f, 0.6f);
                     g.oscLevel(2, 0.35f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.3f);
                     g.env(1, 0.5f, 1800.0f, 0.0f, 500.0f);
                     g.lfo(2, "Sine", 4.5f);
                     g.lset(2, "amount", 0.0f);
                     g.mod("LFO 2", params::oscId(1, "fine"), 0.15f, true);
                     g.mod("Mod Wheel", params::lfoId(2, "amount"), 1.0f);
                     delay(g, DelayTape, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 67;
                 }});

    d.push_back({"Plucks", "Mbira Ripple", "Osc 1: a WaveChain rippling mbira, balafon and mbira up a fifth and an octave in synced sixteenths; Osc 2: the kalimba wavetable. One key, a buzzing figure. Wheel: brighter tines.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Mbira.sfz", "OneShots/Pitched/Balafon.sfz"},
                                 {{0, 0.1f}, {1, 0.1f, 7.0f, 0.8f}, {0, 0.1f, 12.0f, 0.7f}, {1, 0.8f, 0.0f, 0.6f}}, "Once");
                     g.chainSync(1, 0, {1.0f, 1.0f, 1.0f, 4.0f});
                     g.chainSteps(1, 0, params::StPan, {0.0f, -0.4f, 0.4f, 0.0f});
                     g.wavetable(2, 0, "Moder/Acoustic/Kalimba.wav", 0.2f);
                     g.oscLevel(2, 0.3f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "index"), 0.6f);
                     g.env(1, 0.5f, 1500.0f, 0.0f, 500.0f);
                     g.filter(kVoice, 0, "LP 12", 7000.0f, 0.0f);
                     delay(g, DelayPingPong, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testNote = 62;
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Plucks", "Zither Strum", "Osc 1: a WaveChain strumming a zither up a major chord, left to right; Osc 2: a paired physical string. Every key a strum. Wheel: wider pairs.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Zither.sfz"},
                                 {{0, 0.04f, 0.0f, 0.9f}, {0, 0.04f, 4.0f, 0.8f}, {0, 0.04f, 7.0f, 0.8f}, {0, 1.5f, 12.0f, 0.7f}}, "Once");
                     g.chainSteps(1, 0, params::StPan, {-0.6f, -0.2f, 0.2f, 0.6f});
                     g.physical(2, 0, "Pluck", "String", 0.55f, 0.6f, 0.12f, 0.05f, 0.7f);
                     g.physString(2, 0, "Flat", 2, 0.4f, 0.1f, 0.2f);
                     g.oscLevel(2, 0.8f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "phys_spread"), 0.5f);
                     g.mod("Velocity", params::slotId(2, 0, "phys_force"), 0.25f);
                     g.env(1, 0.5f, 3000.0f, 0.0f, 700.0f);
                     reverb(g, ReverbPlate, 0.25f);
                     g.testNote = 60;
                     g.testSeconds = 1.0f;
                 }});

    d.push_back({"Bells", "Agogo Chapel", "Osc 1: a WaveChain ringing a crotale, a pinned agogo and the crotale an octave up; Osc 2: the handbells. Bright and ceremonial. Wheel: longer ring.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Crotale.sfz", "OneShots/Fixed/Agogo.sfz"},
                                 {{0, 0.15f}, {1, 0.15f, 0.0f, 0.4f}, {0, 2.5f, 12.0f, 0.6f, 0.3f}}, "Once");
                     g.multisample(2, 0, "Bells/Handbell.sfz");
                     g.oscLevel(2, 0.5f);
                     g.env(1, 0.5f, 3000.0f, 0.0f, 1800.0f);
                     g.mod("Mod Wheel", params::envId(1, "release"), 0.4f);
                     g.mod("Velocity", params::slotId(1, 0, "level"), 0.2f);
                     reverb(g, ReverbVintageHall, 0.4f);
                     g.testNote = 72;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Bells", "Crystal Steps", "Osc 1: a WaveChain looping crystal plucks through a pentatonic figure in synced eighths, panned; Osc 2: a two-op FM bell. Hold for a music box. Wheel: brighter.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/CrystalPluck.sfz"},
                                 {{0, 0.25f}, {0, 0.25f, 7.0f, 0.8f}, {0, 0.25f, 12.0f, 0.7f}, {0, 0.25f, 9.0f, 0.8f}, {0, 0.25f, 4.0f, 0.7f}, {0, 0.25f, 14.0f, 0.6f}});
                     g.chainSync(1, 0, {2.0f, 2.0f, 2.0f, 2.0f, 2.0f, 2.0f});
                     g.chainSteps(1, 0, params::StPan, {0.0f, 0.5f, -0.5f, 0.3f, -0.3f, 0.6f});
                     g.fm(2, 0, {{0, 1.0f, 1.0f, 1200.0f, 0.0f, 800.0f}, {1, 3.5f, 0.3f, 500.0f, 0.0f, 400.0f}}, {{{0.0f, 6.0f, 1.0f}}, {{0.0f, 1.0f, 1.0f}}});
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 2000.0f, 0.8f, 1500.0f);
                     g.env(2, 0.5f, 600.0f, 0.3f, 600.0f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.2f);
                     delay(g, DelayPingPong, 0.2f, 0.35f, 6.0f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testNote = 72;
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Strings", "Pizzicato Ostinato", "Osc 1: a WaveChain looping pizzicato, spiccato and a plucked one-shot in synced eighths; Osc 2: chamber strings swelling underneath. Wheel: more section.",
                 [](G& g) {
                     g.waveChain(1, 0, {"Multisamples/Strings/Pizzicato.sfz", "Multisamples/Strings/Spiccato.sfz", "OneShots/Pitched/Pizz.sfz"},
                                 {{0, 0.25f}, {1, 0.25f, 7.0f, 0.7f}, {2, 0.25f, 12.0f, 0.7f}, {1, 0.25f, 7.0f, 0.6f}});
                     g.chainSync(1, 0, {2.0f, 2.0f, 2.0f, 2.0f});
                     g.multisample(2, 0, "Strings/ChamberStrings.sfz");
                     g.oscLevel(2, 0.25f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.env(1, 5.0f, 800.0f, 1.0f, 600.0f);
                     g.filter(kVoice, 0, "LP 12", 6000.0f, 0.0f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testNote = 55;
                     g.testSeconds = 2.5f;
                 }});
    d.push_back({"Strings", "Bowed Zither", "Osc 1: a WaveChain from a zither pluck into the sul tasto strings; Osc 2: a bowed physical string. A plucked onset that blooms into a soft section. Wheel: vibrato.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/Zither.sfz", "Multisamples/Strings/SulTasto.sfz"}, {{0, 0.2f}, {1, 3.0f, 0.0f, 1.0f, 0.6f}}, "Once");
                     g.physical(2, 0, "Bow", "String", 0.6f, 0.45f, 0.2f, 0.0f, 0.5f);
                     g.oscLevel(2, 0.3f);
                     g.env(1, 5.0f, 600.0f, 1.0f, 1000.0f);
                     subtractive(g, "LP 12", 5000.0f, 0.0f, 0.0f);
                     vibratoWheel(g, 1, 0.08f);
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 3.0f;
                 }});

    d.push_back({"Brass", "Brass Bellows", "Osc 1: a WaveChain blowing an FM brass attack into a looping accordion sustain; Osc 2: the brass section. Brass with a squeezebox body. Wheel: brighter.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/FmBrass.sfz", "OneShots/Pitched/Accordion.sfz"}, {{0, 0.3f}, {1, 0.8f, 0.0f, 0.8f, 0.4f}});
                     g.chainLoop(1, 0, 1, 1);
                     g.multisample(2, 0, "Wind/BrassSection.sfz");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 20.0f, 400.0f, 0.9f, 350.0f);
                     g.env(2, 40.0f, 500.0f, 0.5f, 300.0f);
                     subtractive(g, "LP 24", 1800.0f, 0.1f, 0.35f);
                     vibratoWheel(g, 1, 0.06f);
                     reverb(g, ReverbPlate, 0.2f);
                 }});
    d.push_back({"Brass", "Stab Section", "Osc 1: a WaveChain hitting a detuned saw stab with an FM brass an octave up behind it; Osc 2: the poly brass. Squashed and punchy. Wheel: opens up.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/SawStab.sfz", "OneShots/Pitched/FmBrass.sfz"}, {{0, 0.15f}, {1, 0.8f, 12.0f, 0.4f, 0.2f}}, "Once");
                     g.multisample(2, 0, "Synth/PolyBrass.sfz");
                     g.oscLevel(2, 0.6f);
                     g.env(1, 2.0f, 500.0f, 0.5f, 250.0f);
                     g.env(2, 2.0f, 300.0f, 0.2f, 200.0f);
                     subtractive(g, "JP-8 LP 24", 2000.0f, 0.15f, 0.35f);
                     g.fx(kMain, FxSquash, 0, 0.35f, {0.45f, 0.5f, 0.5f, 0.9f, 0.5f, 0.5f, 0.55f, 0.5f, 0.5f, 0.5f, 0.5f});
                     reverb(g, ReverbRoom, 0.2f);
                 }});

    d.push_back({"Arps", "Djembe Circle", "Hold a chord: an up-down arpeggio in sixteenths, each step a WaveChain of a djembe slap and a balafon pinned to C; Osc 2: a sine body that follows. Wheel: more balafon.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Djembe.sfz", "OneShots/Pitched/Balafon.sfz", "OneShots/Pitched/Marimba.sfz"},
                                 {{0, 0.04f, 0.0f, 0.6f}, {1, 0.05f, 0.0f, 0.4f}, {2, 0.5f}}, "Once");
                     g.chainSteps(1, 0, params::StKeyTrack, {1.0f, 0.0f, 1.0f}); // the balafon stays on C4 as a drone tick
                     g.basic(2, 0, "Sine");
                     g.oscLevel(2, 0.35f);
                     g.mod("Mod Wheel", params::slotId(1, 0, "level"), 0.2f);
                     g.env(1, 0.5f, 220.0f, 0.0f, 120.0f);
                     g.set(params::arpSeqId(1, "arp"), "Up & Down");
                     g.set(params::arpSeqId(1, "octaves"), 2.0f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.set(params::arpSeqId(1, "swing"), 0.2f);
                     g.arpSteps(1, {0});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     delay(g, DelayPingPong, 0.2f, 0.3f, 6.0f);
                     reverb(g, ReverbRoom, 0.2f);
                     g.testSeconds = 2.0f;
                 }});
    d.push_back({"Arps", "Chip Coins", "A one-finger sequence on a WaveChain of chip plucks with a coin blip every other step; Osc 2: a SID triangle. Bonus stage music. Wheel: filter.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Pitched/ChipPluck.sfz", "OneShots/Fixed/CoinBlip.sfz"}, {{0, 0.1f}, {1, 0.3f, 0.0f, 0.3f}}, "Once");
                     g.slot(2, 0, "SID");
                     g.sset(2, 0, "vco64_wave", "Triangle");
                     g.oscLevel(2, 0.35f);
                     g.env(1, 0.5f, 250.0f, 0.0f, 120.0f);
                     g.env(2, 0.5f, 150.0f, 0.0f, 100.0f);
                     subtractive(g, "6581 LP", 2500.0f, 0.2f, 0.3f);
                     g.set(params::arpSeqId(1, "division"), "1/16");
                     g.arpSteps(1, {0, 7, 12, 7, 0, R, 4, 7, 12, 16, 12, R, 7, 4, 0, R});
                     g.mod("Arp Seq 1", params::envGateId(1), 1.0f);
                     g.mod("Arp Seq 1", params::envGateId(2), 1.0f);
                     delay(g, DelayStereo, 0.2f, 0.3f, 6.0f);
                     g.testNote = 60;
                     g.testSeconds = 2.0f;
                 }});

    d.push_back({"FX", "Storm Front", "Osc 1: a WaveChain rolling thunder into whooshes and back with long fades; Osc 2: the rain loop; Osc 3: brown noise wind. Hold for weather. Wheel: more rain.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Thunder.sfz", "OneShots/Fixed/Whoosh.sfz"},
                                 {{0, 3.0f, 0.0f, 1.0f, 0.4f}, {1, 1.2f, 0.0f, 0.6f, 0.5f}, {1, 1.2f, -5.0f, 0.5f, 0.5f}});
                     g.chainSteps(1, 0, params::StPan, {0.0f, -0.6f, 0.6f});
                     g.multisample(2, 0, "Fx/RainLoop.sfz");
                     g.oscLevel(2, 0.4f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.4f);
                     g.noise(3, 0, "Brown", 0.2f);
                     g.oscLevel(3, 0.1f);
                     g.env(1, 200.0f, 1000.0f, 1.0f, 2500.0f);
                     reverb(g, ReverbVintageHall, 0.4f, 0.7f);
                     g.testNote = 60;
                     g.testSeconds = 4.0f;
                 }});
    d.push_back({"FX", "Sonar Station", "Osc 1: a WaveChain pinging sonar, a ratchet, a vibraslap and a cuica in synced quarters; Osc 2: the static texture wavetable. A submarine control room. Wheel: more static.",
                 [](G& g) {
                     g.waveChain(1, 0, {"OneShots/Fixed/Sonar.sfz", "OneShots/Fixed/Ratchet.sfz", "OneShots/Fixed/Vibraslap.sfz", "OneShots/Fixed/Cuica.sfz"},
                                 {{0, 0.5f}, {1, 0.5f, 0.0f, 0.5f}, {2, 0.5f, 0.0f, 0.5f}, {3, 0.5f, 0.0f, 0.6f}});
                     g.chainSync(1, 0, {8.0f, 4.0f, 4.0f, 4.0f});
                     g.chainSteps(1, 0, params::StPan, {0.0f, -0.5f, 0.5f, 0.2f});
                     g.wavetable(2, 0, "Moder/Texture/Static.wav", 0.3f);
                     g.oscLevel(2, 0.15f);
                     g.mod("Mod Wheel", params::slotId(2, 0, "level"), 0.3f);
                     g.env(1, 1.0f, 1000.0f, 1.0f, 1500.0f);
                     g.filter(kVoice, 0, "SM BP", 1800.0f, 0.2f);
                     g.fx(kMain, FxDelay, DelayTape, 0.3f, {0.5f, 0.45f, 0.4f, fxmap::divisionValue(8), 0.4f});
                     reverb(g, ReverbVintageHall, 0.35f);
                     g.testSeconds = 3.0f;
                 }});
    // Phase distortion: two lines of warped cosines, their DCW envelopes doing what a filter would elsewhere
    {
        using moder::PdSettings;
        constexpr int Saw = 0, Square = 1, Pulse = 2, DoubleSine = 3, SawPulse = 4, ResoSaw = 5, ResoTri = 6, ResoTrap = 7, None = -1;
        const auto flat = pdEnv({{99, 0}}, -1);
        (void)ResoTri;
        d.push_back({"Bass", "Reso Thump", "Phase distortion resonant saw: the DCW sweeps the resonance down from the top on every note, no filter. Velocity and the wheel open it.",
                     [=](G& g) {
                         PdSettings v;
                         v.lines[0] = pdLine(ResoSaw, None, flat, pdEnv({{99, 92}, {62, 30}, {50, 0}}, 1), pdEnv({{99, 99}, {75, 0}}, 0), 3, 2);
                         g.pd(1, 0, v);
                         g.basic(1, 1, "Sine");
                         g.sset(1, 1, "octave", -1.0f);
                         g.sset(1, 1, "level", 0.45f);
                         g.set(params::oscId(1, "octave"), -1.0f);
                         g.env(1, 0.0f, 0.0f, 1.0f, 140.0f);
                         g.mod("Velocity", params::slotId(1, 0, "pd_warp"), 0.2f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), 0.35f);
                         g.set(params::voiceMode, "Mono");
                         g.set(params::glideTime, 30.0f);
                         g.testNote = 36;
                     }});
        d.push_back({"Keys", "Phase Piano", "A saw and a detuned double sine on two phase distortion lines, the DCW and DCA decaying together like a struck string. Velocity: brighter.",
                     [=](G& g) {
                         PdSettings v;
                         v.lineMode = moder::kPdLine12;
                         v.detuneFine = 5;
                         v.lines[0] = pdLine(Saw, None, flat, pdEnv({{99, 75}, {48, 25}, {35, 5}}, -1), pdEnv({{99, 99}, {50, 72}, {28, 0}}, -1), 5, 4);
                         v.lines[1] = pdLine(DoubleSine, None, flat, pdEnv({{99, 50}, {40, 10}}, -1), pdEnv({{99, 90}, {45, 60}, {26, 0}}, -1), 5, 4);
                         g.pd(1, 0, v);
                         g.env(1, 0.0f, 0.0f, 1.0f, 900.0f);
                         g.mod("Velocity", params::slotId(1, 0, "pd_warp"), 0.3f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), -0.3f);
                         chorus(g, ChorusI, 0.3f);
                         reverb(g, ReverbRoom, 0.15f);
                     }});
        d.push_back({"Pads", "Line Choir", "Square and double sine alternating on two detuned phase distortion lines; the DCW rises slowly while held, a delayed vibrato. Wheel: more warp.",
                     [=](G& g) {
                         PdSettings v;
                         v.lineMode = moder::kPdLine11;
                         v.detuneFine = 9;
                         v.vibWave = 0;
                         v.vibDelay = 45;
                         v.vibRate = 55;
                         v.vibDepth = 18;
                         v.lines[0] = pdLine(Square, DoubleSine, flat, pdEnv({{45, 20}, {22, 55}, {40, 0}}, 1), pdEnv({{42, 99}, {50, 0}}, 0), 2, 0);
                         g.pd(1, 0, v);
                         g.env(1, 0.0f, 0.0f, 1.0f, 2500.0f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), 0.4f);
                         chorus(g, ChorusI, 0.4f);
                         reverb(g, ReverbVintageHall, 0.3f, 0.6f);
                     }});
        d.push_back({"Leads", "Trap Sweep", "Phase distortion trapezoid resonance with a pitch blip at the start; the DCW climbs to a nasal peak. Mono with glide. Wheel: resonance up.",
                     [=](G& g) {
                         PdSettings v;
                         v.vibDelay = 30;
                         v.vibRate = 62;
                         v.vibDepth = 20;
                         v.lines[0] = pdLine(ResoTrap, None, pdEnv({{99, 10}, {70, 0}}, -1), pdEnv({{55, 70}, {30, 45}, {60, 0}}, 1), pdEnv({{99, 99}, {68, 0}}, 0), 4, 0);
                         g.pd(1, 0, v);
                         g.env(1, 0.0f, 0.0f, 1.0f, 300.0f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), 0.35f);
                         g.mod("Velocity", params::slotId(1, 0, "pd_warp"), 0.15f);
                         g.set(params::voiceMode, "Legato");
                         g.set(params::glideTime, 60.0f);
                         delay(g, DelayStereo, 0.2f, 0.3f);
                     }});
        d.push_back({"Bells", "Ring Glass", "Two phase distortion lines a twelfth apart, ring-modulated: a double sine and a pulse make clangy glass partials that ring out. Velocity: brighter.",
                     [=](G& g) {
                         PdSettings v;
                         v.lineMode = moder::kPdLine12;
                         v.ring = true;
                         v.detuneOctave = 1;
                         v.detuneNote = 7;
                         v.detuneFine = 3;
                         v.lines[0] = pdLine(DoubleSine, None, flat, pdEnv({{99, 40}, {30, 10}}, -1), pdEnv({{99, 99}, {24, 0}}, -1), 0, 3);
                         v.lines[1] = pdLine(Pulse, None, flat, pdEnv({{99, 60}, {40, 15}}, -1), pdEnv({{99, 99}, {34, 0}}, -1), 0, 3);
                         g.pd(1, 0, v);
                         g.env(1, 0.0f, 0.0f, 1.0f, 3000.0f);
                         g.mod("Velocity", params::slotId(1, 0, "pd_warp"), 0.25f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), -0.4f);
                         reverb(g, ReverbPlate, 0.3f, 0.6f);
                     }});
        d.push_back({"Brass", "PD Section", "Two detuned phase distortion saws with a swelling DCW, like a brass filter opening, and a saw-pulse octave for bite. Velocity: harder attack.",
                     [=](G& g) {
                         PdSettings v;
                         v.lineMode = moder::kPdLine12;
                         v.detuneOctave = 1;
                         v.detuneFine = 8;
                         v.vibDelay = 50;
                         v.vibRate = 50;
                         v.vibDepth = 10;
                         v.lines[0] = pdLine(Saw, None, flat, pdEnv({{68, 85}, {45, 62}, {55, 0}}, 1), pdEnv({{80, 99}, {60, 0}}, 0), 3, 1);
                         v.lines[1] = pdLine(SawPulse, None, flat, pdEnv({{60, 60}, {45, 40}, {55, 0}}, 1), pdEnv({{78, 70}, {60, 0}}, 0), 3, 1);
                         g.pd(1, 0, v);
                         g.env(1, 0.0f, 0.0f, 1.0f, 400.0f);
                         g.mod("Velocity", params::slotId(1, 0, "pd_warp"), 0.25f);
                         g.mod("Mod Wheel", params::slotId(1, 0, "pd_warp"), 0.3f);
                         chorus(g, ChorusI, 0.25f);
                         reverb(g, ReverbRoom, 0.15f);
                     }});
    }

    return d;
}

void listParameters() {
    ModerProcessor p;
    for (auto* param : p.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*>(param)) {
            const auto range = r->getNormalisableRange();
            std::printf("%-36s %10g .. %-10g default %s\n", r->getParameterID().toRawUTF8(), double(range.start), double(range.end),
                        r->getText(r->getDefaultValue(), 64).toRawUTF8());
        }
}

} // namespace

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI juce;
    if (argc < 2) {
        std::fprintf(stderr, "usage: moder_patchgen <out dir> [name filter] | --list\n");
        return 2;
    }
    if (juce::String(argv[1]) == "--list") {
        listParameters();
        return 0;
    }
    const juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile(argv[1]);
    constexpr double kTargetDb = -20.0; // RMS of the test chord

    auto defs = patches();
    if (argc >= 3) { // only the patches whose name contains one of argv[2]'s comma-separated parts (to (re)generate a few)
        const auto parts = juce::StringArray::fromTokens(argv[2], ",", "");
        defs.erase(std::remove_if(defs.begin(), defs.end(),
                                  [&](const Def& d) {
                                      for (const auto& part : parts)
                                          if (part.isNotEmpty() && juce::String(d.name).containsIgnoreCase(part.trim()))
                                              return false;
                                      return true;
                                  }),
                   defs.end());
    }
    std::map<juce::String, int> perCategory;
    for (const auto& def : defs) {
        auto p = std::make_unique<ModerProcessor>();
        p->setRateAndBufferSizeDetails(kRate, kBlock);
        p->prepareToPlay(kRate, kBlock);
        G g{*p, def.name, def.category, def.description, {}};
        g.unityLane1();
        def.build(g);
        g.applyOscLevels();
        waitForSources(g);

        // Level match: scale the volumes of the lanes that leave the voice (before the buses' effects) so the test
        // chord sits at the target RMS with peaks under -1 dBFS; a lane stops at full volume (a few passes: random
        // phases and sample-and-hold make each render a little different)
        std::vector<juce::String> outLanes;
        for (int lane = 0; lane < params::kNumLanes; ++lane) {
            const int choice = juce::roundToInt(g.p.state().getRawParameterValue(params::laneId(kVoice, lane, "out"))->load());
            if (params::laneOutputValue(choice) < 0) // (a lane feeding another lane is scaled there)
                outLanes.push_back(params::laneId(kVoice, lane, "volume"));
        }
        float gain = 0.0f; // dB applied in total
        double rms2 = 0.0, peak2 = 0.0;
        for (int pass = 0; pass < 3; ++pass) {
            const auto [rms, peak] = measure(*p, g.testNote, g.testSeconds);
            if (rms > 100.0 || rms < -80.0)
                die(g.name + juce::String::formatted(": broken output (rms %.1f dB)", rms));
            const float delta = juce::jlimit(-40.0f, 12.0f, static_cast<float>(std::min(kTargetDb - rms, -1.0 - peak)));
            const float factor = juce::Decibels::decibelsToGain(delta);
            for (const auto& id : outLanes) {
                const float v = g.p.state().getRawParameterValue(id)->load();
                g.set(id, juce::jlimit(0.0f, 1.0f, std::round(v * factor * 1000.0f) / 1000.0f));
            }
            gain += delta;
            if (pass == 2)
                std::tie(rms2, peak2) = measure(*p, g.testNote, g.testSeconds);
        }

        const auto file = out.getChildFile(def.category).getChildFile(juce::String(def.name) + ModerProcessor::kPatchExtension);
        if (!p->savePatch(file, def.name, def.category, def.description))
            die("could not write " + file.getFullPathName());
        ++perCategory[def.category];
        std::printf("%-8s %-22s rms %6.1f dB  peak %6.1f dB  lanes %+5.1f dB  (%lld bytes)\n", def.category, def.name, rms2, peak2,
                    double(gain), static_cast<long long>(file.getSize()));
    }
    std::printf("%d patches in %d categories -> %s\n", static_cast<int>(defs.size()), static_cast<int>(perCategory.size()),
                out.getFullPathName().toRawUTF8());
    return 0;
}
