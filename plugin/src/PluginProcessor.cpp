#include "PluginProcessor.h"

#include "ModDestinations.h"
#include "Parameters.h"
#include "PluginEditor.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <cmath>

namespace {

constexpr const char* kPresetPrefix = "@presets/";

// Log-frequency range lo..hi Hz (knob travel is even per octave).
juce::NormalisableRange<float> hzRange(float lo, float hi) {
    const float ratio = std::log(hi / lo);
    return {lo, hi, [lo, ratio](float, float, float v) { return lo * std::exp(ratio * v); },
            [lo, ratio](float, float, float hz) { return std::log(std::max(hz, lo) / lo) / ratio; }};
}

// Log range lo..hi (even travel per ratio), for non-Hz values (ratios, LFO rates).
juce::NormalisableRange<float> logRange(float lo, float hi) { return hzRange(lo, hi); }

juce::String hzText(float hz) {
    return hz >= 1000.0f ? juce::String(hz / 1000.0f, hz >= 10000.0f ? 1 : 2) + " kHz" : juce::String(juce::roundToInt(hz)) + " Hz";
}

float hzFromText(const juce::String& t) {
    const float v = t.getFloatValue();
    return t.containsIgnoreCase("k") ? v * 1000.0f : v;
}

using Attr = juce::AudioParameterFloatAttributes;

// Same time ranges / formatting as aptum: milliseconds, 0..10 s, skewed around 400 ms.
juce::NormalisableRange<float> timeRange(float minMs = 0.0f) {
    juce::NormalisableRange<float> r{minMs, 10000.0f};
    r.setSkewForCentre(400.0f);
    return r;
}

Attr timeAttr() {
    return Attr()
        .withStringFromValueFunction([](float ms, int) {
            if (ms < 10.0f)
                return juce::String(ms, 1) + " ms";
            if (ms < 1000.0f)
                return juce::String(juce::roundToInt(ms)) + " ms";
            return juce::String(ms / 1000.0f, 2) + " s";
        })
        .withValueFromStringFunction([](const juce::String& s) {
            auto v = s.getFloatValue();
            return s.trim().endsWithIgnoreCase("s") && !s.trim().endsWithIgnoreCase("ms") ? v * 1000.0f : v;
        });
}

Attr percentAttr() {
    return Attr()
        .withStringFromValueFunction([](float v, int) { return juce::String(juce::roundToInt(v * 100.0f)) + " %"; })
        .withValueFromStringFunction([](const juce::String& s) { return s.getFloatValue() / 100.0f; });
}

juce::String signedInt(int v) { return (v > 0 ? "+" : "") + juce::String(v); }

// "C", "L 30", "R 100"
juce::String panText(float v) {
    const int pct = juce::roundToInt(v * 100.0f);
    return pct == 0 ? juce::String("C") : (pct < 0 ? "L " : "R ") + juce::String(std::abs(pct));
}

// Basic shapes: Pulse is the saw table played as saw(p) - saw(p + width). A non-ideal model adds its
// pitch-banded analog table (the pulse uses the model's linear PulseSaw core).
struct BasicSource {
    const moder::Wavetable* table;
    float pulseWidth;
    const moder::AnalogTable* analog;
};
BasicSource basicSource(int shape, float width, int model) {
    using moder::AnalogShape;
    using moder::Waveform;
    const auto m = static_cast<moder::AnalogModel>(juce::jlimit(0, static_cast<int>(moder::AnalogModel::Count) - 1, model));
    switch (shape) {
    case params::ShapeSine:
        return {&moder::builtinWavetable(Waveform::Sine), 0.0f, moder::analogTable(m, AnalogShape::Sine)};
    case params::ShapePulse:
        return {&moder::builtinWavetable(Waveform::Saw), juce::jlimit(0.01f, 0.99f, width), moder::analogTable(m, AnalogShape::PulseSaw)};
    case params::ShapeTriangle:
        return {&moder::builtinWavetable(Waveform::Triangle), 0.0f, moder::analogTable(m, AnalogShape::Triangle)};
    default:
        return {&moder::builtinWavetable(Waveform::Saw), 0.0f, moder::analogTable(m, AnalogShape::Saw)};
    }
}

} // namespace

// An automation slot: 0..1 for the host, named after the insert setting it drives ("A1 Osc 1 LP 24 (1)
// Cutoff", or "A1 (unassigned)"). The name changes with the assignment; the host is told to re-read it.
class ModerProcessor::AutomationParameter final : public juce::AudioParameterFloat {
public:
    explicit AutomationParameter(int index)
        : juce::AudioParameterFloat(juce::ParameterID{params::autoId(index), 3}, "A" + juce::String(index + 1),
                                    juce::NormalisableRange<float>{0.0f, 1.0f}, 0.0f),
          index_(index) {}

    juce::String getName(int maximumLength) const override {
        const juce::ScopedLock lock(nameLock_);
        return label_.substring(0, maximumLength);
    }
    void setLabel(const juce::String& what) {
        const juce::ScopedLock lock(nameLock_);
        label_ = "A" + juce::String(index_ + 1) + " " + (what.isEmpty() ? juce::String("(unassigned)") : what);
    }

private:
    const int index_;
    juce::CriticalSection nameLock_;
    juce::String label_ = "A" + juce::String(index_ + 1) + " (unassigned)";
};

ModerProcessor::ModerProcessor()
    : AudioProcessor(BusesProperties()
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Out 3/4", juce::AudioChannelSet::stereo(), false)
                         .withOutput("Out 5/6", juce::AudioChannelSet::stereo(), false)
                         .withOutput("Out 7/8", juce::AudioChannelSet::stereo(), false)),
      apvts_(*this, nullptr, "MODER", createLayout()) {
    auto raw = [this](const juce::String& id) {
        auto* v = apvts_.getRawParameterValue(id);
        jassert(v != nullptr);
        return v;
    };

    for (int o = 1; o <= params::kNumOscs; ++o) {
        auto& op = osc_[static_cast<size_t>(o - 1)];
        op.octave = raw(params::oscId(o, "octave"));
        op.semitones = raw(params::oscId(o, "semi"));
        op.fine = raw(params::oscId(o, "fine"));
        op.ampEnv = raw(params::oscAmpEnvId(o));
    }
    for (int key = 0; key < params::kNumSlotKeys; ++key) {
        auto& p = slots_[static_cast<size_t>(key)];
        p.type = raw(params::keyId(key, "type"));
        p.lanes = raw(params::keyId(key, "lanes"));
        for (int l = 0; l < params::kNumLanes; ++l)
            p.sends[static_cast<size_t>(l)] = raw(params::slotSendId(params::keyOsc(key), params::keySlot(key), l));
        p.shape = raw(params::keyId(key, "shape"));
        p.index = raw(params::keyId(key, "index"));
        p.level = raw(params::keyId(key, "level"));
        p.model = raw(params::keyId(key, "model"));
        p.pan = raw(params::keyId(key, "pan"));
        p.octave = raw(params::keyId(key, "octave"));
        p.semitones = raw(params::keyId(key, "semitones"));
        p.phase = raw(params::keyId(key, "phase"));
        p.width = raw(params::keyId(key, "width"));
        p.unison = raw(params::keyId(key, "unison"));
        p.detune = raw(params::keyId(key, "detune"));
        p.blend = raw(params::keyId(key, "blend"));
        p.spread = raw(params::keyId(key, "spread"));
        p.stackOn = raw(params::keyId(key, "stack_on"));
        p.stack = raw(params::keyId(key, "stack"));
        p.stackInterval = raw(params::keyId(key, "stack_interval"));
        p.stackDirection = raw(params::keyId(key, "stack_direction"));
        p.stackAssign = raw(params::keyId(key, "stack_assign"));
        p.detuneCurve = raw(params::keyId(key, "detune_curve"));
        p.phaseRand = raw(params::keyId(key, "unison_phase"));
        for (int w = 0; w < moder::kNumWarpStages; ++w) {
            p.warpMode[static_cast<size_t>(w)] = raw(params::warpModeId(key, w));
            p.warpAmount[static_cast<size_t>(w)] = raw(params::warpAmountId(key, w));
            p.warpSecond[static_cast<size_t>(w)] = raw(params::warpSecondId(key, w));
            p.warpSource[static_cast<size_t>(w)] = raw(params::warpSourceId(key, w));
        }
        p.oversample = raw(params::keyId(key, "oversample"));
        p.noiseType = raw(params::keyId(key, "noise_type"));
        p.noiseTone = raw(params::keyId(key, "noise_tone"));
        p.noiseKeyTrack = raw(params::keyId(key, "noise_keytrack"));
        p.fmAmount = raw(params::keyId(key, "fm_amount"));
        p.fmFeedback = raw(params::keyId(key, "fm_feedback"));
        p.vcoWave = raw(params::keyId(key, "vco64_wave"));
        p.vcoRing = raw(params::keyId(key, "vco64_ring"));
        p.vcoRingSemis = raw(params::keyId(key, "vco64_ring_semis"));
        p.vcoRingMode = raw(params::keyId(key, "vco64_ring_mode"));
        p.vcoRingHz = raw(params::keyId(key, "vco64_ring_hz"));
        p.vcoVoices = raw(params::keyId(key, "vco64_voices"));
        p.vcoDetune = raw(params::keyId(key, "vco64_detune"));
        p.vcoArp = raw(params::keyId(key, "vco64_arp"));
        p.vcoArpSpeed = raw(params::keyId(key, "vco64_arp_speed"));
        p.physExciter = raw(params::keyId(key, "phys_exciter"));
        p.physResonator = raw(params::keyId(key, "phys_resonator"));
        p.physDecay = raw(params::keyId(key, "phys_decay"));
        p.physTone = raw(params::keyId(key, "phys_tone"));
        p.physPosition = raw(params::keyId(key, "phys_position"));
        p.physMaterial = raw(params::keyId(key, "phys_material"));
        p.physForce = raw(params::keyId(key, "phys_force"));
        p.physBody = raw(params::keyId(key, "phys_body"));
        p.physTension = raw(params::keyId(key, "phys_tension"));
        p.physSpread = raw(params::keyId(key, "phys_spread"));
        p.physBridge = raw(params::keyId(key, "phys_bridge"));
        p.physCourses = raw(params::keyId(key, "phys_courses"));
        p.pdWarp = raw(params::keyId(key, "pd_warp"));
    }
    for (int path = 0; path < params::kNumPaths; ++path) {
        auto& pp = paths_[static_cast<size_t>(path)];
        for (int lane = 0; lane < params::kNumLanes; ++lane) {
            auto& lp = pp.lanes[static_cast<size_t>(lane)];
            lp.volume = raw(params::laneId(path, lane, "volume"));
            lp.pan = raw(params::laneId(path, lane, "pan"));
            lp.output = raw(params::laneId(path, lane, "out"));
        }
    }
    for (int bus = 0; bus < params::kNumFxBuses; ++bus) {
        auto& bp = buses_[static_cast<size_t>(bus)];
        bp.volume = raw(params::busId(bus, "volume"));
        bp.pan = raw(params::busId(bus, "pan"));
        if (bus != params::kMainBus)
            bp.output = raw(params::busId(bus, "out"));
    }
    for (int path = 0; path < params::kNumPaths; ++path) {
        auto& pp = paths_[static_cast<size_t>(path)];
        for (int k = 0; k < moder::kInsertsPerPath; ++k) {
            auto& ip = pp.inserts[static_cast<size_t>(k)];
            auto& v = fx_[static_cast<size_t>(path)][static_cast<size_t>(k)].v;
            auto f = [&v](int field) { return &v[static_cast<size_t>(field)]; };
            ip.kind = f(params::FieldKind);
            ip.filterType = f(params::FieldFilter);
            ip.cutoff = f(params::FieldCutoff);
            ip.res = f(params::FieldRes);
            ip.drive = f(params::FieldDrive);
            ip.keyTrack = f(params::FieldKeyTrack);
            ip.shaperMode = f(params::FieldShaperMode);
            ip.smooth = f(params::FieldSmooth);
            ip.floor = f(params::FieldFloor);
            ip.pre = f(params::FieldPre);
            ip.post = f(params::FieldPost);
            ip.mix = f(params::FieldMix);
            ip.distMode = f(params::FieldDistMode);
            ip.distDrive = f(params::FieldDistDrive);
            ip.distShape = f(params::FieldDistShape);
            ip.distOut = f(params::FieldDistOut);
            ip.ringMode = f(params::FieldRingMode);
            ip.ringTrack = f(params::FieldRingTrack);
            ip.ringRatio = f(params::FieldRingRatio);
            ip.ringHz = f(params::FieldRingHz);
            ip.resMode = f(params::FieldResMode);
            ip.resTune = f(params::FieldResTune);
            ip.resDecay = f(params::FieldResDecay);
            ip.resBright = f(params::FieldResBright);
            ip.flRate = f(params::FieldFlRate);
            ip.flDepth = f(params::FieldFlDepth);
            ip.flDelay = f(params::FieldFlDelay);
            ip.flFeedback = f(params::FieldFlFeedback);
            ip.fmVowel = f(params::FieldFmVowel);
            ip.fmShift = f(params::FieldFmShift);
            ip.fmSharp = f(params::FieldFmSharp);
        }
    }

    fieldTemplates_ = makeInsertFieldTemplates();
    fmTemplates_ = makeFmFieldTemplates();
    fmVoiceTemplates_ = makeFmVoiceTemplates();
    clearFm();
    clearSpectral();
    clearWaveChain();
    clearGranular();
    clearVco64Tables();
    clearPd();
    clearInserts();
    clearBusFx();
    for (int i = 0; i < params::kNumAutomationSlots; ++i) {
        autoParams_[static_cast<size_t>(i)] = dynamic_cast<AutomationParameter*>(apvts_.getParameter(params::autoId(i)));
        autoTarget_[static_cast<size_t>(i)].store(-1);
    }

    warpPoller_.startTimerHz(30);

    for (int e = 1; e <= params::kNumEnvs; ++e) {
        auto& ep = envs_[static_cast<size_t>(e - 1)];
        ep.attack = raw(params::envId(e, "attack"));
        ep.hold = raw(params::envId(e, "hold"));
        ep.decay = raw(params::envId(e, "decay"));
        ep.sustain = raw(params::envId(e, "sustain"));
        ep.release = raw(params::envId(e, "release"));
        ep.amount = raw(params::envId(e, "amount"));
        ep.attackCurve = raw(params::envId(e, "attack_curve"));
        ep.decayCurve = raw(params::envId(e, "decay_curve"));
        ep.releaseCurve = raw(params::envId(e, "release_curve"));
    }
    for (int l = 1; l <= params::kNumLfos; ++l) {
        auto& lp = lfos_[static_cast<size_t>(l - 1)];
        lp.shape = raw(params::lfoId(l, "shape"));
        lp.rate = raw(params::lfoId(l, "rate"));
        lp.sync = raw(params::lfoId(l, "sync"));
        lp.division = raw(params::lfoId(l, "division"));
        lp.trigger = raw(params::lfoId(l, "trigger"));
        lp.phase = raw(params::lfoId(l, "phase"));
        lp.delay = raw(params::lfoId(l, "delay"));
        lp.fade = raw(params::lfoId(l, "fade"));
        lp.smooth = raw(params::lfoId(l, "smooth"));
        lp.amount = raw(params::lfoId(l, "amount"));
        lp.global = raw(params::lfoId(l, "global"));
    }
    for (int q = 1; q <= params::kNumModSeqs; ++q) {
        auto& sp = modSeqs_[static_cast<size_t>(q - 1)];
        sp.pattern = raw(params::modSeqId(q, "pattern"));
        modSeqPatternParams_[static_cast<size_t>(q - 1)] = apvts_.getParameter(params::modSeqId(q, "pattern"));
        sp.cc = raw(params::modSeqId(q, "cc"));
        sp.length = raw(params::modSeqId(q, "length"));
        sp.rate = raw(params::modSeqId(q, "rate"));
        sp.sync = raw(params::modSeqId(q, "sync"));
        sp.division = raw(params::modSeqId(q, "division"));
        sp.trigger = raw(params::modSeqId(q, "trigger"));
        sp.swing = raw(params::modSeqId(q, "swing"));
        sp.glide = raw(params::modSeqId(q, "glide"));
        sp.amount = raw(params::modSeqId(q, "amount"));
        sp.gate = raw(params::modSeqId(q, "gate"));
    }
    for (int q = 1; q <= params::kNumEnvSeqs; ++q) {
        auto& ep = envSeqs_[static_cast<size_t>(q - 1)];
        ep.pattern = raw(params::envSeqId(q, "pattern"));
        envSeqPatternParams_[static_cast<size_t>(q - 1)] = apvts_.getParameter(params::envSeqId(q, "pattern"));
        ep.cc = raw(params::envSeqId(q, "cc"));
        ep.mode = raw(params::envSeqId(q, "mode"));
        ep.rate = raw(params::envSeqId(q, "rate"));
        ep.sync = raw(params::envSeqId(q, "sync"));
        ep.division = raw(params::envSeqId(q, "division"));
        ep.trigger = raw(params::envSeqId(q, "trigger"));
        ep.amount = raw(params::envSeqId(q, "amount"));
        ep.bipolar = raw(params::envSeqId(q, "bipolar"));
    }
    for (int q = 1; q <= params::kNumArpSeqs; ++q) {
        auto& sp = arpSeqs_[static_cast<size_t>(q - 1)];
        sp.arp = raw(params::arpSeqId(q, "arp"));
        sp.octaves = raw(params::arpSeqId(q, "octaves"));
        sp.repeats = raw(params::arpSeqId(q, "repeats"));
        sp.chance = raw(params::arpSeqId(q, "chance"));
        sp.pattern = raw(params::arpSeqId(q, "pattern"));
        arpSeqPatternParams_[static_cast<size_t>(q - 1)] = apvts_.getParameter(params::arpSeqId(q, "pattern"));
        sp.cc = raw(params::arpSeqId(q, "cc"));
        sp.length = raw(params::arpSeqId(q, "length"));
        sp.rate = raw(params::arpSeqId(q, "rate"));
        sp.sync = raw(params::arpSeqId(q, "sync"));
        sp.division = raw(params::arpSeqId(q, "division"));
        sp.trigger = raw(params::arpSeqId(q, "trigger"));
        sp.swing = raw(params::arpSeqId(q, "swing"));
        sp.gate = raw(params::arpSeqId(q, "gate"));
    }
    for (int m = 0; m < params::kNumModSlots; ++m) {
        auto& mp = modSlots_[static_cast<size_t>(m)];
        mp.source = raw(params::modId(m, "src"));
        mp.amount = raw(params::modId(m, "amt"));
        mp.bipolar = raw(params::modId(m, "bipolar"));
        mp.on = raw(params::modId(m, "on"));
    }
    for (int m = 0; m < moder::kNumMacros; ++m)
        macros_[static_cast<size_t>(m)] = raw(params::macroId(m));
    voiceMode_ = raw(params::voiceMode);
    glideTime_ = raw(params::glideTime);
    glideAlways_ = raw(params::glideAlways);
    loadModSeqPatternsFromState(); // the defaults
    loadArpSeqPatternsFromState();
    loadEnvSeqPatternsFromState();
    for (auto& s : uiVoices_.arpSeqStep)
        s.store(-1, std::memory_order_relaxed);
    for (auto& s : uiVoices_.envSeqPos)
        s.store(-1.0f, std::memory_order_relaxed);
    // The Init patch, what patches are stored against. Taken after one load, so it holds what loading normalises
    // into the state (e.g. the default insert curves) and a reloaded patch saves back unchanged.
    initState_ = createStateXml();
    applyStateXml(*initState_);
    initState_ = createStateXml();
}

moder::AhdsrEnvelope::Parameters ModerProcessor::EnvParams::read() const {
    moder::AhdsrEnvelope::Parameters e;
    e.attack = attack->load() * 0.001f; // ms -> s
    e.hold = hold->load() * 0.001f;
    e.decay = decay->load() * 0.001f;
    e.sustain = sustain->load();
    e.release = release->load() * 0.001f;
    e.attackCurve = attackCurve->load();
    e.decayCurve = decayCurve->load();
    e.releaseCurve = releaseCurve->load();
    return e;
}

// The settings of one insert, as unregistered parameters (ids = field names, in params::InsertField order):
// they give the store its ranges, defaults, value texts and choices.
std::vector<std::unique_ptr<juce::RangedAudioParameter>> ModerProcessor::makeInsertFieldTemplates() {
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> out;
    const auto percent = percentAttr();
    const auto hzAttr = Attr().withStringFromValueFunction([](float v, int) { return hzText(v); })
                            .withValueFromStringFunction([](const String& t) { return hzFromText(t); });
    const auto dbAttr = Attr().withStringFromValueFunction([](float v, int) { return (v > 0.04f ? "+" : "") + String(v, 1) + " dB"; });
    const auto signedPct = Attr().withStringFromValueFunction([](float v, int) {
                                     const int pct = roundToInt(v * 100.0f);
                                     return (pct > 0 ? "+" : "") + String(pct) + " %";
                                 }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 100.0f; });
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"kind", 1}, "Type", params::insertKinds, params::KindOff));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"mix", 1}, "Mix", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        // filter
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"filter", 1}, "Filter Type", params::filterTypes,
                                                          params::kDefaultFilterType));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"cutoff", 1}, "Cutoff", hzRange(20.0f, 20000.0f), 2000.0f, hzAttr));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"res", 1}, "Resonance", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"drive", 1}, "Drive", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"keytrack", 1}, "Key Track", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        // shaper
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"shaper_mode", 1}, "Shaper Mode", params::shaperModes, 0));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"smooth", 1}, "Shaper Smooth", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"floor", 1}, "Shaper Floor", NormalisableRange<float>{-96.0f, -12.0f, 0.1f}, -54.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return String(roundToInt(v)) + " dB"; })));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"pre", 1}, "Shaper Pre Gain", NormalisableRange<float>{-24.0f, 24.0f, 0.1f}, 0.0f, dbAttr));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"post", 1}, "Shaper Post Gain", NormalisableRange<float>{-24.0f, 24.0f, 0.1f}, 0.0f, dbAttr));
        // distortion
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"dist_mode", 1}, "Distortion Mode", params::distortionModes, 0));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"dist_drive", 1}, "Distortion Drive", NormalisableRange<float>{0.0f, 48.0f, 0.1f}, 12.0f, dbAttr));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"dist_shape", 1}, "Distortion Shape", NormalisableRange<float>{-1.0f, 1.0f}, 0.0f, signedPct));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"dist_out", 1}, "Distortion Output", NormalisableRange<float>{-24.0f, 12.0f, 0.1f}, 0.0f, dbAttr));
        // ring modulator / frequency shifter
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"ring_mode", 1}, "Ring Mode", params::ringModes, 0));
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"ring_track", 1}, "Ring Carrier", params::ringTracks, 0));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"ring_ratio", 1}, "Ring Ratio", logRange(0.125f, 16.0f), 1.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(v, v < 1.0f ? 3 : 2) + String::fromUTF8(" \xc3\x97");
                                                         })));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"ring_hz", 1}, "Ring Frequency", hzRange(1.0f, 5000.0f), 100.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return v < 10.0f ? String(v, 2) + " Hz" : hzText(v);
                                                         }).withValueFromStringFunction([](const String& t) { return hzFromText(t); })));
        // resonator
        const auto semis = Attr().withStringFromValueFunction([](float v, int) {
                                     return (v > 0.04f ? "+" : "") + String(v, 1) + " st";
                                 }).withValueFromStringFunction([](const String& t) { return t.getFloatValue(); });
        const auto msAttr = Attr().withStringFromValueFunction([](float v, int) {
                                      return v >= 1000.0f ? String(v / 1000.0f, 2) + " s" : String(v, v < 10.0f ? 2 : v < 100.0f ? 1 : 0) + " ms";
                                  }).withValueFromStringFunction([](const String& t) {
                                      return t.containsIgnoreCase("ms") || !t.containsIgnoreCase("s") ? t.getFloatValue() : t.getFloatValue() * 1000.0f;
                                  });
        out.push_back(std::make_unique<AudioParameterChoice>(ParameterID{"rs_mode", 1}, "Resonator Mode", params::resonatorModes, 0));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"rs_tune", 1}, "Resonator Tune", NormalisableRange<float>{-24.0f, 24.0f}, 0.0f, semis));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"rs_decay", 1}, "Resonator Decay", logRange(10.0f, 5000.0f), 400.0f, msAttr));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"rs_bright", 1}, "Resonator Bright", NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
        // flanger
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fl_rate", 1}, "Flanger Rate", logRange(0.02f, 10.0f), 0.3f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return String(v, v < 1.0f ? 2 : 1) + " Hz"; })
                                                             .withValueFromStringFunction([](const String& t) { return t.getFloatValue(); })));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fl_depth", 1}, "Flanger Depth", NormalisableRange<float>{0.0f, 1.0f}, 0.6f, percent));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fl_delay", 1}, "Flanger Delay", logRange(0.1f, 15.0f), 2.0f, msAttr));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fl_feedback", 1}, "Flanger Feedback", NormalisableRange<float>{-1.0f, 1.0f}, 0.5f, signedPct));
        // formant
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fm_vowel", 1}, "Formant Vowel", NormalisableRange<float>{0.0f, 4.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return params::vowelText(v); })));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fm_shift", 1}, "Formant Shift", NormalisableRange<float>{-12.0f, 12.0f}, 0.0f, semis));
        out.push_back(std::make_unique<AudioParameterFloat>(ParameterID{"fm_sharp", 1}, "Formant Sharpness", NormalisableRange<float>{0.0f, 1.0f}, 0.35f, percent));
    jassert(out.size() == static_cast<size_t>(params::kNumInsertFields));
    return out;
}

juce::AudioProcessorValueTreeState::ParameterLayout ModerProcessor::createLayout() {
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    const auto percent = percentAttr();
    const auto curve = Attr().withStringFromValueFunction([](float v, int) {
        const int pct = juce::roundToInt(v * 100.0f);
        return pct == 0 ? String("Linear") : (pct > 0 ? "+" : "") + String(pct) + " %";
    });
    const auto signedInts = AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) { return signedInt(v); });
    const auto laneMask = AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) { return params::laneMaskText(v); });

    // Oscillators. Osc 1 keeps parameter version 1; the oscillators added later are version 2.
    for (int kOsc = 1; kOsc <= params::kNumOscs; ++kOsc) {
    const int version = kOsc == 1 ? 1 : 2;
    auto pid = [version](const String& id) { return ParameterID{id, version}; };
    const String osc = "Osc " + String(kOsc) + " ";
    layout.add(std::make_unique<AudioParameterInt>(pid(params::oscId(kOsc, "octave")), osc + "Octave", -4, 4, 0, signedInts));
    layout.add(std::make_unique<AudioParameterInt>(pid(params::oscId(kOsc, "semi")), osc + "Step", -12, 12, 0, signedInts));
    layout.add(std::make_unique<AudioParameterFloat>(pid(params::oscId(kOsc, "fine")), osc + "Fine",
                                                     NormalisableRange<float>{-100.0f, 100.0f, 0.1f}, 0.0f,
                                                     Attr().withStringFromValueFunction([](float v, int) {
                                                         return (v > 0.04f ? "+" : "") + String(v, 1) + " ct";
                                                     })));
    layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::oscAmpEnvId(kOsc), 4}, osc + "Amp Envelope",
                                                      params::ampEnvChoices, 0));

    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
        const String slot = osc + "Slot " + String(s + 1) + " ";
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "type")), slot + "Type",
                                                          params::generatorTypes,
                                                          s == 0 && kOsc == 1 ? params::TypeBasic : params::TypeOff));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotLanesId(kOsc, s), 2}, slot + "Lanes", 0, params::kAllLanes, 1,
                                                       laneMask));
        for (int l = 0; l < params::kNumLanes; ++l)
            layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotSendId(kOsc, s, l), 3},
                                                             slot + "Lane " + String(l + 1) + " Send", NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "shape")), slot + "Shape",
                                                          params::basicShapes, 1));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "index")), slot + "Index",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "level")), slot + "Level",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "model")), slot + "Model",
                                                          params::analogModels, 0));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "pan")), slot + "Pan",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return panText(v); })
                                                             .withValueFromStringFunction([](const String& t) {
                                                                 const auto u = t.trim().toUpperCase();
                                                                 const float amount = u.retainCharacters("0123456789.").getFloatValue() / 100.0f;
                                                                 return u.startsWith("L") ? -amount : u.startsWith("R") ? amount : t.getFloatValue() / 100.0f;
                                                             })));
        layout.add(std::make_unique<AudioParameterInt>(pid(params::slotId(kOsc, s, "octave")), slot + "Octave",
                                                       moder::kMinSlotOctave, moder::kMaxSlotOctave, 0, signedInts));
        layout.add(std::make_unique<AudioParameterInt>(pid(params::slotId(kOsc, s, "semitones")), slot + "Semitones",
                                                       0, moder::kNumSlotSemitones - 1, 0, signedInts));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "phase")), slot + "Phase",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(roundToInt(v * 360.0f)) + String::fromUTF8("\xc2\xb0");
                                                         }).withValueFromStringFunction([](const String& t) {
                                                             return t.getFloatValue() / 360.0f;
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "width")), slot + "Pulse Width",
                                                         NormalisableRange<float>{0.01f, 0.99f}, 0.5f, percent));
        layout.add(std::make_unique<AudioParameterInt>(pid(params::slotId(kOsc, s, "unison")), slot + "Unison",
                                                       1, moder::kMaxUnison, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return v == 1 ? String("Off") : String(v) + " voices";
                                                       })));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "detune")), slot + "Unison Detune",
                                                         NormalisableRange<float>{0.0f, 100.0f, 0.0f, 0.5f}, 20.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(v, 1) + " ct";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "blend")), slot + "Unison Blend",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.8f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "spread")), slot + "Unison Spread",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterBool>(pid(params::slotId(kOsc, s, "stack_on")), slot + "Stack On", false));
        layout.add(std::make_unique<AudioParameterInt>(pid(params::slotId(kOsc, s, "stack")), slot + "Stack Pitches",
                                                       1, moder::kMaxStack, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return "+" + String(v);
                                                       })));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "stack_interval")),
                                                          slot + "Unison Stack Interval", params::stackIntervals, 0));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "stack_direction")),
                                                          slot + "Unison Stack Direction", params::stackDirections, 0));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "stack_assign")),
                                                          slot + "Unison Stack Assign", params::stackAssigns, 0));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "detune_curve")),
                                                          slot + "Unison Detune Curve", params::detuneCurves, 0));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "unison_phase")),
                                                         slot + "Unison Phase Random", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        for (int w = 0; w < moder::kNumWarpStages; ++w) {
            layout.add(std::make_unique<AudioParameterChoice>(pid(params::warpModeId(kOsc, s, w)),
                                                              slot + "Warp " + String(w + 1) + " Mode", params::warpModes, 0));
            layout.add(std::make_unique<AudioParameterFloat>(pid(params::warpAmountId(kOsc, s, w)),
                                                             slot + "Warp " + String(w + 1) + " Amount",
                                                             NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(pid(params::warpSecondId(kOsc, s, w)),
                                                             slot + "Warp " + String(w + 1) + " Second",
                                                             NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterChoice>(pid(params::warpSourceId(kOsc, s, w)),
                                                              slot + "Warp " + String(w + 1) + " Source", params::warpSources,
                                                              juce::jmax(0, s - 1)));
        }
        for (int m = 0; m < moder::kNumMoods; ++m)
            layout.add(std::make_unique<AudioParameterFloat>(pid(params::moodId(kOsc, s, m)),
                                                             slot + "Mood " + params::moodNames[m],
                                                             NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                             Attr().withStringFromValueFunction([](float v, int) {
                                                                 return (v > 0.004f ? "+" : "") + String(roundToInt(v * 100.0f)) + " %";
                                                             })));
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "oversample")),
                                                          slot + "Warp Oversampling", params::oversampleModes,
                                                          params::kDefaultOversample));
        // Noise generator (octave / semitones of the slot are its rate offset, in plain semitone steps)
        layout.add(std::make_unique<AudioParameterChoice>(pid(params::slotId(kOsc, s, "noise_type")), slot + "Noise Type",
                                                          params::noiseTypes, 0));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "noise_tone")), slot + "Noise Tone",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             const int pct = roundToInt(v * 100.0f);
                                                             return pct == 0 ? String("Flat") : (pct < 0 ? "Dark " : "Bright ") + String(std::abs(pct)) + " %";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::slotId(kOsc, s, "noise_keytrack")), slot + "Noise Key Track",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        // FM generator: the two macros (the operators live in the FM store, see fmValue)
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "fm_amount"), 6}, slot + "FM Amount",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "fm_feedback"), 6}, slot + "FM Feedback",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        // VCO64 generator (version 7): waveform and ring modulation; width / unison / octave are the slot's own
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "vco64_wave"), 7}, slot + "SID Wave",
                                                          params::vco64Waves, 1));
        layout.add(std::make_unique<AudioParameterBool>(ParameterID{params::slotId(kOsc, s, "vco64_ring"), 7}, slot + "SID Ring", false));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "vco64_ring_semis"), 7}, slot + "SID Ring Pitch",
                                                         NormalisableRange<float>{-24.0f, 24.0f, 0.01f}, 7.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return (v > 0.004f ? "+" : "") + String(v, 2) + " st";
                                                         }).withValueFromStringFunction([](const String& t) { return t.getFloatValue(); })));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "vco64_arp"), 7}, slot + "SID Arp",
                                                          params::vco64ArpModes, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "vco64_arp_speed"), 7}, slot + "SID Arp Speed",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.5f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             const double hz = moder::vco64::arpRateHz(v);
                                                             return String(hz, hz >= 100.0 ? 0 : hz >= 10.0 ? 1 : 2) + " Hz";
                                                         }).withValueFromStringFunction([](const String& t) {
                                                             const double hz = std::clamp(static_cast<double>(t.getFloatValue()), 0.5, 128.0);
                                                             return static_cast<float>(std::log2(hz / 0.5) / 8.0);
                                                         })));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "vco64_ring_mode"), 7}, slot + "SID Ring Mode",
                                                          params::vco64RingModes, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "vco64_ring_hz"), 7}, slot + "SID Ring Freq",
                                                         hzRange(1.0f, 5000.0f), 261.6256f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return v < 10.0f ? String(v, 2) + " Hz" : v < 1000.0f ? String(v, 1) + " Hz" : hzText(v);
                                                         }).withValueFromStringFunction([](const String& t) { return hzFromText(t); })));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "vco64_voices"), 7}, slot + "SID Unison",
                                                       1, params::kVco64MaxVoices, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return v == 1 ? String("Off") : String(v) + " voices";
                                                       })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "vco64_detune"), 7}, slot + "SID Unison Detune",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.1f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(roundToInt(v * 100.0f)) + " ct";
                                                         }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 100.0f; })));
        // Physical generator (version 8): exciter, resonator and the five macros
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "phys_exciter"), 8}, slot + "Phys Exciter",
                                                          params::physExciters, 0));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "phys_resonator"), 8}, slot + "Phys Resonator",
                                                          params::physResonators, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_decay"), 8}, slot + "Phys Decay",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.5f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             const float t = moder::phys::t60Seconds(v);
                                                             return t < 1.0f ? String(roundToInt(t * 1000.0f)) + " ms" : String(t, 2) + " s";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_tone"), 8}, slot + "Phys Tone",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.6f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_position"), 8}, slot + "Phys Position",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.2f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_material"), 8}, slot + "Phys Material",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_force"), 8}, slot + "Phys Force",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.6f, percent));
        // (version 12) the string options: bridge, courses, and the body / tension / spread macros
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "phys_bridge"), 12}, slot + "Phys Bridge",
                                                          params::physBridges, 0));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "phys_courses"), 12}, slot + "Phys Courses",
                                                       1, moder::kMaxPhysCourses, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return v == 1 ? String("1 string") : String(v) + " courses";
                                                       })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_body"), 12}, slot + "Phys Body",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             if (v <= 0.0f)
                                                                 return String("Off");
                                                             return String(v < 0.34f ? "Small " : v < 0.84f ? "Wood " : "Membrane ") + String(roundToInt(v * 100.0f)) + "%";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_tension"), 12}, slot + "Phys Tension",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phys_spread"), 12}, slot + "Phys Spread",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.3f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(v * moder::phys::kMaxSpreadCents, 1) + " ct";
                                                         })));
        // Phase distortion generator (version 13): Warp, added to every DCW (the voice itself is in the PD store)
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "pd_warp"), 13}, slot + "PD Warp",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             const int pct = roundToInt(v * 100.0f);
                                                             return (pct > 0 ? "+" : "") + String(pct) + " %";
                                                         }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 100.0f; })));
    }
    } // oscillators

    // Host automation slots: each drives one insert setting (assigned from the UI) and takes its name
    for (int i = 0; i < params::kNumAutomationSlots; ++i)
        layout.add(std::make_unique<AutomationParameter>(i));

    // Paths: four lanes per oscillator and for the voice (version 2); their inserts are not parameters
    const auto signedPct = Attr().withStringFromValueFunction([](float v, int) {
                                     const int pct = roundToInt(v * 100.0f);
                                     return (pct > 0 ? "+" : "") + String(pct) + " %";
                                 }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 100.0f; });
    for (int path = 0; path < params::kNumPaths; ++path) {
        const String name = params::pathName(path) + " ";
        auto pid = [](const String& id) { return ParameterID{id, 2}; };
        for (int lane = 0; lane < params::kNumLanes; ++lane) {
            const String ln = name + "Lane " + String(lane + 1) + " ";
            layout.add(std::make_unique<AudioParameterFloat>(pid(params::laneId(path, lane, "volume")), ln + "Volume",
                                                             NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(pid(params::laneId(path, lane, "pan")), ln + "Pan",
                                                             NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                             Attr().withStringFromValueFunction([](float v, int) { return panText(v); })));
            layout.add(std::make_unique<AudioParameterChoice>(pid(params::laneId(path, lane, "out")), ln + "Output",
                                                              params::laneOutputs, 0));
        }
    }

    // Buses (version 4): volume / pan (main's: version 5). Their effects are not parameters (see busFx_).
    for (int bus = 0; bus < params::kNumFxBuses; ++bus) {
        auto pid = [bus](const String& id) { return ParameterID{id, bus == params::kMainBus ? 5 : 4}; };
        const String bn = params::busName(bus) + " ";
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::busId(bus, "volume")), bn + "Volume",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(pid(params::busId(bus, "pan")), bn + "Pan",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return panText(v); })));
        if (bus != params::kMainBus) // (version 9)
            layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::busId(bus, "out"), 9}, bn + "Output",
                                                              params::busOutputs, 0));
    }

    // Envelopes: 1 = amp (version 1), 2..8 modulate (version 2; 4..8 and the amounts version 3). Times in ms, as in aptum.
    for (int e = 1; e <= params::kNumEnvs; ++e) {
        const int version = e == 1 ? 1 : e <= 3 ? 2 : 3;
        const String env = "Env " + String(e) + " ";
        auto eid = [e, version](const char* n) { return ParameterID{params::envId(e, n), version}; };
        layout.add(std::make_unique<AudioParameterFloat>(eid("attack"), env + "Attack", timeRange(), e == 1 ? 4.0f : 2.0f, timeAttr()));
        layout.add(std::make_unique<AudioParameterFloat>(eid("hold"), env + "Hold", timeRange(), 0.0f, timeAttr()));
        layout.add(std::make_unique<AudioParameterFloat>(eid("decay"), env + "Decay", timeRange(), e == 1 ? 350.0f : 600.0f, timeAttr()));
        layout.add(std::make_unique<AudioParameterFloat>(eid("sustain"), env + "Sustain", NormalisableRange<float>{0.0f, 1.0f},
                                                         e == 1 ? 0.75f : 0.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(eid("release"), env + "Release", timeRange(), e == 1 ? 280.0f : 400.0f, timeAttr()));
        for (const char* stage : {"attack_curve", "decay_curve", "release_curve"}) {
            const String name = env + (stage[0] == 'a' ? "Attack" : stage[0] == 'd' ? "Decay" : "Release") + " Curve";
            layout.add(std::make_unique<AudioParameterFloat>(eid(stage), name, NormalisableRange<float>{-1.0f, 1.0f}, 0.0f, curve));
        }
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(e, "amount"), 3}, env + "Amount",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
    }

    // LFOs (aptum's): rate free or synced, trigger, phase, delay / fade, smoothing, amount
    {
        StringArray divisions;
        for (const auto& d : moder::kLfoDivisions)
            divisions.add(d.name);
        const auto rateAttr = Attr().withStringFromValueFunction([](float v, int) {
            return String(v, v < 10.0f ? 2 : 1) + " Hz";
        });
        const auto degAttr = Attr().withStringFromValueFunction([](float v, int) {
                                        return String(roundToInt(v * 360.0f)) + String::fromUTF8("\xc2\xb0");
                                    }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 360.0f; });
        for (int l = 1; l <= params::kNumLfos; ++l) {
            const String lfo = "LFO " + String(l) + " ";
            auto lid = [l](const char* n) { return ParameterID{params::lfoId(l, n), 2}; };
            layout.add(std::make_unique<AudioParameterChoice>(lid("shape"), lfo + "Shape", params::lfoShapes, 0));
            layout.add(std::make_unique<AudioParameterFloat>(lid("rate"), lfo + "Rate", logRange(0.01f, 50.0f), 2.0f, rateAttr));
            layout.add(std::make_unique<AudioParameterBool>(lid("sync"), lfo + "Sync", false));
            layout.add(std::make_unique<AudioParameterChoice>(lid("division"), lfo + "Division", divisions, moder::kLfoDefaultDivision));
            layout.add(std::make_unique<AudioParameterChoice>(lid("trigger"), lfo + "Trigger", params::lfoTriggers, 1));
            layout.add(std::make_unique<AudioParameterFloat>(lid("phase"), lfo + "Phase", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, degAttr));
            layout.add(std::make_unique<AudioParameterFloat>(lid("delay"), lfo + "Delay", timeRange(), 0.0f, timeAttr()));
            layout.add(std::make_unique<AudioParameterFloat>(lid("fade"), lfo + "Fade", timeRange(), 0.0f, timeAttr()));
            layout.add(std::make_unique<AudioParameterFloat>(lid("smooth"), lfo + "Smooth", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(lid("amount"), lfo + "Amount", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
            // (version 11) one LFO for the whole synth: reaches the bus volumes / pans / effects
            layout.add(std::make_unique<AudioParameterBool>(ParameterID{params::lfoId(l, "global"), 11}, lfo + "Global", false));
        }

        // Mod sequencers: 16 patterns of 32 steps (state properties, see modSeqPattern), the playing pattern
        // and the MIDI CC that picks it, length, free rate (steps per second) or a division per step,
        // trigger, swing, glide, amount.
        const auto stepsAttr = Attr().withStringFromValueFunction([](float v, int) {
            return String(v, v < 10.0f ? 2 : 1) + " st/s";
        });
        StringArray ccChoices{"Off"};
        for (int cc = 1; cc <= params::kModSeqMaxCc; ++cc)
            ccChoices.add("CC " + String(cc));
        for (int q = 1; q <= params::kNumModSeqs; ++q) {
            const String modSeq = "Mod Seq " + String(q) + " ";
            auto sid = [q](const char* n) { return ParameterID{params::modSeqId(q, n), 1}; };
            layout.add(std::make_unique<AudioParameterInt>(sid("pattern"), modSeq + "Pattern", 1, params::kModSeqPatterns, 1));
            layout.add(std::make_unique<AudioParameterChoice>(sid("cc"), modSeq + "Pattern CC", ccChoices, 19 + q, // CC 20..22
                                                              AudioParameterChoiceAttributes().withAutomatable(false)));
            layout.add(std::make_unique<AudioParameterInt>(sid("length"), modSeq + "Length", 1, params::kModSeqMaxSteps, 16));
            layout.add(std::make_unique<AudioParameterFloat>(sid("rate"), modSeq + "Rate", logRange(0.1f, 50.0f), 8.0f, stepsAttr));
            layout.add(std::make_unique<AudioParameterBool>(sid("sync"), modSeq + "Sync", true));
            layout.add(std::make_unique<AudioParameterChoice>(sid("division"), modSeq + "Division", divisions, moder::kModSeqDefaultDivision));
            layout.add(std::make_unique<AudioParameterChoice>(sid("trigger"), modSeq + "Trigger", params::modSeqTriggers, 1));
            layout.add(std::make_unique<AudioParameterFloat>(sid("swing"), modSeq + "Swing", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(sid("glide"), modSeq + "Glide", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(sid("amount"), modSeq + "Amount", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(sid("gate"), modSeq + "Gate", NormalisableRange<float>{0.05f, 1.0f}, 0.5f, percent));
        }

        // Envelope sequencers: 16 drawn patterns (state properties, see envSeqPattern), the playing pattern and
        // the MIDI CC that picks it, one shot / loop, free rate (units per second) or a division per unit,
        // trigger, amount, polarity and the editor's snap grid.
        const auto unitsAttr = Attr().withStringFromValueFunction([](float v, int) { return String(v, v < 10.0f ? 2 : 1) + " u/s"; });
        for (int q = 1; q <= params::kNumEnvSeqs; ++q) {
            const String envSeq = "MS Env " + String(q) + " ";
            auto eid = [q](const char* n) { return ParameterID{params::envSeqId(q, n), 1}; };
            layout.add(std::make_unique<AudioParameterInt>(eid("pattern"), envSeq + "Pattern", 1, params::kEnvSeqPatterns, 1));
            layout.add(std::make_unique<AudioParameterChoice>(eid("cc"), envSeq + "Pattern CC", ccChoices, 25 + q, // CC 26..28
                                                              AudioParameterChoiceAttributes().withAutomatable(false)));
            layout.add(std::make_unique<AudioParameterChoice>(eid("mode"), envSeq + "Mode", params::envSeqModes, 1));
            layout.add(std::make_unique<AudioParameterFloat>(eid("rate"), envSeq + "Rate", logRange(0.02f, 20.0f), 1.0f, unitsAttr));
            layout.add(std::make_unique<AudioParameterBool>(eid("sync"), envSeq + "Sync", true));
            layout.add(std::make_unique<AudioParameterChoice>(eid("division"), envSeq + "Division", divisions, moder::kEnvSeqDefaultDivision));
            layout.add(std::make_unique<AudioParameterChoice>(eid("trigger"), envSeq + "Trigger", params::modSeqTriggers, 1));
            layout.add(std::make_unique<AudioParameterFloat>(eid("amount"), envSeq + "Amount", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
            layout.add(std::make_unique<AudioParameterBool>(eid("bipolar"), envSeq + "Bipolar", false));
            layout.add(std::make_unique<AudioParameterChoice>(eid("grid"), envSeq + "Grid", params::envSeqGrids, 3,
                                                              AudioParameterChoiceAttributes().withAutomatable(false)));
        }

        // Arp sequencers: as the mod sequencers, but the steps are semitones from the held key. They play through
        // the envelopes they gate (gate = how much of a step the gate is open); arp walks the held keys.
        for (int q = 1; q <= params::kNumArpSeqs; ++q) {
            const String arpSeq = "Arp Seq " + String(q) + " ";
            auto qid = [q](const char* n) { return ParameterID{params::arpSeqId(q, n), 1}; };
            layout.add(std::make_unique<AudioParameterChoice>(qid("arp"), arpSeq + "Arp", params::arpModes, 0));
            layout.add(std::make_unique<AudioParameterInt>(qid("octaves"), arpSeq + "Octaves", 1, moder::kArpSeqMaxOctaves, 1));
            layout.add(std::make_unique<AudioParameterInt>(qid("repeats"), arpSeq + "Repeats", 1, moder::kArpSeqMaxRepeats, 1));
            layout.add(std::make_unique<AudioParameterFloat>(qid("chance"), arpSeq + "Chance", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
            layout.add(std::make_unique<AudioParameterInt>(qid("pattern"), arpSeq + "Pattern", 1, params::kArpSeqPatterns, 1));
            layout.add(std::make_unique<AudioParameterChoice>(qid("cc"), arpSeq + "Pattern CC", ccChoices, 22 + q, // CC 23..25
                                                              AudioParameterChoiceAttributes().withAutomatable(false)));
            layout.add(std::make_unique<AudioParameterInt>(qid("length"), arpSeq + "Length", 1, moder::kArpSeqMaxSteps, 16));
            layout.add(std::make_unique<AudioParameterFloat>(qid("rate"), arpSeq + "Rate", logRange(0.1f, 50.0f), 8.0f, stepsAttr));
            layout.add(std::make_unique<AudioParameterBool>(qid("sync"), arpSeq + "Sync", true));
            layout.add(std::make_unique<AudioParameterChoice>(qid("division"), arpSeq + "Division", divisions, moder::kModSeqDefaultDivision));
            layout.add(std::make_unique<AudioParameterChoice>(qid("trigger"), arpSeq + "Trigger", params::modSeqTriggers, 1));
            layout.add(std::make_unique<AudioParameterFloat>(qid("swing"), arpSeq + "Swing", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(qid("gate"), arpSeq + "Gate", NormalisableRange<float>{0.05f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterBool>(qid("notes"), arpSeq + "Show Notes", false,
                                                            AudioParameterBoolAttributes().withAutomatable(false)));
        }
    }

    // Modulation matrix: source, amount (+-100 % of the destination's travel), polarity, on. The
    // destination is a ValueTree property (a parameter id), see ModerProcessor::setModDest.
    for (int m = 0; m < params::kNumModSlots; ++m) {
        const String name = "Mod " + String(m + 1) + " ";
        auto mid = [m](const char* n) { return ParameterID{params::modId(m, n), 2}; };
        layout.add(std::make_unique<AudioParameterChoice>(mid("src"), name + "Source", params::modSources, 0));
        layout.add(std::make_unique<AudioParameterFloat>(mid("amt"), name + "Amount", NormalisableRange<float>{-1.0f, 1.0f}, 0.0f, signedPct));
        layout.add(std::make_unique<AudioParameterBool>(mid("bipolar"), name + "Bipolar", false));
        layout.add(std::make_unique<AudioParameterBool>(mid("on"), name + "On", true));
    }

    for (int m = 0; m < params::kNumMacros; ++m) // (version 10)
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::macroId(m), 10}, "Macro " + String(m + 1),
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
    {
        NormalisableRange<float> glideRange{0.0f, 2000.0f};
        glideRange.setSkewForCentre(200.0f);
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::voiceMode, 1}, "Voice Mode",
                                                          StringArray{"Poly", "Mono", "Legato"}, 0));
        layout.add(std::make_unique<AudioParameterFloat>(
            ParameterID{params::glideTime, 1}, "Glide", glideRange, 80.0f,
            Attr().withStringFromValueFunction([](float ms, int) {
                return ms < 1.0f ? String("Off")
                                 : (ms < 1000.0f ? String(roundToInt(ms)) + " ms" : String(ms / 1000.0f, 2) + " s");
            })));
        layout.add(std::make_unique<AudioParameterBool>(ParameterID{params::glideAlways, 1}, "Glide Always", false));
    }
    return layout;
}

void ModerProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    pullParameters();
    synth_.prepare(sampleRate, samplesPerBlock);
    arpSeqPlayer_.prepare(sampleRate);
    busFxPool_.prepare(sampleRate);
    busBuffer_.setSize(2 * params::kNumBuses, juce::jmax(1, samplesPerBlock));
    mainBuffer_.setSize(2, juce::jmax(1, samplesPerBlock));
    audition_->left.assign(static_cast<size_t>(juce::jmax(1, samplesPerBlock)), 0.0f);
    audition_->right.assign(static_cast<size_t>(juce::jmax(1, samplesPerBlock)), 0.0f);
    busGainPrimed_ = false;
    mainGainPrimed_ = false;
}

double ModerProcessor::getTailLengthSeconds() const {
    for (const auto& f : busFx_)
        if (f.bus.load() >= 0 && f.v[params::BusFxOn].load() > 0.5f && juce::roundToInt(f.v[params::BusFxType].load()) != moderfx::FxNone)
            return 12.0;
    return 0.0;
}

// A bus's effects: its pool slots in order (a move in progress may misplace one for a block), in place.
void ModerProcessor::processBusFx(int bus, juce::AudioBuffer<float>& audio) {
    std::array<int, params::kBusFxPool> chain{}, order{};
    int count = 0;
    for (int k = 0; k < params::kBusFxPool; ++k) {
        const auto& f = busFx_[static_cast<size_t>(k)];
        if (f.bus.load(std::memory_order_relaxed) != bus)
            continue;
        const int o = f.order.load(std::memory_order_relaxed);
        int at = count++;
        while (at > 0 && order[static_cast<size_t>(at - 1)] > o) {
            chain[static_cast<size_t>(at)] = chain[static_cast<size_t>(at - 1)];
            order[static_cast<size_t>(at)] = order[static_cast<size_t>(at - 1)];
            --at;
        }
        chain[static_cast<size_t>(at)] = k;
        order[static_cast<size_t>(at)] = o;
        auto& out = busFxSettings_[static_cast<size_t>(k)];
        out.type = juce::jlimit(0, moderfx::NumFxTypes - 1, juce::roundToInt(f.v[params::BusFxType].load(std::memory_order_relaxed)));
        out.on = f.v[params::BusFxOn].load(std::memory_order_relaxed) > 0.5f;
        out.mode = juce::jlimit(0, juce::jmax(0, moderfx::fxInfo(out.type).modes.size() - 1),
                                juce::roundToInt(f.v[params::BusFxMode].load(std::memory_order_relaxed)));
        out.mix = f.v[params::BusFxMix].load(std::memory_order_relaxed);
        for (size_t q = 0; q < out.p.size(); ++q)
            out.p[q] = f.v[params::BusFxP1 + q].load(std::memory_order_relaxed);
    }
    busFxPool_.process(audio, chain.data(), count, busFxSettings_.data(), synthParams_.bpm, &busFxMod_);
}

void ModerProcessor::BusFxModulator::apply(int slot, int sample, moderfx::FxSlotSettings& s) const noexcept {
    const auto& t = target[static_cast<size_t>(slot)];
    for (int key = params::BusFxMix; key < params::kNumBusFxKeys; ++key) {
        const int g = t[static_cast<size_t>(key)];
        if (g < 0)
            continue;
        float& v = key == params::BusFxMix ? s.mix : s.p[static_cast<size_t>(key - params::BusFxP1)];
        v = juce::jlimit(0.0f, 1.0f, v + synth->globalOffsetAt(g, sample)); // (all 0..1, linear)
    }
}

// The synth's global targets that land on the buses (its plan is rebuilt by every setParameters).
void ModerProcessor::collectGlobalTargets() noexcept {
    busFxMod_.synth = &synth_;
    for (auto& t : busFxMod_.target)
        t.fill(-1);
    busFxMod_.any.fill(false);
    for (auto& t : busModTarget_)
        t = {-1, -1};
    const auto& plan = synth_.modPlan();
    for (int g = 0; g < plan.numGlobalTargets; ++g) {
        const auto& t = plan.globalTargets[static_cast<size_t>(g)];
        if (t.param == moder::ModParam::BusFx && t.a < params::kBusFxPool && t.b >= params::BusFxMix && t.b < params::kNumBusFxKeys) {
            busFxMod_.target[t.a][t.b] = static_cast<std::int8_t>(g);
            busFxMod_.any[t.a] = true;
        } else if ((t.param == moder::ModParam::BusVolume || t.param == moder::ModParam::BusPan) && t.a < params::kNumFxBuses) {
            busModTarget_[t.a][t.param == moder::ModParam::BusVolume ? 0 : 1] = g;
        }
    }
}

std::array<float, 2> ModerProcessor::busGains(int bus, int sample) const noexcept {
    const auto& bp = buses_[static_cast<size_t>(bus)];
    const auto& t = busModTarget_[static_cast<size_t>(bus)];
    float vol = bp.volume->load(), pan = bp.pan->load();
    if (t[0] >= 0) {
        const auto s = moder::modScale(moder::ModParam::BusVolume);
        vol = s.fromNorm(s.toNorm(vol) + synth_.globalOffsetAt(t[0], sample));
    }
    if (t[1] >= 0) {
        const auto s = moder::modScale(moder::ModParam::BusPan);
        pan = s.fromNorm(s.toNorm(pan) + synth_.globalOffsetAt(t[1], sample));
    }
    vol = juce::jlimit(0.0f, 1.0f, vol);
    pan = juce::jlimit(-1.0f, 1.0f, pan);
    return {vol * std::sqrt(1.0f - pan), vol * std::sqrt(1.0f + pan)}; // as the lanes
}

// A bus whose volume / pan is modulated: its gains applied in place, ramped per 64 samples from where the last
// ones ended (left / right: in, the previous gains; out, the last).
void ModerProcessor::applyModulatedGain(juce::AudioBuffer<float>& audio, int bus, float& left, float& right) const noexcept {
    constexpr int kSlice = 64;
    for (int s = 0; s < audio.getNumSamples(); s += kSlice) {
        const int n = juce::jmin(kSlice, audio.getNumSamples() - s);
        const auto g = busGains(bus, s);
        audio.applyGainRamp(0, s, n, left, g[0]);
        audio.applyGainRamp(1, s, n, right, g[1]);
        left = g[0];
        right = g[1];
    }
}

bool ModerProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    for (int b = 1; b < layouts.outputBuses.size(); ++b) // the aux pairs: off or stereo
        if (!layouts.outputBuses[b].isDisabled() && layouts.outputBuses[b] != juce::AudioChannelSet::stereo())
            return false;
    return layouts.inputBuses.isEmpty();
}

bool ModerProcessor::outputPairActive(int pair) const {
    if (pair == 0)
        return true;
    const auto* bus = getBus(false, pair);
    return bus != nullptr && bus->isEnabled();
}

void ModerProcessor::readPath(int path, moder::PathParameters& out) const {
    const auto& pp = paths_[static_cast<size_t>(path)];
    for (size_t lane = 0; lane < pp.lanes.size(); ++lane) {
        const auto& lp = pp.lanes[lane];
        auto& lo = out.lanes[lane];
        lo.volume = lp.volume->load();
        lo.pan = lp.pan->load();
        lo.output = params::laneOutputValue(static_cast<int>(lp.output->load())); // main, a lane or (voice) a bus
    }
    // Lanes: their pool slots in order (a move in progress may misplace an insert for one block)
    const auto& store = fx_[static_cast<size_t>(path)];
    std::array<int, moder::kInsertsPerPath> laneOf{}, orderOf{};
    out.used = 0;
    for (int k = 0; k < moder::kInsertsPerPath; ++k) {
        laneOf[static_cast<size_t>(k)] = store[static_cast<size_t>(k)].lane.load(std::memory_order_relaxed);
        orderOf[static_cast<size_t>(k)] = store[static_cast<size_t>(k)].order.load(std::memory_order_relaxed);
    }
    for (int lane = 0; lane < moder::kNumLanes; ++lane) {
        auto& lo = out.lanes[static_cast<size_t>(lane)];
        lo.count = 0;
        for (int k = 0; k < moder::kInsertsPerPath; ++k) {
            if (laneOf[static_cast<size_t>(k)] != lane)
                continue;
            int at = lo.count++;
            while (at > 0 && orderOf[lo.order[static_cast<size_t>(at - 1)]] > orderOf[static_cast<size_t>(k)]) {
                lo.order[static_cast<size_t>(at)] = lo.order[static_cast<size_t>(at - 1)];
                --at;
            }
            lo.order[static_cast<size_t>(at)] = static_cast<std::uint8_t>(k);
            out.used |= 1u << k;
        }
    }
    for (int k = 0; k < moder::kInsertsPerPath; ++k) {
            const auto idx = static_cast<size_t>(k);
            const auto& ip = pp.inserts[idx];
            auto& ins = out.inserts[idx];
            if ((out.used >> k & 1u) == 0) {
                ins.kind = moder::InsertKind::Off;
                continue;
            }
            ins.kind = static_cast<moder::InsertKind>(juce::jlimit(0, static_cast<int>(moder::InsertKind::Count) - 1,
                                                                   static_cast<int>(ip.kind->load())));
            ins.mix = ip.mix->load();
            ins.filter.type = juce::jlimit(0, moder::kNumFilterTypes - 1, static_cast<int>(ip.filterType->load()));
            ins.filter.cutoff = ip.cutoff->load();
            ins.filter.res = ip.res->load();
            ins.filter.drive = ip.drive->load();
            ins.filter.keyTrack = ip.keyTrack->load();
            ins.shaper.dcBlock = static_cast<int>(ip.shaperMode->load()) == 1;
            ins.shaper.floorDb = ip.floor->load();
            ins.shaper.preDb = ip.pre->load();
            ins.shaper.postDb = ip.post->load();
            ins.dist.mode = static_cast<moder::DistortionMode>(juce::jlimit(0, static_cast<int>(moder::DistortionMode::Count) - 1,
                                                                            static_cast<int>(ip.distMode->load())));
            ins.dist.driveDb = ip.distDrive->load();
            ins.dist.shape = ip.distShape->load();
            ins.dist.outDb = ip.distOut->load();
            ins.ring.mode = static_cast<moder::RingMode>(juce::jlimit(0, static_cast<int>(moder::RingMode::Count) - 1,
                                                                      static_cast<int>(ip.ringMode->load())));
            ins.ring.keyTrack = static_cast<int>(ip.ringTrack->load()) == 0;
            ins.ring.ratio = ip.ringRatio->load();
            ins.ring.hz = ip.ringHz->load();
            ins.resonator.mode = static_cast<moder::ResonatorMode>(juce::jlimit(0, static_cast<int>(moder::ResonatorMode::Count) - 1,
                                                                                static_cast<int>(ip.resMode->load())));
            ins.resonator.tune = ip.resTune->load();
            ins.resonator.decayMs = ip.resDecay->load();
            ins.resonator.bright = ip.resBright->load();
            ins.flanger.rateHz = ip.flRate->load();
            ins.flanger.depth = ip.flDepth->load();
            ins.flanger.delayMs = ip.flDelay->load();
            ins.flanger.feedback = ip.flFeedback->load();
            ins.formant.vowel = ip.fmVowel->load();
            ins.formant.shift = ip.fmShift->load();
            ins.formant.sharp = ip.fmSharp->load();
            const auto& mirror = curves_[static_cast<size_t>(path * moder::kInsertsPerPath) + idx];
            ins.curve.count = juce::jlimit(0, moder::kMaxCurvePoints, mirror.count.load(std::memory_order_acquire));
            for (int i = 0; i < ins.curve.count; ++i)
                ins.curve.points[static_cast<size_t>(i)] = {mirror.xy[static_cast<size_t>(2 * i)].load(std::memory_order_relaxed),
                                                            mirror.xy[static_cast<size_t>(2 * i + 1)].load(std::memory_order_relaxed)};
            ins.curve.smooth = ip.smooth->load();
        }
}

bool ModerProcessor::monitorSilenced(int osc, int slot) const noexcept {
    if (slot < 0) {
        if (monitor(Monitor::Mute, osc))
            return true;
        for (int o = 0; o < moder::kNumOscillators; ++o)
            if (monitor(Monitor::Solo, o))
                return !monitor(Monitor::Solo, osc);
        return false;
    }
    if (monitor(Monitor::Mute, osc, slot))
        return true;
    for (int s = 0; s < moder::kNumGeneratorSlots; ++s)
        if (monitor(Monitor::Solo, osc, s))
            return !monitor(Monitor::Solo, osc, slot);
    return false;
}

void ModerProcessor::pullParameters() {
    auto& p = synthParams_;

    for (int o = 0; o < moder::kNumOscillators; ++o) {
    auto& osc = p.osc[static_cast<size_t>(o)];
    const auto& op = osc_[static_cast<size_t>(o)];
    osc.octave = static_cast<int>(op.octave->load());
    osc.semitones = static_cast<int>(op.semitones->load());
    osc.fineCents = op.fine->load();
    osc.muted = monitorSilenced(o);
    osc.ampEnv = juce::jlimit(0, params::kAmpEnvNone - 1, static_cast<int>(op.ampEnv->load()));

    for (int si = 0; si < moder::kNumGeneratorSlots; ++si) {
        const int s = params::slotKey(o + 1, si); // slot key: sources are kept per key
        const auto& sp = slots_[static_cast<size_t>(s)];
        auto& slot = osc.slots[static_cast<size_t>(si)];
        slot = moder::GeneratorSlot{};
        slot.index = sp.index->load();
        slot.level = sp.level->load();
        slot.muted = monitorSilenced(o, si);
        slot.pan = sp.pan->load();
        slot.lanes = static_cast<std::uint8_t>(juce::jlimit(0, params::kAllLanes, static_cast<int>(sp.lanes->load())));
        for (size_t l = 0; l < slot.laneGain.size(); ++l)
            slot.laneGain[l] = sp.sends[l]->load();
        slot.octave = static_cast<int>(sp.octave->load());
        slot.semitones = static_cast<int>(sp.semitones->load());
        slot.phase = sp.phase->load();
        slot.unison = static_cast<int>(sp.unison->load());
        slot.detuneCents = sp.detune->load();
        slot.blend = sp.blend->load();
        slot.spread = sp.spread->load();
        slot.stack = sp.stackOn->load() > 0.5f ? static_cast<int>(sp.stack->load()) : 0;
        slot.stackInterval = static_cast<moder::StackInterval>(static_cast<int>(sp.stackInterval->load()));
        slot.stackDirection = static_cast<moder::StackDirection>(static_cast<int>(sp.stackDirection->load()));
        slot.stackAssign = static_cast<moder::StackAssign>(static_cast<int>(sp.stackAssign->load()));
        slot.detuneCurve = static_cast<moder::DetuneCurve>(static_cast<int>(sp.detuneCurve->load()));
        slot.phaseRand = sp.phaseRand->load();
        switch (static_cast<int>(sp.type->load())) {
        case params::TypeBasic: {
            const auto basic = basicSource(static_cast<int>(sp.shape->load()), sp.width->load(), static_cast<int>(sp.model->load()));
            slot.table = basic.table;
            slot.pulseWidth = basic.pulseWidth;
            slot.analog = basic.analog;
            break;
        }
        case params::TypeWaveform:
            slot.table = sources_.get(s, SourceKind::Waveform);
            break;
        case params::TypeWavetable:
            slot.table = sources_.get(s, SourceKind::Wavetable);
            break;
        case params::TypeCustom:
            slot.table = sources_.get(s, SourceKind::Custom);
            break;
        case params::TypeNoise:
            // The engine plays noise instead of the table; the table only marks the slot as active.
            slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
            slot.noise = true;
            slot.noiseType = static_cast<moder::NoiseType>(juce::jlimit(0, moder::kNumNoiseTypes - 1, static_cast<int>(sp.noiseType->load())));
            slot.noiseTone = sp.noiseTone->load();
            slot.noiseKeyTrack = sp.noiseKeyTrack->load();
            break;
        case params::TypeFm:
            // As noise: the engine plays the operators; the table only marks the slot as active.
            slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
            slot.fm = true;
            readFm(s, slot.fmSettings);
            slot.fmSettings.amount = sp.fmAmount->load();
            slot.fmSettings.feedback = sp.fmFeedback->load();
            break;
        case params::TypeVco64:
            // As noise: the engine plays the chip oscillator; the table only marks the slot as active.
            slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
            slot.vco64 = true;
            slot.vco64Settings.wave = juce::jlimit(1, moder::kNumVco64Waves, static_cast<int>(sp.vcoWave->load()) + 1);
            slot.vco64Settings.ring = sp.vcoRing->load() > 0.5f;
            slot.vco64Settings.ringSemis = sp.vcoRingSemis->load();
            slot.vco64Settings.ringFixed = static_cast<int>(sp.vcoRingMode->load()) == 1;
            slot.vco64Settings.ringHz = sp.vcoRingHz->load();
            slot.pulseWidth = sp.width->load(); // (> 0: the width is a modulation destination, see ModParam::SlotWidth)
            slot.vco64Settings.voices = juce::jlimit(1, params::kVco64MaxVoices, static_cast<int>(sp.vcoVoices->load()));
            slot.vco64Settings.detuneSemis = sp.vcoDetune->load();
            slot.vco64Settings.arp = juce::jlimit(0, params::vco64ArpModes.size() - 1, static_cast<int>(sp.vcoArp->load()));
            slot.vco64Settings.arpSpeed = sp.vcoArpSpeed->load();
            readVco64Table(s, slot.vco64Settings);
            slot.playheads = &playheads_[static_cast<size_t>(s)]; // (the table reports its step)
            slot.unison = 1; // (its own unison, above)
            slot.stack = 0;
            break;
        case params::TypePhysical:
            // As noise: the engine runs the exciter and resonator; the table only marks the slot as active.
            slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
            slot.physical = true;
            slot.physicalSettings.exciter = static_cast<moder::PhysExciter>(juce::jlimit(0, moder::kNumPhysExciters - 1, static_cast<int>(sp.physExciter->load())));
            slot.physicalSettings.resonator = static_cast<moder::PhysResonator>(juce::jlimit(0, moder::kNumPhysResonators - 1, static_cast<int>(sp.physResonator->load())));
            slot.physicalSettings.decay = sp.physDecay->load();
            slot.physicalSettings.tone = sp.physTone->load();
            slot.physicalSettings.position = sp.physPosition->load();
            slot.physicalSettings.material = sp.physMaterial->load();
            slot.physicalSettings.force = sp.physForce->load();
            slot.physicalSettings.body = sp.physBody->load();
            slot.physicalSettings.tension = sp.physTension->load();
            slot.physicalSettings.spread = sp.physSpread->load();
            slot.physicalSettings.bridge = static_cast<moder::PhysBridge>(juce::jlimit(0, moder::kNumPhysBridges - 1, static_cast<int>(sp.physBridge->load())));
            slot.physicalSettings.courses = juce::jlimit(1, moder::kMaxPhysCourses, juce::roundToInt(sp.physCourses->load()));
            slot.unison = 1;
            slot.stack = 0;
            break;
        case params::TypePhaseDist:
            // As noise: the engine plays the two lines; the table only marks the slot as active.
            slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
            slot.pd = true;
            slot.pdSettings = pdSettings(s);
            slot.pdWarp = sp.pdWarp->load();
            slot.unison = 1;
            slot.stack = 0;
            break;
        case params::TypeSpectral:
            // As noise: the engine resynthesises the analysed source; the table only marks the slot as active.
            slot.spectral = sources_.getSpectral(s);
            if (slot.spectral != nullptr) {
                spectralLive_[static_cast<size_t>(s)] = spectralSettings(s); // (audio thread: the copy the engine reads this block)
                slot.spectralSettings = &spectralLive_[static_cast<size_t>(s)];
            }
            slot.playheads = &playheads_[static_cast<size_t>(s)];
            slot.table = slot.spectral != nullptr ? &moder::builtinWavetable(moder::Waveform::Sine) : nullptr;
            break;
        case params::TypeWaveChain:
            // As noise: the engine plays the chain's steps; the table only marks the slot as active (none until loaded).
            slot.waveChain = sources_.getWaveChain(s);
            if (slot.waveChain != nullptr) {
                auto& live = (*chainLive_)[static_cast<size_t>(s)]; // (audio thread: the copy the engine reads this block)
                live = waveChainSettings(s);
                live.bpm = synthParams_.bpm;
                slot.waveChainSettings = &live;
            }
            slot.playheads = &playheads_[static_cast<size_t>(s)];
            slot.table = slot.waveChain != nullptr ? &moder::builtinWavetable(moder::Waveform::Sine) : nullptr;
            break;
        case params::TypeGranular:
            // As noise: the engine plays the grains; the table only marks the slot as active (none until loaded).
            slot.granular = sources_.getGranular(s);
            if (slot.granular != nullptr) {
                auto& live = (*granularLive_)[static_cast<size_t>(s)]; // (audio thread: the copy the engine reads this block)
                live = granularSettings(s);
                live.bpm = synthParams_.bpm;
                slot.granularSettings = &live;
            }
            slot.playheads = &playheads_[static_cast<size_t>(s)];
            slot.table = slot.granular != nullptr ? &moder::builtinWavetable(moder::Waveform::Sine) : nullptr;
            break;
        case params::TypeMultisample:
            // As noise: the engine plays the samples; the table only marks the slot as active (none until loaded).
            slot.multisample = sources_.getMultisample(s);
            slot.playheads = &playheads_[static_cast<size_t>(s)];
            slot.table = slot.multisample != nullptr ? &moder::builtinWavetable(moder::Waveform::Sine) : nullptr;
            break;
        default:
            slot.table = nullptr;
            break;
        }
        if (slot.noise) {
            slot.unison = 1;
            slot.stack = 0;
        }
        if (slot.noise || slot.fm || slot.physical || slot.pd || slot.multisample != nullptr || slot.spectral != nullptr || slot.waveChain != nullptr
            || slot.granular != nullptr) {
            slot.phase = 0.0f;
            slot.pulseWidth = 0.0f;
            slot.analog = nullptr;
        }
        for (size_t w = 0; w < sp.warpMode.size(); ++w) {
            slot.warp.mode[w] = static_cast<moder::WarpMode>(juce::jlimit(0, moder::kNumWarpModes - 1, static_cast<int>(sp.warpMode[w]->load())));
            slot.warp.amount[w] = sp.warpAmount[w]->load();
            slot.warp.second[w] = sp.warpSecond[w]->load();
            slot.warp.src[w] = juce::jlimit(0, moder::kNumGeneratorSlots - 1, static_cast<int>(sp.warpSource[w]->load()));
        }
        if (slot.multisample != nullptr || slot.vco64 || slot.physical || slot.pd)
            slot.warp = moder::WarpStack{}; // warps don't apply to samples (yet), the VCO64 chip oscillator or phase distortion
        if (slot.spectral != nullptr || slot.granular != nullptr || slot.waveChain != nullptr)
            slot.warp.mode.fill(moder::WarpMode::Off); // no warps: the amounts are the spectral / granular / chain macros
        // Spectral stages play a baked copy of the source once it's ready (until then the plain source).
        if (slot.table != nullptr && slot.warp.anySpectral())
            if (const auto* baked = sources_.get(s, SourceKind::Warped)) {
                slot.table = baked;
                slot.pulseWidth = 0.0f; // baked in
                slot.analog = nullptr;  // analog character is not carried through a bake
            }
        {
            const int os = juce::jlimit(0, params::kOversampleAuto, static_cast<int>(sp.oversample->load()));
            slot.oversample = os == params::kOversampleAuto || !params::kOversampleUserSelectable ? 0 : 1 << os; // 0 = auto
        }
    }
    } // oscillators
    readPath(params::kVoicePath, p.voicePath);

    p.env1 = envs_[0].read();
    for (size_t e = 0; e < p.modEnv.size(); ++e)
        p.modEnv[e] = envs_[e + 1].read();
    for (size_t e = 0; e < p.envAmount.size(); ++e)
        p.envAmount[e] = envs_[e].amount->load();
    for (size_t l = 0; l < p.lfo.size(); ++l) {
        const auto& lp = lfos_[l];
        auto& ls = p.lfo[l];
        ls.shape = static_cast<moder::LfoShape>(juce::jlimit(0, static_cast<int>(moder::LfoShape::Count) - 1, static_cast<int>(lp.shape->load())));
        ls.rateHz = lp.rate->load();
        ls.sync = lp.sync->load() > 0.5f;
        ls.division = static_cast<int>(lp.division->load());
        ls.trigger = static_cast<moder::LfoTrigger>(juce::jlimit(0, static_cast<int>(moder::LfoTrigger::Count) - 1, static_cast<int>(lp.trigger->load())));
        ls.phase = lp.phase->load();
        ls.delay = lp.delay->load() * 0.001f;
        ls.fade = lp.fade->load() * 0.001f;
        ls.smooth = lp.smooth->load();
        ls.amount = lp.amount->load();
        ls.global = lp.global->load() > 0.5f;
        for (size_t k = 0; k < ls.pull.size(); ++k)
            ls.pull[k] = lfoPull_[l][k].load(std::memory_order_relaxed);
    }
    for (size_t q = 0; q < p.modSeq.size(); ++q) {
        const auto& sp = modSeqs_[q];
        auto& ss = p.modSeq[q];
        ss.steps = playingModSeqSteps(static_cast<int>(q));
        ss.length = juce::jlimit(1, moder::kModSeqMaxSteps, juce::roundToInt(sp.length->load()));
        ss.rateHz = sp.rate->load();
        ss.sync = sp.sync->load() > 0.5f;
        ss.division = juce::jlimit(0, static_cast<int>(moder::kLfoDivisions.size()) - 1, juce::roundToInt(sp.division->load()));
        ss.trigger = sp.trigger->load() > 0.5f ? moder::ModSeqTrigger::Retrigger : moder::ModSeqTrigger::Free;
        ss.swing = sp.swing->load();
        ss.glide = sp.glide->load();
        ss.amount = sp.amount->load();
        ss.gate = sp.gate->load();
    }
    for (size_t q = 0; q < p.envSeq.size(); ++q) {
        const auto& ep = envSeqs_[q];
        auto& es = p.envSeq[q];
        es.shape = envSeqPattern(static_cast<int>(q), envSeqPatternIndex(static_cast<int>(q)));
        es.mode = ep.mode->load() > 0.5f ? moder::EnvSeqMode::Loop : moder::EnvSeqMode::OneShot;
        es.rateHz = ep.rate->load();
        es.sync = ep.sync->load() > 0.5f;
        es.division = juce::jlimit(0, static_cast<int>(moder::kLfoDivisions.size()) - 1, juce::roundToInt(ep.division->load()));
        es.trigger = ep.trigger->load() > 0.5f ? moder::ModSeqTrigger::Retrigger : moder::ModSeqTrigger::Free;
        es.amount = ep.amount->load();
        es.bipolar = ep.bipolar->load() > 0.5f;
    }
    // Matrix: route m = slot m (so the engine's per-route display offsets map back to slots)
    p.mod.count = params::kNumModSlots;
    for (size_t m = 0; m < modSlots_.size(); ++m) {
        const auto& mp = modSlots_[m];
        auto& r = p.mod.routes[m];
        const bool on = mp.on->load() > 0.5f;
        r.source = on ? static_cast<moder::ModSource>(juce::jlimit(0, static_cast<int>(moder::ModSource::Count) - 1,
                                                                   static_cast<int>(mp.source->load())))
                      : moder::ModSource::None;
        r.target = moder::ModTarget::unpack(modTargets_[m].load(std::memory_order_relaxed));
        r.amount = mp.amount->load();
        r.bipolar = mp.bipolar->load() > 0.5f;
    }

    for (size_t m = 0; m < macros_.size(); ++m)
        p.macros[m] = macros_[m]->load();
    p.voiceMode = static_cast<moder::VoiceMode>(juce::jlimit(0, 2, static_cast<int>(voiceMode_->load())));
    p.glideSeconds = glideTime_->load() * 0.001f;
    p.glideAlways = glideAlways_->load() > 0.5f;
    synth_.setParameters(p);
}

void ModerProcessor::handleMidi(const juce::MidiMessage& msg) {
    if (msg.isNoteOn()) {
        // Keys always play their voices; the arp sequencers only gate (and transpose) the envelopes routed to them.
        const int note = msg.getNoteNumber();
        heldVelocity_[static_cast<size_t>(note)].store(msg.getVelocity(), std::memory_order_relaxed);
        arpSeqPlayer_.keyDown(note);
        synth_.noteOn(note, msg.getFloatVelocity());
    } else if (msg.isNoteOff()) {
        const int note = msg.getNoteNumber();
        heldVelocity_[static_cast<size_t>(note)].store(0, std::memory_order_relaxed);
        arpSeqPlayer_.keyUp(note);
        synth_.noteOff(note);
    } else if (msg.isAllNotesOff() || msg.isAllSoundOff()) {
        arpSeqPlayer_.allKeysUp();
        for (auto& v : heldVelocity_)
            v.store(0, std::memory_order_relaxed);
        synth_.allNotesOff();
    } else if (msg.isController()) {
        const int cc = msg.getControllerNumber(), value = msg.getControllerValue();
        if (cc == 1)
            synth_.setModWheel(static_cast<float>(value) / 127.0f);
        for (int q = 0; q < moder::kNumModSeqs; ++q)
            if (cc > 0 && juce::roundToInt(modSeqs_[static_cast<size_t>(q)].cc->load()) == cc)
                selectModSeqPatternFromMidi(q, params::modSeqPatternFromCc(value));
        for (int q = 0; q < moder::kNumArpSeqs; ++q)
            if (cc > 0 && juce::roundToInt(arpSeqs_[static_cast<size_t>(q)].cc->load()) == cc)
                selectArpSeqPatternFromMidi(q, params::modSeqPatternFromCc(value));
        for (int q = 0; q < moder::kNumEnvSeqs; ++q)
            if (cc > 0 && juce::roundToInt(envSeqs_[static_cast<size_t>(q)].cc->load()) == cc)
                selectEnvSeqPatternFromMidi(q, params::modSeqPatternFromCc(value));
    } else if (msg.isChannelPressure())
        synth_.setAftertouch(static_cast<float>(msg.getChannelPressureValue()) / 127.0f);
}

void ModerProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    applyAutomation();
    bool playing = false;
    double ppq = 0.0;
    if (auto* head = getPlayHead())
        if (const auto pos = head->getPosition()) {
            if (const auto bpm = pos->getBpm())
                synthParams_.bpm = *bpm;
            playing = pos->getIsPlaying();
            ppq = pos->getPpqPosition().orFallback(0.0);
        }
    synth_.setTransport(playing, ppq);
    arpSeqPlayer_.setTransport(playing, ppq);
    pullParameters(); // grabs the current source pointers; they stay valid until audioBlockFinished() x2
    pullArpSeqParameters();
    collectGlobalTargets();
    synth_.beginBlock(); // (the global targets' values over this block, for the buses below)

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    if (busBuffer_.getNumSamples() < numSamples) { // a host that breaks its promised block size
        busBuffer_.setSize(2 * params::kNumBuses, numSamples, false, false, true);
        mainBuffer_.setSize(2, numSamples, false, false, true);
    }
    // The synth renders main (stereo) and the three buses; they get their effects, the buses join main,
    // main gets its effects, then the result goes to the host's channels.
    auto* const* channels = mainBuffer_.getArrayOfWritePointers();
    auto* const* buses = busBuffer_.getArrayOfWritePointers();

    for (auto& ph : playheads_)
        ph.beginBlock();
    keyboardState_.processNextMidiBuffer(midi, 0, numSamples, true); // adds the editor's audition notes
    // Render up to each MIDI event (and each arp sequencer note) so note timing is sample accurate.
    int pos = 0;
    for (const auto meta : midi) {
        const int eventPos = juce::jlimit(0, numSamples, meta.samplePosition);
        if (eventPos > pos)
            renderSequenced(channels, buses, pos, eventPos);
        handleMidi(meta.getMessage());
    }
    renderSequenced(channels, buses, pos, numSamples);
    for (int q = 0; q < moder::kNumArpSeqs; ++q)
        uiVoices_.arpSeqStep[static_cast<size_t>(q)].store(arpSeqPlayer_.playingStep(q), std::memory_order_relaxed);

    // Buses sent straight to an output pair (bus1_out): pair 0..3, -1 = into main, -2 = its pair is off (silent:
    // a bus sent out never joins main)
    auto auxPairFits = [&](int pair) {
        const auto* b = getBus(false, pair);
        return b != nullptr && b->getNumberOfChannels() == 2 && b->getChannelIndexInProcessBlockBuffer(1) < numChannels;
    };
    std::array<int, params::kNumBuses> directPair{};
    std::array<std::array<float, 4>, params::kNumBuses> directGain{}; // from l, from r, to l, to r
    for (int bus = 0; bus < params::kNumBuses; ++bus) {
        const int choice = juce::roundToInt(buses_[static_cast<size_t>(bus)].output->load());
        const int pair = choice - 1;
        directPair[static_cast<size_t>(bus)] =
            pair < 0 || pair >= params::kNumOutputPairs ? -1 : pair == 0 || auxPairFits(pair) ? pair : -2; // -2: silent
    }
    {
        juce::AudioBuffer<float> mainView(mainBuffer_.getArrayOfWritePointers(), 2, numSamples);
        for (int bus = 0; bus < params::kNumBuses; ++bus) {
            juce::AudioBuffer<float> view(busBuffer_.getArrayOfWritePointers() + 2 * bus, 2, numSamples);
            processBusFx(bus, view);
            auto& g0l = busGain_[static_cast<size_t>(2 * bus)];
            auto& g0r = busGain_[static_cast<size_t>(2 * bus + 1)];
            const auto g = busGains(bus, 0);
            if (!busGainPrimed_) {
                g0l = g[0];
                g0r = g[1];
            }
            // Ramp from the last gains to the new ones. Modulated volume / pan: applied here, per 64 samples
            // (the bus then joins at unity); otherwise one ramp over the block, applied where it goes.
            float fromL = g0l, fromR = g0r, gl = g[0], gr = g[1];
            const auto& mt = busModTarget_[static_cast<size_t>(bus)];
            if (mt[0] >= 0 || mt[1] >= 0) {
                applyModulatedGain(view, bus, g0l, g0r);
                fromL = fromR = gl = gr = 1.0f;
            } else {
                g0l = gl;
                g0r = gr;
            }
            const bool silent = directPair[static_cast<size_t>(bus)] == -2;
            busPeak_[static_cast<size_t>(bus)] = {silent ? 0.0f : view.getMagnitude(0, 0, numSamples) * std::max(fromL, gl),
                                                  silent ? 0.0f : view.getMagnitude(1, 0, numSamples) * std::max(fromR, gr)};
            if (directPair[static_cast<size_t>(bus)] >= 0)
                directGain[static_cast<size_t>(bus)] = {fromL, fromR, gl, gr}; // written out after main
            else if (directPair[static_cast<size_t>(bus)] == -1) {
                mainView.addFromWithRamp(0, 0, view.getReadPointer(0), numSamples, fromL, gl);
                mainView.addFromWithRamp(1, 0, view.getReadPointer(1), numSamples, fromR, gr);
            }
        }
        busGainPrimed_ = true;
        processBusFx(params::kMainBus, mainView);
        // Main's own volume / pan, after its effects
        const auto g = busGains(params::kMainBus, 0);
        if (!mainGainPrimed_) {
            mainGain_ = g;
            mainGainPrimed_ = true;
        }
        const auto& mt = busModTarget_[static_cast<size_t>(params::kMainBus)];
        if (mt[0] >= 0 || mt[1] >= 0) {
            applyModulatedGain(mainView, params::kMainBus, mainGain_[0], mainGain_[1]);
        } else {
            mainView.applyGainRamp(0, 0, numSamples, mainGain_[0], g[0]);
            mainView.applyGainRamp(1, 0, numSamples, mainGain_[1], g[1]);
            mainGain_ = g;
        }
        busPeak_[static_cast<size_t>(params::kMainBus)] = {mainView.getMagnitude(0, 0, numSamples),
                                                           mainView.getMagnitude(1, 0, numSamples)};
    }
    renderAudition(numSamples);
    // (the host's buffer may hold fewer channels than the layout says: trust the buffer)
    juce::AudioBuffer<float> mainOut(buffer.getArrayOfWritePointers(), juce::jmin(numChannels, getMainBusNumOutputChannels()),
                                     numSamples);
    if (mainOut.getNumChannels() == 1) {
        mainOut.copyFrom(0, 0, mainBuffer_, 0, 0, numSamples);
        mainOut.addFrom(0, 0, mainBuffer_, 1, 0, numSamples);
        mainOut.applyGain(0, 0, numSamples, 0.5f);
    } else {
        for (int c = 0; c < mainOut.getNumChannels(); ++c)
            mainOut.copyFrom(c, 0, mainBuffer_, c % 2, 0, numSamples);
    }
    for (int c = mainOut.getNumChannels(); c < numChannels; ++c) // the aux pairs
        buffer.clear(c, 0, numSamples);
    for (int bus = 0; bus < params::kNumBuses; ++bus) {
        const int pair = directPair[static_cast<size_t>(bus)];
        if (pair < 0)
            continue;
        auto out = pair == 0 ? mainOut : getBusBuffer(buffer, false, pair);
        const auto& g = directGain[static_cast<size_t>(bus)];
        const float* l = busBuffer_.getReadPointer(2 * bus);
        const float* r = busBuffer_.getReadPointer(2 * bus + 1);
        if (out.getNumChannels() == 1) { // a mono main output
            out.addFromWithRamp(0, 0, l, numSamples, 0.5f * g[0], 0.5f * g[2]);
            out.addFromWithRamp(0, 0, r, numSamples, 0.5f * g[1], 0.5f * g[3]);
        } else if (out.getNumChannels() >= 2) {
            out.addFromWithRamp(0, 0, l, numSamples, g[0], g[2]);
            out.addFromWithRamp(1, 0, r, numSamples, g[1], g[3]);
        }
    }

    int newest = -1;
    for (int v = 0; v < UiVoices::kVoices; ++v) {
        const auto& voice = synth_.voice(v);
        const auto vs = static_cast<size_t>(v);
        for (int e = 0; e < moder::kNumEnvelopes; ++e)
            uiVoices_.envPos[static_cast<size_t>(e)][vs].store(voice.envelopePosition(e), std::memory_order_relaxed);
        for (int l = 0; l < moder::kNumLfos; ++l) // (a global LFO has no voices of its own)
            uiVoices_.lfoPhase[static_cast<size_t>(l)][vs].store(
                voice.isActive() && !synthParams_.lfo[static_cast<size_t>(l)].global ? static_cast<float>(voice.lfoPhase(l)) : -1.0f,
                std::memory_order_relaxed);
        uiVoices_.age[vs].store(voice.age(), std::memory_order_relaxed);
        if (const int pw = uiVoices_.pdWatch.load(std::memory_order_relaxed); pw >= 0 && pw < params::kNumSlotKeys) {
            const auto& st = voice.oscillator(params::keyOsc(pw) - 1).pdVoice(static_cast<size_t>(params::keySlot(pw)));
            auto& live = uiVoices_.pdLive[vs];
            const bool on = voice.isActive() && st.started;
            for (size_t i = 0; i < 6; ++i) {
                const auto& e = st.env[i / 3][i % 3];
                live[i].store(on ? static_cast<float>(e.step + (e.released ? 100 : 0)) : -1.0f, std::memory_order_relaxed);
                live[6 + i].store(static_cast<float>(e.value), std::memory_order_relaxed);
            }
        }
        if (voice.isActive() && (newest < 0 || voice.age() > synth_.voice(newest).age()))
            newest = v;
    }
    for (int l = 0; l < moder::kNumLfos; ++l) {
        const auto ls = static_cast<size_t>(l);
        if (synthParams_.lfo[ls].global) { // runs with or without notes
            uiVoices_.newestLfoPhase[ls].store(static_cast<float>(synth_.globalLfoPhase(l)), std::memory_order_relaxed);
            uiVoices_.lfoValue[ls].store(synth_.globalLfoValue(l), std::memory_order_relaxed);
            continue;
        }
        const bool free = synthParams_.lfo[ls].trigger == moder::LfoTrigger::Free;
        uiVoices_.newestLfoPhase[ls].store(newest < 0 ? -1.0f : static_cast<float>(free ? synth_.freeLfoPhase(l) : synth_.voice(newest).lfoPhase(l)),
                                           std::memory_order_relaxed);
        uiVoices_.lfoValue[ls].store(newest < 0 ? 0.0f : synth_.voice(newest).lfoValue(l), std::memory_order_relaxed);
    }
    for (int q = 0; q < moder::kNumModSeqs; ++q) {
        const bool free = synthParams_.modSeq[static_cast<size_t>(q)].trigger == moder::ModSeqTrigger::Free;
        uiVoices_.modSeqPhase[static_cast<size_t>(q)].store(
            free ? static_cast<float>(synth_.freeModSeqPhase(q)) : newest < 0 ? -1.0f : static_cast<float>(synth_.voice(newest).modSeqPhase(q)),
            std::memory_order_relaxed);
    }
    for (int q = 0; q < moder::kNumEnvSeqs; ++q) {
        const bool free = synthParams_.envSeq[static_cast<size_t>(q)].trigger == moder::ModSeqTrigger::Free;
        const auto& es = synthParams_.envSeq[static_cast<size_t>(q)];
        uiVoices_.envSeqPos[static_cast<size_t>(q)].store(
            free ? static_cast<float>(moder::envSeqWrap(es, synth_.freeEnvSeqPos(q)))
                 : newest < 0 ? -1.0f : static_cast<float>(synth_.voice(newest).envSeqPos(q)),
            std::memory_order_relaxed);
    }
    // Lane meters: the loudest voice's peak, held and decaying (about 20 dB a second), so a UI timer sees it
    {
        const float decay = std::pow(0.1f, static_cast<float>(numSamples / getSampleRate()));
        auto hold = [decay](std::atomic<float>& a, float peak) {
            a.store(std::max(peak, a.load(std::memory_order_relaxed) * decay), std::memory_order_relaxed);
        };
        for (int pa = 0; pa < moder::kNumPaths; ++pa)
            for (int l = 0; l < moder::kNumLanes; ++l) {
                float peakL = 0.0f, peakR = 0.0f;
                for (int v = 0; v < UiVoices::kVoices; ++v)
                    if (synth_.voice(v).isActive()) {
                        peakL = std::max(peakL, synth_.voice(v).lanePeak(l, 0));
                        peakR = std::max(peakR, synth_.voice(v).lanePeak(l, 1));
                    }
                auto& level = uiVoices_.laneLevel[static_cast<size_t>(pa)][static_cast<size_t>(l)];
                hold(level[0], peakL);
                hold(level[1], peakR);
                hold(uiVoices_.lanePeak[static_cast<size_t>(pa)][static_cast<size_t>(l)], std::max(peakL, peakR));
            }
        for (int b = 0; b < params::kNumFxBuses; ++b)
            for (int c = 0; c < 2; ++c)
                hold(uiVoices_.busLevel[static_cast<size_t>(b)][static_cast<size_t>(c)], busPeak_[static_cast<size_t>(b)][static_cast<size_t>(c)]);
    }
    for (int m = 0; m < moder::kMaxModRoutes; ++m)
        uiVoices_.modOffset[static_cast<size_t>(m)].store(synth_.routeIsGlobal(m) ? synth_.globalModOffset(m)
                                                          : newest < 0             ? 0.0f
                                                                                   : synth_.voice(newest).modOffset(m),
                                                          std::memory_order_relaxed);

    sources_.audioBlockFinished();
}

void ModerProcessor::UiVoices::newestLfo(std::array<float, kVoices>& phases, int count, int lfo) const {
    std::array<float, kVoices> all{};
    std::array<std::uint64_t, kVoices> ages{};
    for (size_t v = 0; v < all.size(); ++v) {
        all[v] = lfoPhase[static_cast<size_t>(lfo)][v].load(std::memory_order_relaxed);
        ages[v] = age[v].load(std::memory_order_relaxed);
    }
    phases.fill(-1.0f);
    for (int n = 0; n < count; ++n) {
        int best = -1;
        for (size_t v = 0; v < all.size(); ++v)
            if (all[v] >= 0.0f && phases[v] < 0.0f && (best < 0 || ages[v] > ages[static_cast<size_t>(best)]))
                best = static_cast<int>(v);
        if (best < 0)
            break;
        phases[static_cast<size_t>(best)] = all[static_cast<size_t>(best)];
    }
}

void ModerProcessor::UiVoices::newest(std::array<float, kVoices>& pos, int count, int env) const {
    std::array<float, kVoices> all{};
    std::array<std::uint64_t, kVoices> ages{};
    for (size_t v = 0; v < all.size(); ++v) {
        all[v] = envPos[static_cast<size_t>(env)][v].load(std::memory_order_relaxed);
        ages[v] = age[v].load(std::memory_order_relaxed);
    }
    pos.fill(-1.0f);
    for (int n = 0; n < count; ++n) {
        int best = -1;
        for (size_t v = 0; v < all.size(); ++v)
            if (all[v] >= 0.0f && pos[v] < 0.0f && (best < 0 || ages[v] > ages[static_cast<size_t>(best)]))
                best = static_cast<int>(v);
        if (best < 0)
            break;
        pos[static_cast<size_t>(best)] = all[static_cast<size_t>(best)];
    }
}

ModerProcessor::~ModerProcessor() { warpPoller_.stopTimer(); }

moder::WarpStack ModerProcessor::readWarpStack(int slot) const {
    const auto& sp = slots_[static_cast<size_t>(slot)];
    moder::WarpStack ws;
    for (size_t w = 0; w < ws.mode.size(); ++w) {
        ws.mode[w] = static_cast<moder::WarpMode>(juce::jlimit(0, moder::kNumWarpModes - 1, static_cast<int>(sp.warpMode[w]->load())));
        ws.amount[w] = sp.warpAmount[w]->load();
        ws.second[w] = sp.warpSecond[w]->load();
        ws.src[w] = juce::jlimit(0, moder::kNumGeneratorSlots - 1, static_cast<int>(sp.warpSource[w]->load()));
    }
    return ws;
}

void ModerProcessor::updateWarpBakes() {
    updateCustomBakes();
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        const auto& sp = slots_[static_cast<size_t>(s)];
        const int type = static_cast<int>(sp.type->load());
        auto stack = readWarpStack(s);
        // only the spectral stages matter for the bake
        for (size_t w = 0; w < stack.mode.size(); ++w)
            if (moder::warpKind(stack.mode[w]) != moder::WarpKind::Spectral)
                stack.mode[w] = moder::WarpMode::Off;
        const auto source = type == params::TypeOff || !stack.anySpectral() ? nullptr : slotTableForDisplay(s);

        WarpKey key;
        if (source != nullptr) {
            key.source = source.get();
            key.stack = stack;
            key.index = type == params::TypeWavetable ? sp.index->load() : 0.0f;
            key.width = type == params::TypeBasic && static_cast<int>(sp.shape->load()) == params::ShapePulse
                            ? basicSource(params::ShapePulse, sp.width->load(), 0).pulseWidth : 0.0f;
        }
        auto& last = warpKeys_[static_cast<size_t>(s)];
        if (key == last)
            continue;
        last = key;
        sources_.requestWarp(s, source, key.index, key.width, key.stack);
    }
}

// ---------------------------------------------------------------------------------------------
// Custom (sculpted) waves

std::vector<std::vector<float>> ModerProcessor::customFrames(int slot) const {
    constexpr size_t kN = moder::kCustomCycleSize;
    std::vector<std::vector<float>> frames;
    juce::MemoryBlock block;
    const auto text = apvts_.state.getProperty(params::slotFramesProperty(slot)).toString();
    if (text.isNotEmpty() && block.fromBase64Encoding(text) && block.getSize() >= 4) {
        std::uint32_t count = 0;
        std::memcpy(&count, block.getData(), 4);
        if (count >= 1 && count <= static_cast<std::uint32_t>(moder::kMaxCustomFrames) && block.getSize() == 4 + count * kN * 2) {
            const auto* q = reinterpret_cast<const std::int16_t*>(static_cast<const char*>(block.getData()) + 4);
            for (std::uint32_t f = 0; f < count; ++f) {
                std::vector<float> cycle(kN);
                for (size_t i = 0; i < kN; ++i)
                    cycle[i] = static_cast<float>(q[f * kN + i]) / 32767.0f;
                frames.push_back(std::move(cycle));
            }
            return frames;
        }
    }
    // v1 state: a single float cycle
    const auto legacy = apvts_.state.getProperty(params::slotCycleProperty(slot)).toString();
    if (legacy.isNotEmpty() && block.fromBase64Encoding(legacy) && block.getSize() == sizeof(float) * kN) {
        std::vector<float> cycle(kN);
        std::memcpy(cycle.data(), block.getData(), block.getSize());
        frames.push_back(std::move(cycle));
    }
    return frames;
}

void ModerProcessor::setCustomFrames(int slot, const std::vector<std::vector<float>>& frames) {
    constexpr size_t kN = moder::kCustomCycleSize;
    const auto count = static_cast<std::uint32_t>(std::min<size_t>(frames.size(), moder::kMaxCustomFrames));
    juce::MemoryBlock block(4 + count * kN * 2, true);
    std::memcpy(block.getData(), &count, 4);
    auto* q = reinterpret_cast<std::int16_t*>(static_cast<char*>(block.getData()) + 4);
    for (std::uint32_t f = 0; f < count; ++f)
        for (size_t i = 0; i < kN && i < frames[f].size(); ++i)
            q[f * kN + i] = static_cast<std::int16_t>(std::lround(std::clamp(frames[f][i], -1.0f, 1.0f) * 32767.0f));
    apvts_.state.setProperty(params::slotFramesProperty(slot), block.toBase64Encoding(), nullptr);
    apvts_.state.removeProperty(params::slotCycleProperty(slot), nullptr);
}

moder::Moods ModerProcessor::customMoods(int slot) const {
    moder::Moods m{};
    for (int i = 0; i < moder::kNumMoods; ++i)
        if (auto* v = apvts_.getRawParameterValue(params::moodId(slot, i)))
            m[static_cast<size_t>(i)] = v->load();
    return m;
}

void ModerProcessor::resetCustomMoods(int slot) {
    for (int i = 0; i < moder::kNumMoods; ++i)
        if (auto* p = apvts_.getParameter(params::moodId(slot, i)))
            p->setValueNotifyingHost(p->convertTo0to1(0.0f));
}

void ModerProcessor::setCustomPreview(int slot, const std::vector<moder::Harmonics>* frames) {
    auto& c = custom_[static_cast<size_t>(slot)];
    if (frames != nullptr)
        c.preview = *frames;
    else if (!c.preview)
        return;
    else
        c.preview.reset();
    ++c.previewVersion;
}

void ModerProcessor::sculptFromSource(int slot) {
    const auto& sp = slots_[static_cast<size_t>(slot)];
    const int type = static_cast<int>(sp.type->load());
    if (type == params::TypeCustom)
        return;
    auto normalised = [](const std::vector<float>& cycle) { return moder::harmonicsToCycle(moder::cycleToHarmonics(cycle)); };
    std::vector<std::vector<float>> frames;
    if (const auto table = slotTableForDisplay(slot)) {
        if (type == params::TypeWavetable && table->numFrames() > 1) {
            // keep the table: every frame (resampled to at most kMaxCustomFrames), so the Index knob still sweeps it
            const int n = std::min(table->numFrames(), moder::kMaxCustomFrames);
            for (int f = 0; f < n; ++f) {
                const float idx = n > 1 ? static_cast<float>(f) / static_cast<float>(n - 1) : 0.0f;
                frames.push_back(normalised(moder::sampleCycle(*table, idx, 0.0f, moder::kCustomCycleSize)));
            }
        } else {
            const float index = type == params::TypeWavetable ? sp.index->load() : 0.0f;
            const float width = type == params::TypeBasic && static_cast<int>(sp.shape->load()) == params::ShapePulse
                                    ? basicSource(params::ShapePulse, sp.width->load(), 0).pulseWidth : 0.0f;
            frames.push_back(normalised(moder::sampleCycle(*table, index, width, moder::kCustomCycleSize)));
        }
    } else {
        frames.push_back(normalised(moder::sampleCycle(moder::builtinWavetable(moder::Waveform::Sine), 0.0f, 0.0f, moder::kCustomCycleSize)));
    }
    setCustomFrames(slot, frames);
    resetCustomMoods(slot);
    if (auto* p = apvts_.getParameter(params::keyId(slot, "type")))
        p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(params::TypeCustom)));
}

void ModerProcessor::updateCustomBakes() {
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        auto& c = custom_[static_cast<size_t>(s)];
        if (static_cast<int>(slots_[static_cast<size_t>(s)].type->load()) != params::TypeCustom) {
            c.sentValid = false;
            continue;
        }
        auto text = apvts_.state.getProperty(params::slotFramesProperty(s)).toString();
        if (text.isEmpty())
            text = apvts_.state.getProperty(params::slotCycleProperty(s)).toString();
        if (text.isEmpty()) { // switched to Custom from the type menu: start from a sine
            setCustomFrames(s, {moder::harmonicsToCycle(moder::cycleToHarmonics(
                                   moder::sampleCycle(moder::builtinWavetable(moder::Waveform::Sine), 0.0f, 0.0f, moder::kCustomCycleSize)))});
            text = apvts_.state.getProperty(params::slotFramesProperty(s)).toString();
        }
        if (text != c.text) {
            c.text = text;
            c.base.clear();
            for (const auto& cycle : customFrames(s))
                c.base.push_back(moder::cycleToHarmonics(cycle));
            if (c.base.empty())
                c.base.push_back(moder::Harmonics(2));
            ++c.cycleVersion;
        }
        const auto moods = customMoods(s);
        const bool previewing = c.preview.has_value();
        if (c.sentValid && c.sentCycle == c.cycleVersion && c.sentPreview == c.previewVersion && c.sentMoods == moods
            && c.sentScope == c.moodScope)
            continue;
        c.sentValid = true;
        c.sentCycle = c.cycleVersion;
        c.sentPreview = c.previewVersion;
        c.sentMoods = moods;
        c.sentScope = c.moodScope;
        if (previewing) {
            sources_.requestCustom(s, *c.preview);
        } else {
            std::vector<moder::Harmonics> frames;
            frames.reserve(c.base.size());
            for (size_t f = 0; f < c.base.size(); ++f)
                frames.push_back(c.moodScope < 0 || static_cast<size_t>(c.moodScope) == f ? moder::applyMoods(c.base[f], moods) : c.base[f]);
            sources_.requestCustom(s, std::move(frames));
        }
    }
}

std::shared_ptr<const moder::Wavetable> ModerProcessor::slotBakedForDisplay(int slot) const {
    if (!readWarpStack(slot).anySpectral())
        return nullptr;
    return sources_.current(slot, SourceKind::Warped);
}

std::shared_ptr<const moder::Wavetable> ModerProcessor::slotTableForDisplay(int slot) const {
    const auto& sp = slots_[static_cast<size_t>(slot)];
    switch (static_cast<int>(sp.type->load())) {
    case params::TypeBasic:
        // Built-ins live forever: non-owning pointer.
        return {std::shared_ptr<const moder::Wavetable>{}, basicSource(static_cast<int>(sp.shape->load()), 0.5f, 0).table};
    case params::TypeWaveform:
        return sources_.current(slot, SourceKind::Waveform);
    case params::TypeWavetable:
        return sources_.current(slot, SourceKind::Wavetable);
    case params::TypeCustom:
        return sources_.current(slot, SourceKind::Custom);
    default:
        return nullptr;
    }
}

std::shared_ptr<const moder::Multisample> ModerProcessor::slotMultisampleForDisplay(int slot) const {
    if (static_cast<int>(slots_[static_cast<size_t>(slot)].type->load()) != params::TypeMultisample)
        return nullptr;
    return sources_.currentMultisample(slot);
}

std::shared_ptr<const moder::SpectralSource> ModerProcessor::slotSpectralForDisplay(int slot) const {
    if (static_cast<int>(slots_[static_cast<size_t>(slot)].type->load()) != params::TypeSpectral)
        return nullptr;
    return sources_.currentSpectral(slot);
}

std::shared_ptr<const moder::GranularSource> ModerProcessor::slotGranularForDisplay(int slot) const {
    if (static_cast<int>(slots_[static_cast<size_t>(slot)].type->load()) != params::TypeGranular)
        return nullptr;
    return sources_.currentGranular(slot);
}

std::shared_ptr<const moder::WaveChain> ModerProcessor::slotWaveChainForDisplay(int slot) const {
    if (static_cast<int>(slots_[static_cast<size_t>(slot)].type->load()) != params::TypeWaveChain)
        return nullptr;
    return sources_.currentWaveChain(slot);
}

const moder::AnalogTable* ModerProcessor::slotAnalogForDisplay(int slot) const {
    const auto& sp = slots_[static_cast<size_t>(slot)];
    if (static_cast<int>(sp.type->load()) != params::TypeBasic)
        return nullptr;
    return basicSource(static_cast<int>(sp.shape->load()), 0.5f, static_cast<int>(sp.model->load())).analog;
}

// ---------------------------------------------------------------------------------------------
// Generator sources

juce::File ModerProcessor::presetRoot() {
#ifdef MODER_PRESET_DIR
    if (const juce::File configured{MODER_PRESET_DIR}; configured.isDirectory())
        return configured;
#endif
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Moder/Presets");
}

juce::File ModerProcessor::wavetableRoot() { return presetRoot().getChildFile("Wavetables"); }
juce::File ModerProcessor::multisampleRoot() { return presetRoot().getChildFile("Multisamples"); }
juce::File ModerProcessor::oneShotRoot() { return presetRoot().getChildFile("OneShots"); }

juce::Identifier ModerProcessor::pathProperty(int slot, SourceKind kind) {
    if (kind == SourceKind::Spectral)
        return params::slotSpectralProperty(slot);
    if (kind == SourceKind::Granular)
        return params::slotGranularProperty(slot);
    return kind == SourceKind::Multisample ? params::slotMultisampleProperty(slot)
                                           : params::slotPathProperty(slot, kind == SourceKind::Wavetable);
}

namespace {

// The .wav files loadWavetable() uses as frames of `dir`, in its order.
std::vector<std::filesystem::path> wavetableFrames(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        auto ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (entry.is_regular_file(ec) && ext == ".wav")
            files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    if (files.size() > static_cast<size_t>(moder::Wavetable::kMaxFrames))
        files.resize(static_cast<size_t>(moder::Wavetable::kMaxFrames));
    return files;
}

} // namespace

void ModerProcessor::setSlotSource(int slot, SourceKind kind, const juce::File& chosen) {
    auto file = chosen;

    // A single-cycle file as a wavetable would be one frame: Index would do nothing. Use its folder as
    // the wavetable instead (one frame per file, e.g. Wavetables/Moder/Cycles) and point Index at that file.
    if (kind == SourceKind::Wavetable && file.existsAsFile() &&
        moder::wavetableFrameCount(file.getFullPathName().toStdString()) <= 1) {
        const auto frames = wavetableFrames(file.getParentDirectory().getFullPathName().toStdString());
        const auto it = std::find(frames.begin(), frames.end(), std::filesystem::path(file.getFullPathName().toStdString()));
        if (frames.size() > 1 && it != frames.end()) {
            const auto position = static_cast<float>(it - frames.begin()) / static_cast<float>(frames.size() - 1);
            file = file.getParentDirectory();
            if (auto* index = apvts_.getParameter(params::keyId(slot, "index")))
                index->setValueNotifyingHost(index->convertTo0to1(position));
        }
    }

    const juce::String stored = file != juce::File{} ? storedPath(file) : juce::String{};
    apvts_.state.setProperty(pathProperty(slot, kind), stored, nullptr);
    if (kind == SourceKind::Spectral) {
        requestSpectralSource(slot);
        return;
    }
    if (kind == SourceKind::Granular) {
        requestGranularSource(slot);
        return;
    }
    if (kind == SourceKind::Multisample) {
        // The SFZ is only read: the slot plays (and the zone editor edits) the map made from it
        if (auto old = zoneMapTree(slot); old.isValid())
            apvts_.state.removeChild(old, nullptr);
        std::string error;
        if (file == juce::File{})
            sources_.requestMultisample(slot, std::nullopt);
        else if (auto map = importSfz(file, error))
            setZoneMap(slot, *map);
        else
            sources_.requestMultisample(slot, std::nullopt, error);
        return;
    }
    sources_.request(slot, kind, file == juce::File{} ? std::filesystem::path{}
                                                      : std::filesystem::path(file.getFullPathName().toStdString()));
}

juce::String ModerProcessor::storedPath(const juce::File& file) {
    const auto root = presetRoot();
    return file.isAChildOf(root) ? kPresetPrefix + file.getRelativePathFrom(root).replaceCharacter('\\', '/')
                                 : file.getFullPathName();
}

juce::File ModerProcessor::slotSource(int slot, SourceKind kind) const {
    return resolveStoredPath(apvts_.state.getProperty(pathProperty(slot, kind)).toString());
}

juce::File ModerProcessor::resolveStoredPath(const juce::String& stored) {
    if (stored.isEmpty())
        return {};
    if (stored.startsWith(kPresetPrefix)) {
        auto relative = stored.substring(static_cast<int>(std::strlen(kPresetPrefix)));
        // Older states point into the folder's previous lowercase name.
        if (relative.startsWith("wavetables/"))
            relative = "Wavetables/" + relative.substring(11);
        // The one-shots used to live under Multisamples.
        if (relative.startsWith("Multisamples/OneShots/"))
            relative = "OneShots/" + relative.substring(22);
        // The generated "Weird" wavetable folder was renamed to "Misc".
        if (relative.startsWith("Wavetables/Moder/Weird/"))
            relative = "Wavetables/Moder/Misc/" + relative.substring(23);
        return presetRoot().getChildFile(relative);
    }
    return juce::File{stored};
}

void ModerProcessor::requestSpectralSource(int slot) {
    const auto file = slotSource(slot, SourceKind::Spectral);
    if (file == juce::File{}) {
        sources_.requestSpectral(slot, std::nullopt, false);
        return;
    }
    if (file.hasFileExtension("sfz")) {
        // A multisample: every zone analysed, each note resynthesises its zone's sample from its root
        std::string error;
        auto map = moder::readSfz(file.getFullPathName().toStdString(), &error);
        if (!map)
            sources_.requestSpectral(slot, std::nullopt, false, error);
        else
            sources_.requestSpectral(slot, std::move(map), false);
        return;
    }
    moder::SampleMap map;
    map.name = file.getFileNameWithoutExtension().toStdString();
    moder::MapSample sample;
    sample.path = file.getFullPathName().toStdString();
    map.samples.push_back(sample);
    map.zones.push_back(moder::MapZone{});
    sources_.requestSpectral(slot, std::move(map), true);
}

void ModerProcessor::requestGranularSource(int slot) {
    const auto file = slotSource(slot, SourceKind::Granular);
    if (file == juce::File{}) {
        sources_.requestGranular(slot, std::nullopt, false);
        return;
    }
    if (file.hasFileExtension("sfz")) {
        // A multisample: each note plays grains from its zone, pitched from the zone's root
        std::string error;
        auto map = moder::readSfz(file.getFullPathName().toStdString(), &error);
        if (!map)
            sources_.requestGranular(slot, std::nullopt, false, error);
        else
            sources_.requestGranular(slot, std::move(map), false);
        return;
    }
    moder::SampleMap map;
    map.name = file.getFileNameWithoutExtension().toStdString();
    moder::MapSample sample;
    sample.path = file.getFullPathName().toStdString();
    map.samples.push_back(sample);
    map.zones.push_back(moder::MapZone{});
    sources_.requestGranular(slot, std::move(map), true);
}

void ModerProcessor::reloadAllSources() {
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        requestSpectralSource(s);
        requestGranularSource(s);
        requestWaveChainSources(s);
        if (zoneMapTree(s).isValid()) {
            requestZoneMap(s);
        } else if (const auto sfz = slotSource(s, SourceKind::Multisample); sfz != juce::File{}) {
            std::string error; // a state from before zone maps: read its .sfz into one
            if (auto map = importSfz(sfz, error))
                setZoneMap(s, *map);
            else
                sources_.requestMultisample(s, std::nullopt, error);
        } else {
            sources_.requestMultisample(s, std::nullopt);
        }
        for (auto kind : {SourceKind::Waveform, SourceKind::Wavetable}) {
            const auto file = slotSource(s, kind);
            sources_.request(s, kind, file == juce::File{} ? std::filesystem::path{}
                                                           : std::filesystem::path(file.getFullPathName().toStdString()));
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Zone maps (multisample slots)

namespace {

const juce::Identifier kZoneMapType{"ZONEMAP"}, kSampleType{"SAMPLE"}, kZoneType{"ZONE"};

juce::ValueTree zoneMapToTree(int slot, const moder::SampleMap& map) {
    juce::ValueTree t{kZoneMapType};
    t.setProperty("slot", slot, nullptr);
    t.setProperty("name", juce::String(map.name), nullptr);
    juce::StringArray warnings;
    for (const auto& w : map.warnings)
        warnings.add(juce::String(w));
    t.setProperty("warnings", warnings.joinIntoString("\n"), nullptr);
    for (const auto& s : map.samples) {
        juce::ValueTree c{kSampleType};
        c.setProperty("path", juce::String(s.path), nullptr);
        c.setProperty("start", s.start, nullptr);
        c.setProperty("end", s.end, nullptr);
        c.setProperty("loop", static_cast<int>(s.loop), nullptr);
        c.setProperty("loopStart", s.loopStart, nullptr);
        c.setProperty("loopEnd", s.loopEnd, nullptr);
        c.setProperty("crossfade", s.crossfade, nullptr);
        t.appendChild(c, nullptr);
    }
    for (const auto& z : map.zones) {
        juce::ValueTree c{kZoneType};
        c.setProperty("sample", z.sample, nullptr);
        c.setProperty("keyLo", z.keyLo, nullptr);
        c.setProperty("keyHi", z.keyHi, nullptr);
        c.setProperty("velLo", z.velLo, nullptr);
        c.setProperty("velHi", z.velHi, nullptr);
        c.setProperty("root", z.root, nullptr);
        c.setProperty("keyTrack", z.keyTrack, nullptr);
        c.setProperty("tune", z.tuneCents, nullptr);
        c.setProperty("gain", z.gainDb, nullptr);
        c.setProperty("pan", z.pan, nullptr);
        c.setProperty("velTrack", z.velTrack, nullptr);
        t.appendChild(c, nullptr);
    }
    return t;
}

moder::SampleMap zoneMapFromTree(const juce::ValueTree& t) {
    moder::SampleMap map;
    map.name = t.getProperty("name").toString().toStdString();
    for (const auto& w : juce::StringArray::fromLines(t.getProperty("warnings").toString()))
        if (w.isNotEmpty())
            map.warnings.push_back(w.toStdString());
    for (const auto& c : t) {
        if (c.hasType(kSampleType)) {
            moder::MapSample s;
            s.path = c.getProperty("path").toString().toStdString();
            s.start = c.getProperty("start", 0);
            s.end = c.getProperty("end", -1);
            s.loop = static_cast<moder::SampleLoop>(juce::jlimit(0, 3, static_cast<int>(c.getProperty("loop", 0))));
            s.loopStart = c.getProperty("loopStart", 0);
            s.loopEnd = c.getProperty("loopEnd", -1);
            s.crossfade = static_cast<float>(static_cast<double>(c.getProperty("crossfade", 0.0)));
            map.samples.push_back(std::move(s));
        } else if (c.hasType(kZoneType)) {
            moder::MapZone z;
            z.sample = c.getProperty("sample", 0);
            z.keyLo = c.getProperty("keyLo", 0);
            z.keyHi = c.getProperty("keyHi", 127);
            z.velLo = c.getProperty("velLo", 1);
            z.velHi = c.getProperty("velHi", 127);
            z.root = c.getProperty("root", 60);
            z.keyTrack = static_cast<float>(static_cast<double>(c.getProperty("keyTrack", 1.0)));
            z.tuneCents = static_cast<float>(static_cast<double>(c.getProperty("tune", 0.0)));
            z.gainDb = static_cast<float>(static_cast<double>(c.getProperty("gain", 0.0)));
            z.pan = static_cast<float>(static_cast<double>(c.getProperty("pan", 0.0)));
            z.velTrack = static_cast<float>(static_cast<double>(c.getProperty("velTrack", 0.0)));
            map.zones.push_back(z);
        }
    }
    return map;
}

} // namespace

juce::ValueTree ModerProcessor::zoneMapTree(int slot) const {
    for (const auto& c : apvts_.state)
        if (c.hasType(kZoneMapType) && static_cast<int>(c.getProperty("slot", -1)) == slot)
            return c;
    return {};
}

std::optional<moder::SampleMap> ModerProcessor::zoneMap(int slot) const {
    const auto t = zoneMapTree(slot);
    if (!t.isValid())
        return std::nullopt;
    return zoneMapFromTree(t);
}

void ModerProcessor::setZoneMap(int slot, const moder::SampleMap& map) {
    auto fresh = zoneMapToTree(slot, map);
    if (auto old = zoneMapTree(slot); old.isValid())
        old.copyPropertiesAndChildrenFrom(fresh, nullptr);
    else
        apvts_.state.appendChild(fresh, nullptr);
    requestZoneMap(slot);
}

void ModerProcessor::requestZoneMap(int slot) {
    auto map = zoneMap(slot);
    if (!map) {
        sources_.requestMultisample(slot, std::nullopt);
        return;
    }
    for (auto& s : map->samples)
        s.path = resolveStoredPath(juce::String(s.path)).getFullPathName().toStdString();
    sources_.requestMultisample(slot, std::move(map));
}

std::shared_ptr<const moder::SampleBuffer> ModerProcessor::sampleBuffer(const juce::String& stored, std::string& error) {
    return sources_.sample(resolveStoredPath(stored).getFullPathName().toStdString(), error);
}

std::optional<moder::SampleMap> ModerProcessor::importSfz(const juce::File& sfz, std::string& error) const {
    auto map = moder::readSfz(sfz.getFullPathName().toStdString(), &error);
    if (map)
        for (auto& s : map->samples)
            s.path = storedPath(juce::File(juce::String(s.path))).toStdString();
    return map;
}

// ---------------------------------------------------------------------------------------------

juce::AudioProcessorEditor* ModerProcessor::createEditor() {
    return new ModerEditor(*this);
}

std::unique_ptr<juce::XmlElement> ModerProcessor::createStateXml() {
    saveInsertsToState();
    saveBusFxToState();
    saveFmToState();
    saveSpectralToState();
    saveWaveChainToState();
    saveGranularToState();
    saveVco64TablesToState();
    savePdToState();
    return apvts_.copyState().createXml();
}

void ModerProcessor::getStateInformation(juce::MemoryBlock& destData) {
    if (auto xml = createStateXml()) {
        // Editor view state (window size, selected tabs) travels with the session, not the preset
        auto* view = xml->createNewChildElement("VIEW");
        for (const auto& nv : viewState_)
            view->setAttribute(nv.name, nv.value.toString());
        copyXmlToBinary(*xml, destData);
    }
}

void ModerProcessor::setStateInformation(const void* data, int sizeInBytes) {
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
        applyStateXml(*xml);
}

// ---------------------------------------------------------------------------------------------
// Patches: the state as it differs from Init. PARAM children that equal Init's value, root properties
// equal to Init's and child trees identical to Init's are left out; loading starts from Init again.

namespace {
const juce::Identifier kPatchName{"patch_name"}, kPatchCategory{"patch_category"};
constexpr const char* kPatchTag = "ModerPatch";

juce::XmlElement* paramChild(juce::XmlElement& state, const juce::String& id) {
    for (auto* c : state.getChildWithTagNameIterator("PARAM"))
        if (c->getStringAttribute("id") == id)
            return c;
    return nullptr;
}

bool sameValue(double a, double b) { return std::abs(a - b) <= 1.0e-5 * std::max(1.0, std::abs(a)); }

// Whether `a` and `b` have the same children with this tag (in order)
bool sameChildren(const juce::XmlElement& a, const juce::XmlElement& b, const juce::String& tag) {
    std::vector<const juce::XmlElement*> x, y;
    for (auto* c : a.getChildWithTagNameIterator(tag))
        x.push_back(c);
    for (auto* c : b.getChildWithTagNameIterator(tag))
        y.push_back(c);
    if (x.size() != y.size())
        return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (!x[i]->isEquivalentTo(y[i], false))
            return false;
    return true;
}
} // namespace

juce::File ModerProcessor::patchRoot() { return presetRoot().getChildFile("Patches"); }

std::vector<ModerProcessor::PatchEntry> ModerProcessor::scanPatches(const juce::File& root) {
    std::vector<PatchEntry> out;
    for (const auto& f : root.findChildFiles(juce::File::findFiles, true, juce::String("*") + kPatchExtension))
        out.push_back({f.getParentDirectory() == root ? juce::String() : f.getParentDirectory().getFileName(),
                       f.getFileNameWithoutExtension(), f});
    std::sort(out.begin(), out.end(), [](const PatchEntry& a, const PatchEntry& b) {
        const int c = a.category.compareNatural(b.category);
        return c != 0 ? c < 0 : a.name.compareNatural(b.name) < 0;
    });
    return out;
}

std::unique_ptr<juce::XmlElement> ModerProcessor::createPatchXml(const juce::String& name, const juce::String& category,
                                                                 const juce::String& description) {
    apvts_.state.setProperty(kPatchName, name, nullptr);
    apvts_.state.setProperty(kPatchCategory, category, nullptr);
    auto state = createStateXml();
    if (state == nullptr)
        return nullptr;
    auto& init = *initState_;
    for (int i = state->getNumChildElements(); --i >= 0;) {
        auto* c = state->getChildElement(i);
        if (c->hasTagName("PARAM")) {
            auto* d = paramChild(init, c->getStringAttribute("id"));
            if (d != nullptr && sameValue(d->getDoubleAttribute("value"), c->getDoubleAttribute("value")))
                state->removeChildElement(c, true);
        } else if (sameChildren(init, *state, c->getTagName())) {
            state->removeChildElement(c, true); // (all children with this tag are as in Init)
        }
    }
    for (int i = state->getNumAttributes(); --i >= 0;) {
        const auto attr = state->getAttributeName(i);
        if (init.hasAttribute(attr) && init.getStringAttribute(attr) == state->getAttributeValue(i))
            state->removeAttribute(attr);
    }
    auto patch = std::make_unique<juce::XmlElement>(kPatchTag);
    patch->setAttribute("name", name);
    patch->setAttribute("category", category);
    patch->setAttribute("version", 1);
    if (description.isNotEmpty())
        patch->createNewChildElement("Description")->addTextElement(description);
    patch->addChildElement(state.release());
    return patch;
}

bool ModerProcessor::savePatch(const juce::File& file, const juce::String& name, const juce::String& category,
                               const juce::String& description) {
    auto xml = createPatchXml(name, category, description);
    if (xml == nullptr || !file.getParentDirectory().createDirectory())
        return false;
    return xml->writeTo(file);
}

bool ModerProcessor::loadPatchXml(const juce::XmlElement& patch) {
    const auto* stored = patch.hasTagName(kPatchTag) ? patch.getChildByName(apvts_.state.getType().toString()) : nullptr;
    if (stored == nullptr || initState_ == nullptr)
        return false;
    juce::XmlElement state(*initState_);
    for (int i = 0; i < stored->getNumAttributes(); ++i)
        state.setAttribute(stored->getAttributeName(i), stored->getAttributeValue(i));
    // Other children (FX, ZONEMAP, ...) may repeat a tag: a tag the patch has replaces all of Init's
    for (auto* c : stored->getChildIterator())
        if (!c->hasTagName("PARAM"))
            while (auto* d = state.getChildByName(c->getTagName()))
                state.removeChildElement(d, true);
    for (auto* c : stored->getChildIterator()) {
        if (c->hasTagName("PARAM")) {
            if (auto* d = paramChild(state, c->getStringAttribute("id")))
                d->setAttribute("value", c->getStringAttribute("value"));            continue; // (an id this version doesn't have)
        }
        state.addChildElement(new juce::XmlElement(*c));
    }
    state.setAttribute(kPatchName, patch.getStringAttribute("name", state.getStringAttribute(kPatchName)));
    state.setAttribute(kPatchCategory, patch.getStringAttribute("category", state.getStringAttribute(kPatchCategory)));
    applyStateXml(state);
    return true;
}

bool ModerProcessor::loadPatch(const juce::File& file) {
    if (const auto xml = juce::XmlDocument::parse(file))
        return loadPatchXml(*xml);
    return false;
}

void ModerProcessor::loadInitPatch() {
    if (initState_ == nullptr)
        return;
    juce::XmlElement state(*initState_);
    state.setAttribute(kPatchName, "Init");
    state.removeAttribute(kPatchCategory);
    applyStateXml(state);
}

juce::String ModerProcessor::patchName() const { return apvts_.state.getProperty(kPatchName, "Init").toString(); }
juce::String ModerProcessor::patchCategory() const { return apvts_.state.getProperty(kPatchCategory).toString(); }

void ModerProcessor::applyStateXml(const juce::XmlElement& source) {
    auto xmlCopy = std::make_unique<juce::XmlElement>(source);
    auto* xml = xmlCopy.get();
    {
        if (xml->hasTagName(apvts_.state.getType())) {
            if (auto* view = xml->getChildByName("VIEW")) {
                viewState_.clear();
                for (int i = 0; i < view->getNumAttributes(); ++i)
                    viewState_.set(view->getAttributeName(i), view->getAttributeValue(i).getIntValue());
                xml->removeChildElement(view, true);
                // State can arrive while the editor is already open: apply the saved size to it
                const int w = static_cast<int>(viewState_.getWithDefault("ui_width", 0));
                if (auto* ed = getActiveEditor(); ed != nullptr && w > 0 && w != ed->getWidth())
                    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<juce::AudioProcessorEditor>(ed), w] {
                        if (safe != nullptr)
                            safe->setSize(w, juce::roundToInt(w * safe->getHeight() / static_cast<double>(safe->getWidth())));
                    });
            }
            apvts_.replaceState(juce::ValueTree::fromXml(*xml));
            reloadAllSources();
            loadInsertsFromState();
            loadBusFxFromState();
            loadFmFromState();
            loadSpectralFromState();
            loadWaveChainFromState();
            loadGranularFromState();
            loadVco64TablesFromState();
            loadPdFromState();
            loadCurvesFromState();
            loadModFromState();
            loadLfoPullsFromState();
            loadModSeqPatternsFromState();
            loadArpSeqPatternsFromState();
            loadEnvSeqPatternsFromState();
            loadAutomationFromState();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// LFO pull curves: a state property per LFO ("lfo1_pull" = space separated values; absent = flat)

ModerProcessor::LfoPull ModerProcessor::lfoPull(int lfo) const {
    LfoPull out{};
    if (lfo < 0 || lfo >= moder::kNumLfos)
        return out;
    juce::StringArray tokens;
    tokens.addTokens(apvts_.state.getProperty(params::lfoId(lfo + 1, "pull")).toString(), " ", "");
    if (tokens.size() == static_cast<int>(out.size()))
        for (size_t k = 0; k < out.size(); ++k)
            out[k] = juce::jlimit(-2.0f, 2.0f, tokens[static_cast<int>(k)].getFloatValue());
    return out;
}

void ModerProcessor::setLfoPull(int lfo, const LfoPull& pull) {
    if (lfo < 0 || lfo >= moder::kNumLfos)
        return;
    const auto id = params::lfoId(lfo + 1, "pull");
    if (std::all_of(pull.begin(), pull.end(), [](float v) { return std::abs(v) < 1.0e-4f; })) {
        apvts_.state.removeProperty(id, nullptr);
    } else {
        juce::StringArray tokens;
        for (float v : pull)
            tokens.add(juce::String(juce::jlimit(-2.0f, 2.0f, v), 4));
        apvts_.state.setProperty(id, tokens.joinIntoString(" "), nullptr);
    }
    const auto stored = lfoPull(lfo);
    for (size_t k = 0; k < stored.size(); ++k)
        lfoPull_[static_cast<size_t>(lfo)][k].store(stored[k], std::memory_order_relaxed);
}

void ModerProcessor::loadLfoPullsFromState() {
    for (int l = 0; l < moder::kNumLfos; ++l) {
        const auto p = lfoPull(l);
        for (size_t k = 0; k < p.size(); ++k)
            lfoPull_[static_cast<size_t>(l)][k].store(p[k], std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------------------------------------
// Mod sequencer patterns: a state property per pattern ("seq1_pat3" = 32 space separated levels, then 32
// shapes, 32 widths and 32 curves when any step is shaped; absent = the default), mirrored in atomics for the audio thread.

ModerProcessor::ModSeqPattern ModerProcessor::defaultModSeqPattern() {
    ModSeqPattern out{};
    for (size_t k = 0; k < out.levels.size(); ++k)
        out[k] = k % 4 == 0 ? 1.0f : 0.4f; // accents on the beat, so routing one is audible at once
    return out;
}

namespace {
ModerProcessor::ModSeqPattern clampedModSeqPattern(const ModerProcessor::ModSeqPattern& in) {
    auto out = in;
    for (size_t k = 0; k < out.levels.size(); ++k) {
        out.levels[k] = juce::jlimit(0.0f, 1.0f, in.levels[k]);
        out.widths[k] = juce::jlimit(moder::kModSeqMinWidth, 1.0f, in.widths[k]);
        out.curves[k] = juce::jlimit(-1.0f, 1.0f, in.curves[k]);
        out.shapes[k] = static_cast<moder::ModSeqShape>(
            juce::jlimit(0, static_cast<int>(moder::ModSeqShape::Count) - 1, static_cast<int>(in.shapes[k])));
    }
    return out;
}
} // namespace

ModerProcessor::ModSeqPattern ModerProcessor::modSeqPatternFromState(int modSeq, int pattern) const {
    auto out = defaultModSeqPattern();
    juce::StringArray tokens;
    tokens.addTokens(apvts_.state.getProperty(params::modSeqPatternProperty(modSeq + 1, pattern)).toString(), " ", "");
    constexpr int n = moder::kModSeqMaxSteps;
    if (tokens.size() == n || tokens.size() == 4 * n)
        for (int k = 0; k < n; ++k) {
            const auto i = static_cast<size_t>(k);
            out.levels[i] = tokens[k].getFloatValue();
            if (tokens.size() == 4 * n) {
                out.shapes[i] = static_cast<moder::ModSeqShape>(tokens[n + k].getIntValue());
                out.widths[i] = tokens[2 * n + k].getFloatValue();
                out.curves[i] = tokens[3 * n + k].getFloatValue();
            }
        }
    return clampedModSeqPattern(out);
}

ModerProcessor::ModSeqPattern ModerProcessor::modSeqPattern(int modSeq, int pattern) const {
    ModSeqPattern out{};
    if (modSeq < 0 || modSeq >= moder::kNumModSeqs || pattern < 0 || pattern >= params::kModSeqPatterns)
        return out;
    const auto& src = modSeqPatterns_[static_cast<size_t>(modSeq)][static_cast<size_t>(pattern)];
    for (size_t k = 0; k < out.levels.size(); ++k) {
        out.levels[k] = src[k].level.load(std::memory_order_relaxed);
        out.widths[k] = src[k].width.load(std::memory_order_relaxed);
        out.curves[k] = src[k].curve.load(std::memory_order_relaxed);
        out.shapes[k] = static_cast<moder::ModSeqShape>(src[k].shape.load(std::memory_order_relaxed));
    }
    return out;
}

void ModerProcessor::setModSeqPattern(int modSeq, int pattern, const ModSeqPattern& steps) {
    if (modSeq < 0 || modSeq >= moder::kNumModSeqs || pattern < 0 || pattern >= params::kModSeqPatterns)
        return;
    const auto clamped = clampedModSeqPattern(steps);
    const auto id = params::modSeqPatternProperty(modSeq + 1, pattern);
    if (clamped == defaultModSeqPattern()) {
        apvts_.state.removeProperty(id, nullptr);
    } else {
        juce::StringArray tokens;
        for (float v : clamped.levels)
            tokens.add(juce::String(v, 4));
        const ModSeqPattern plain{};
        if (clamped.shapes != plain.shapes || clamped.widths != plain.widths || clamped.curves != plain.curves) {
            for (auto sh : clamped.shapes)
                tokens.add(juce::String(static_cast<int>(sh)));
            for (float w : clamped.widths)
                tokens.add(juce::String(w, 4));
            for (float c : clamped.curves)
                tokens.add(juce::String(c, 4));
        }
        apvts_.state.setProperty(id, tokens.joinIntoString(" "), nullptr);
    }
    auto& dst = modSeqPatterns_[static_cast<size_t>(modSeq)][static_cast<size_t>(pattern)];
    for (size_t k = 0; k < clamped.levels.size(); ++k) {
        dst[k].level.store(clamped.levels[k], std::memory_order_relaxed);
        dst[k].width.store(clamped.widths[k], std::memory_order_relaxed);
        dst[k].curve.store(clamped.curves[k], std::memory_order_relaxed);
        dst[k].shape.store(static_cast<int>(clamped.shapes[k]), std::memory_order_relaxed);
    }
}

void ModerProcessor::setModSeqStep(int modSeq, int pattern, int step, float value) {
    if (step < 0 || step >= moder::kModSeqMaxSteps)
        return;
    auto steps = modSeqPattern(modSeq, pattern);
    steps[static_cast<size_t>(step)] = value;
    setModSeqPattern(modSeq, pattern, steps);
}

int ModerProcessor::modSeqPatternIndex(int modSeq) const {
    if (modSeq < 0 || modSeq >= moder::kNumModSeqs)
        return 0;
    return juce::jlimit(0, params::kModSeqPatterns - 1, juce::roundToInt(modSeqs_[static_cast<size_t>(modSeq)].pattern->load()) - 1);
}

void ModerProcessor::selectModSeqPattern(int modSeq, int pattern) {
    if (modSeq < 0 || modSeq >= moder::kNumModSeqs)
        return;
    if (auto* param = apvts_.getParameter(params::modSeqId(modSeq + 1, "pattern"))) {
        param->beginChangeGesture();
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(juce::jlimit(0, params::kModSeqPatterns - 1, pattern) + 1)));
        param->endChangeGesture();
    }
}

ModerProcessor::ModSeqPattern ModerProcessor::playingModSeqSteps(int modSeq) const { return modSeqPattern(modSeq, modSeqPatternIndex(modSeq)); }

// Audio thread: the parameter follows (so the host, the editor and the saved state agree) and the engine
// switches at this event, not at the next block.
void ModerProcessor::selectModSeqPatternFromMidi(int modSeq, int pattern) {
    if (pattern == modSeqPatternIndex(modSeq))
        return;
    if (auto* param = modSeqPatternParams_[static_cast<size_t>(modSeq)])
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(pattern + 1)));
    synth_.setModSeqSteps(modSeq, playingModSeqSteps(modSeq));
}

void ModerProcessor::loadModSeqPatternsFromState() {
    for (int q = 0; q < moder::kNumModSeqs; ++q)
        for (int n = 0; n < params::kModSeqPatterns; ++n) {
            const auto steps = modSeqPatternFromState(q, n);
            auto& dst = modSeqPatterns_[static_cast<size_t>(q)][static_cast<size_t>(n)];
            for (size_t k = 0; k < steps.levels.size(); ++k) {
                dst[k].level.store(steps.levels[k], std::memory_order_relaxed);
                dst[k].width.store(steps.widths[k], std::memory_order_relaxed);
                dst[k].curve.store(steps.curves[k], std::memory_order_relaxed);
                dst[k].shape.store(static_cast<int>(steps.shapes[k]), std::memory_order_relaxed);
            }
        }
}

// ---------------------------------------------------------------------------------------------
// Arp sequencers: patterns as state properties ("arpseq1_pat3" = 32 tokens, semitones or "x" for a rest;
// absent = the default), mirrored in atomics for the audio thread; the player turns them into notes.

ModerProcessor::ArpSeqPattern ModerProcessor::defaultArpSeqPattern() {
    ArpSeqPattern out{};
    out.fill(0); // the held key on every step
    return out;
}

ModerProcessor::ArpSeqPattern ModerProcessor::arpSeqPatternFromState(int arpSeq, int pattern) const {
    auto out = defaultArpSeqPattern();
    juce::StringArray tokens;
    tokens.addTokens(apvts_.state.getProperty(params::arpSeqPatternProperty(arpSeq + 1, pattern)).toString(), " ", "");
    if (tokens.size() == static_cast<int>(out.size()))
        for (size_t k = 0; k < out.size(); ++k) {
            const auto& t = tokens[static_cast<int>(k)];
            out[k] = t == "x" ? moder::kArpSeqRest : juce::jlimit(-moder::kArpSeqRange, moder::kArpSeqRange, t.getIntValue());
        }
    return out;
}

ModerProcessor::ArpSeqPattern ModerProcessor::arpSeqPattern(int arpSeq, int pattern) const {
    auto out = defaultArpSeqPattern();
    if (arpSeq < 0 || arpSeq >= moder::kNumArpSeqs || pattern < 0 || pattern >= params::kArpSeqPatterns)
        return out;
    const auto& src = arpSeqPatterns_[static_cast<size_t>(arpSeq)][static_cast<size_t>(pattern)];
    for (size_t k = 0; k < out.size(); ++k)
        out[k] = src[k].load(std::memory_order_relaxed);
    return out;
}

void ModerProcessor::setArpSeqPattern(int arpSeq, int pattern, const ArpSeqPattern& steps) {
    if (arpSeq < 0 || arpSeq >= moder::kNumArpSeqs || pattern < 0 || pattern >= params::kArpSeqPatterns)
        return;
    ArpSeqPattern clamped{};
    for (size_t k = 0; k < clamped.size(); ++k)
        clamped[k] = moder::arpSeqIsRest(steps[k]) ? moder::kArpSeqRest : steps[k];
    const auto id = params::arpSeqPatternProperty(arpSeq + 1, pattern);
    if (clamped == defaultArpSeqPattern()) {
        apvts_.state.removeProperty(id, nullptr);
    } else {
        juce::StringArray tokens;
        for (int v : clamped)
            tokens.add(moder::arpSeqIsRest(v) ? juce::String("x") : juce::String(v));
        apvts_.state.setProperty(id, tokens.joinIntoString(" "), nullptr);
    }
    auto& dst = arpSeqPatterns_[static_cast<size_t>(arpSeq)][static_cast<size_t>(pattern)];
    for (size_t k = 0; k < clamped.size(); ++k)
        dst[k].store(clamped[k], std::memory_order_relaxed);
}

void ModerProcessor::setArpSeqStep(int arpSeq, int pattern, int step, int value) {
    if (step < 0 || step >= moder::kArpSeqMaxSteps)
        return;
    auto steps = arpSeqPattern(arpSeq, pattern);
    steps[static_cast<size_t>(step)] = value;
    setArpSeqPattern(arpSeq, pattern, steps);
}

int ModerProcessor::arpSeqPatternIndex(int arpSeq) const {
    if (arpSeq < 0 || arpSeq >= moder::kNumArpSeqs)
        return 0;
    return juce::jlimit(0, params::kArpSeqPatterns - 1, juce::roundToInt(arpSeqs_[static_cast<size_t>(arpSeq)].pattern->load()) - 1);
}

void ModerProcessor::selectArpSeqPattern(int arpSeq, int pattern) {
    if (arpSeq < 0 || arpSeq >= moder::kNumArpSeqs)
        return;
    if (auto* param = apvts_.getParameter(params::arpSeqId(arpSeq + 1, "pattern"))) {
        param->beginChangeGesture();
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(juce::jlimit(0, params::kArpSeqPatterns - 1, pattern) + 1)));
        param->endChangeGesture();
    }
}

// Audio thread: as selectModSeqPatternFromMidi; the new steps play from this event on.
void ModerProcessor::selectArpSeqPatternFromMidi(int arpSeq, int pattern) {
    if (pattern == arpSeqPatternIndex(arpSeq))
        return;
    if (auto* param = arpSeqPatternParams_[static_cast<size_t>(arpSeq)])
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(pattern + 1)));
    arpSeqSettings_[static_cast<size_t>(arpSeq)].steps = arpSeqPattern(arpSeq, pattern);
}

void ModerProcessor::loadArpSeqPatternsFromState() {
    for (int q = 0; q < moder::kNumArpSeqs; ++q)
        for (int n = 0; n < params::kArpSeqPatterns; ++n) {
            const auto steps = arpSeqPatternFromState(q, n);
            auto& dst = arpSeqPatterns_[static_cast<size_t>(q)][static_cast<size_t>(n)];
            for (size_t k = 0; k < steps.size(); ++k)
                dst[k].store(steps[k], std::memory_order_relaxed);
        }
}

// ---------------------------------------------------------------------------------------------
// Envelope sequencers: drawings as state properties ("envseq1_pat3" = "x,y,curve" per point, space separated;
// absent = the default), mirrored in atomics for the audio thread.

ModerProcessor::EnvSeqPattern ModerProcessor::defaultEnvSeqPattern() {
    EnvSeqPattern out{};
    out.count = 3; // a falling bend over one unit, then a held level: audible at once
    out.points[0] = {0.0f, 1.0f, -0.5f};
    out.points[1] = {1.0f, 0.4f, 0.0f};
    out.points[2] = {2.0f, 0.4f, 0.0f};
    return out;
}

ModerProcessor::EnvSeqPattern ModerProcessor::sanitisedEnvSeq(const EnvSeqPattern& in) {
    EnvSeqPattern out{};
    const int n = juce::jlimit(0, moder::kEnvSeqMaxPoints, in.count);
    std::vector<moder::EnvSeqPoint> pts(in.points.begin(), in.points.begin() + n);
    std::stable_sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.x < b.x; });
    float last = -1.0f;
    for (auto pt : pts) {
        pt.x = juce::jlimit(0.0f, moder::kEnvSeqMaxLength, std::isfinite(pt.x) ? pt.x : 0.0f);
        pt.y = juce::jlimit(0.0f, 1.0f, std::isfinite(pt.y) ? pt.y : 0.0f);
        pt.curve = juce::jlimit(-1.0f, 1.0f, std::isfinite(pt.curve) ? pt.curve : 0.0f);
        if (out.count == 0)
            pt.x = 0.0f;
        else if (pt.x < last + moder::kEnvSeqMinGap)
            continue; // a duplicate position
        out.points[static_cast<size_t>(out.count++)] = pt;
        last = pt.x;
    }
    if (out.count == 0)
        return defaultEnvSeqPattern();
    if (out.count == 1) {
        out.points[1] = {1.0f, out.points[0].y, 0.0f};
        out.count = 2;
    }
    return out;
}

ModerProcessor::EnvSeqPattern ModerProcessor::envSeqPatternFromState(int envSeq, int pattern) const {
    const auto text = apvts_.state.getProperty(params::envSeqPatternProperty(envSeq + 1, pattern)).toString();
    if (text.isEmpty())
        return defaultEnvSeqPattern();
    juce::StringArray tokens;
    tokens.addTokens(text, " ", "");
    EnvSeqPattern out{};
    for (const auto& t : tokens) {
        juce::StringArray v;
        v.addTokens(t, ",", "");
        if (v.size() != 3 || out.count >= moder::kEnvSeqMaxPoints)
            continue;
        out.points[static_cast<size_t>(out.count++)] = {v[0].getFloatValue(), v[1].getFloatValue(), v[2].getFloatValue()};
    }
    return sanitisedEnvSeq(out);
}

void ModerProcessor::storeEnvSeqPattern(int envSeq, int pattern, const EnvSeqPattern& shape) {
    auto& dst = envSeqPatterns_[static_cast<size_t>(envSeq)][static_cast<size_t>(pattern)];
    // Points first, the count last: a reader never sees more points than were written
    for (int k = 0; k < shape.count; ++k) {
        const auto& pt = shape.points[static_cast<size_t>(k)];
        dst[1 + 3 * static_cast<size_t>(k)].store(pt.x, std::memory_order_relaxed);
        dst[2 + 3 * static_cast<size_t>(k)].store(pt.y, std::memory_order_relaxed);
        dst[3 + 3 * static_cast<size_t>(k)].store(pt.curve, std::memory_order_relaxed);
    }
    dst[0].store(static_cast<float>(shape.count), std::memory_order_release);
}

ModerProcessor::EnvSeqPattern ModerProcessor::envSeqPattern(int envSeq, int pattern) const {
    if (envSeq < 0 || envSeq >= moder::kNumEnvSeqs || pattern < 0 || pattern >= params::kEnvSeqPatterns)
        return defaultEnvSeqPattern();
    const auto& src = envSeqPatterns_[static_cast<size_t>(envSeq)][static_cast<size_t>(pattern)];
    EnvSeqPattern out{};
    out.count = juce::jlimit(0, moder::kEnvSeqMaxPoints, juce::roundToInt(src[0].load(std::memory_order_acquire)));
    for (int k = 0; k < out.count; ++k)
        out.points[static_cast<size_t>(k)] = {src[1 + 3 * static_cast<size_t>(k)].load(std::memory_order_relaxed),
                                              src[2 + 3 * static_cast<size_t>(k)].load(std::memory_order_relaxed),
                                              src[3 + 3 * static_cast<size_t>(k)].load(std::memory_order_relaxed)};
    return out;
}

void ModerProcessor::setEnvSeqPattern(int envSeq, int pattern, const EnvSeqPattern& shape) {
    if (envSeq < 0 || envSeq >= moder::kNumEnvSeqs || pattern < 0 || pattern >= params::kEnvSeqPatterns)
        return;
    const auto clean = sanitisedEnvSeq(shape);
    const auto id = params::envSeqPatternProperty(envSeq + 1, pattern);
    if (clean == defaultEnvSeqPattern()) {
        apvts_.state.removeProperty(id, nullptr);
    } else {
        juce::StringArray tokens;
        for (int k = 0; k < clean.count; ++k) {
            const auto& pt = clean.points[static_cast<size_t>(k)];
            tokens.add(juce::String(pt.x, 5) + "," + juce::String(pt.y, 5) + "," + juce::String(pt.curve, 5));
        }
        apvts_.state.setProperty(id, tokens.joinIntoString(" "), nullptr);
    }
    // What the state holds (rounded), so a reload compares equal
    storeEnvSeqPattern(envSeq, pattern, envSeqPatternFromState(envSeq, pattern));
}

int ModerProcessor::envSeqPatternIndex(int envSeq) const {
    if (envSeq < 0 || envSeq >= moder::kNumEnvSeqs)
        return 0;
    return juce::jlimit(0, params::kEnvSeqPatterns - 1, juce::roundToInt(envSeqs_[static_cast<size_t>(envSeq)].pattern->load()) - 1);
}

void ModerProcessor::selectEnvSeqPattern(int envSeq, int pattern) {
    if (envSeq < 0 || envSeq >= moder::kNumEnvSeqs)
        return;
    if (auto* param = apvts_.getParameter(params::envSeqId(envSeq + 1, "pattern"))) {
        param->beginChangeGesture();
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(juce::jlimit(0, params::kEnvSeqPatterns - 1, pattern) + 1)));
        param->endChangeGesture();
    }
}

// Audio thread: as selectModSeqPatternFromMidi.
void ModerProcessor::selectEnvSeqPatternFromMidi(int envSeq, int pattern) {
    if (pattern == envSeqPatternIndex(envSeq))
        return;
    if (auto* param = envSeqPatternParams_[static_cast<size_t>(envSeq)])
        param->setValueNotifyingHost(param->convertTo0to1(static_cast<float>(pattern + 1)));
    synth_.setEnvSeqShape(envSeq, envSeqPattern(envSeq, pattern));
}

void ModerProcessor::loadEnvSeqPatternsFromState() {
    for (int q = 0; q < moder::kNumEnvSeqs; ++q)
        for (int n = 0; n < params::kEnvSeqPatterns; ++n)
            storeEnvSeqPattern(q, n, envSeqPatternFromState(q, n));
}

void ModerProcessor::pullArpSeqParameters() {
    for (int q = 0; q < moder::kNumArpSeqs; ++q) {
        const auto& sp = arpSeqs_[static_cast<size_t>(q)];
        auto& ss = arpSeqSettings_[static_cast<size_t>(q)];
        ss.mode = static_cast<moder::ArpMode>(juce::jlimit(0, params::arpModes.size() - 1, juce::roundToInt(sp.arp->load())));
        ss.octaves = juce::jlimit(1, moder::kArpSeqMaxOctaves, juce::roundToInt(sp.octaves->load()));
        ss.repeats = juce::jlimit(1, moder::kArpSeqMaxRepeats, juce::roundToInt(sp.repeats->load()));
        ss.chance = juce::jlimit(0.0f, 1.0f, sp.chance->load());
        ss.steps = arpSeqPattern(q, arpSeqPatternIndex(q));
        auto& t = ss.timing;
        t.length = juce::jlimit(1, moder::kArpSeqMaxSteps, juce::roundToInt(sp.length->load()));
        t.rateHz = sp.rate->load();
        t.sync = sp.sync->load() > 0.5f;
        t.division = juce::roundToInt(sp.division->load());
        t.trigger = sp.trigger->load() > 0.5f ? moder::ModSeqTrigger::Retrigger : moder::ModSeqTrigger::Free;
        t.swing = sp.swing->load();
        ss.gate = sp.gate->load();
    }
}

void ModerProcessor::pushArpSeqState() {
    for (int q = 0; q < moder::kNumArpSeqs; ++q)
        synth_.setArpSeq(q, arpSeqPlayer_.output(q));
}

// Renders [pos, to), splitting where the arp sequencers' steps change; pos ends at `to`.
void ModerProcessor::renderSequenced(float* const* channels, float* const* buses, int& pos, int to) {
    const int from = pos;
    arpSeqPlayer_.process(arpSeqSettings_, synthParams_.bpm, to - from, [&](int offset) {
        const int at = from + offset;
        if (at > pos) {
            synth_.render(channels, 2, pos, at - pos, buses);
            pos = at;
        }
        pushArpSeqState(); // the voices follow the steps in time
    });
    pushArpSeqState();
    if (to > pos) {
        synth_.render(channels, 2, pos, to - pos, buses);
        pos = to;
    }
}

// ---------------------------------------------------------------------------------------------
// Modulation matrix destinations

juce::String ModerProcessor::modDest(int slot) const {
    return apvts_.state.getProperty(params::modDestProperty(slot)).toString();
}

void ModerProcessor::setModDest(int slot, const juce::String& id) {
    if (slot < 0 || slot >= params::kNumModSlots)
        return;
    const auto* dest = params::modDestById(id);
    if (dest == nullptr)
        apvts_.state.removeProperty(params::modDestProperty(slot), nullptr);
    else
        apvts_.state.setProperty(params::modDestProperty(slot), id, nullptr);
    modTargets_[static_cast<size_t>(slot)].store(dest != nullptr ? dest->target.pack() : 0, std::memory_order_relaxed);
}

void ModerProcessor::loadModFromState() {
    for (int m = 0; m < params::kNumModSlots; ++m)
        setModDest(m, modDest(m));
}

namespace {
void setParam(juce::AudioProcessorValueTreeState& s, const juce::String& id, float value) {
    if (auto* p = s.getParameter(id)) {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(value));
        p->endChangeGesture();
    }
}
} // namespace

int ModerProcessor::addModRoute(int source, const juce::String& destId) {
    if (params::modDestById(destId) == nullptr || source <= 0 || source >= params::modSources.size())
        return -1;
    auto value = [this](int m, const char* key) { return juce::roundToInt(apvts_.getRawParameterValue(params::modId(m, key))->load()); };
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (value(m, "src") == source && modDest(m) == destId)
            return m; // already routed
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (value(m, "src") == 0 && modDest(m).isEmpty()) {
            setParam(apvts_, params::modId(m, "src"), static_cast<float>(source));
            setModDest(m, destId);
            setParam(apvts_, params::modId(m, "amt"), 0.5f);
            const int envSeq = moder::modSourceEnvSeq(static_cast<moder::ModSource>(source));
            const bool bipolar = envSeq >= 0 ? envSeqs_[static_cast<size_t>(envSeq)].bipolar->load() > 0.5f
                                             : moder::modSourceIsBipolar(static_cast<moder::ModSource>(source));
            setParam(apvts_, params::modId(m, "bipolar"), bipolar ? 1.0f : 0.0f);
            setParam(apvts_, params::modId(m, "on"), 1.0f);
            return m;
        }
    return -1;
}

void ModerProcessor::clearModSlot(int slot) {
    if (slot < 0 || slot >= params::kNumModSlots)
        return;
    for (const char* key : {"src", "amt", "bipolar", "on"})
        if (auto* p = apvts_.getParameter(params::modId(slot, key))) {
            p->beginChangeGesture();
            p->setValueNotifyingHost(p->getDefaultValue());
            p->endChangeGesture();
        }
    setModDest(slot, {});
}

bool ModerProcessor::modSourceIsGlobal(int source) const {
    const auto s = static_cast<moder::ModSource>(source);
    auto raw = [this](const juce::String& id) { return apvts_.getRawParameterValue(id)->load(); };
    if (const int l = moder::modSourceLfo(s); l >= 0)
        return raw(params::lfoId(l + 1, "global")) > 0.5f;
    if (const int q = moder::modSourceModSeq(s); q >= 0)
        return raw(params::modSeqId(q + 1, "trigger")) < 0.5f; // Free
    if (const int q = moder::modSourceEnvSeq(s); q >= 0)
        return raw(params::envSeqId(q + 1, "trigger")) < 0.5f;
    return s == moder::ModSource::ModWheel || s == moder::ModSource::Aftertouch || moder::modSourceMacro(s) >= 0
           || moder::modSourceArpSeq(s) >= 0;
}

bool ModerProcessor::modSourceCanBeGlobal(int source) const {
    const auto s = static_cast<moder::ModSource>(source);
    return modSourceIsGlobal(source) || moder::modSourceLfo(s) >= 0 || moder::modSourceModSeq(s) >= 0 || moder::modSourceEnvSeq(s) >= 0;
}

juce::String ModerProcessor::modSourceGlobalAction(int source) const {
    if (modSourceIsGlobal(source) || !modSourceCanBeGlobal(source))
        return {};
    const auto name = modSourceName(source);
    return moder::modSourceLfo(static_cast<moder::ModSource>(source)) >= 0 ? "makes " + name + " global"
                                                                             : "sets " + name + " to Free";
}

// ---------------------------------------------------------------------------------------------
// Macro names

juce::String ModerProcessor::macroName(int macro) const {
    if (macro < 0 || macro >= params::kNumMacros)
        return {};
    const auto name = apvts_.state.getProperty(params::macroNameProperty(macro)).toString().trim();
    return name.isNotEmpty() ? name : "Macro " + juce::String(macro + 1);
}

bool ModerProcessor::macroHasName(int macro) const {
    return macro >= 0 && macro < params::kNumMacros
        && apvts_.state.getProperty(params::macroNameProperty(macro)).toString().trim().isNotEmpty();
}

void ModerProcessor::setMacroName(int macro, const juce::String& name) {
    if (macro < 0 || macro >= params::kNumMacros)
        return;
    const auto clean = name.trim().substring(0, params::kMacroNameMaxLength);
    if (clean.isEmpty() || clean == "Macro " + juce::String(macro + 1))
        apvts_.state.removeProperty(params::macroNameProperty(macro), nullptr);
    else
        apvts_.state.setProperty(params::macroNameProperty(macro), clean, nullptr);
}

juce::String ModerProcessor::modSourceName(int source) const {
    if (const int m = moder::modSourceMacro(static_cast<moder::ModSource>(source)); m >= 0)
        return macroName(m);
    return params::modSources[juce::jlimit(0, params::modSources.size() - 1, source)];
}

void ModerProcessor::makeModSourceGlobal(int source) {
    if (modSourceIsGlobal(source))
        return;
    const auto s = static_cast<moder::ModSource>(source);
    const int lfo = moder::modSourceLfo(s), modSeq = moder::modSourceModSeq(s), envSeq = moder::modSourceEnvSeq(s);
    if (lfo >= 0)
        setParam(apvts_, params::lfoId(lfo + 1, "global"), 1.0f);
    else if (modSeq >= 0)
        setParam(apvts_, params::modSeqId(modSeq + 1, "trigger"), 0.0f);
    else if (envSeq >= 0)
        setParam(apvts_, params::envSeqId(envSeq + 1, "trigger"), 0.0f);
}

bool ModerProcessor::modDestIsGlobal(const juce::String& destId) const {
    const auto* d = params::modDestById(destId);
    if (d == nullptr)
        return false;
    if (moder::isLfoParam(d->target.param))
        return apvts_.getRawParameterValue(params::lfoId(d->target.a + 1, "global"))->load() > 0.5f;
    return d->isGlobal();
}

bool ModerProcessor::modRouteWorks(int slot) const {
    const int src = juce::roundToInt(apvts_.getRawParameterValue(params::modId(slot, "src"))->load());
    const auto dest = modDest(slot);
    return src <= 0 || dest.isEmpty() || !modDestIsGlobal(dest) || modSourceIsGlobal(src);
}

// ---------------------------------------------------------------------------------------------
// Waveshaper curves

namespace {

juce::String curveToString(const std::vector<moder::CurvePoint>& pts) {
    juce::StringArray parts;
    for (auto q : pts)
        parts.add(juce::String(q.x, 4) + "," + juce::String(q.y, 4));
    return parts.joinIntoString(";");
}

std::vector<moder::CurvePoint> curveFromString(const juce::String& text) {
    std::vector<moder::CurvePoint> pts;
    for (const auto& part : juce::StringArray::fromTokens(text, ";", {}))
        if (part.containsChar(','))
            pts.push_back({part.upToFirstOccurrenceOf(",", false, false).getFloatValue(),
                           part.fromFirstOccurrenceOf(",", false, false).getFloatValue()});
    return pts;
}

// The editable form: sorted, clamped, end points pinned (the identity when there are fewer than two).
std::vector<moder::CurvePoint> sanitised(const std::vector<moder::CurvePoint>& pts) {
    moder::ShaperCurve c;
    c.count = static_cast<int>(std::min<size_t>(pts.size(), moder::kMaxCurvePoints));
    std::copy_n(pts.begin(), c.count, c.points.begin());
    c = moder::sanitiseCurve(c);
    return {c.points.begin(), c.points.begin() + c.count};
}

} // namespace

std::vector<moder::CurvePoint> ModerProcessor::insertCurve(int path, int slot) const {
    return sanitised(curveFromString(apvts_.state.getProperty(params::insertCurveProperty(path, slot)).toString()));
}

void ModerProcessor::setInsertCurve(int path, int slot, const std::vector<moder::CurvePoint>& points) {
    if (path < 0 || path >= params::kNumPaths || slot < 0 || slot >= params::kInsertsPerPath)
        return;
    const auto pts = sanitised(points);
    if (points.empty())
        apvts_.state.removeProperty(params::insertCurveProperty(path, slot), nullptr);
    else
        apvts_.state.setProperty(params::insertCurveProperty(path, slot), curveToString(pts), nullptr);
    auto& m = curves_[static_cast<size_t>(path * moder::kInsertsPerPath + slot)];
    for (size_t i = 0; i < pts.size(); ++i) {
        m.xy[2 * i].store(pts[i].x, std::memory_order_relaxed);
        m.xy[2 * i + 1].store(pts[i].y, std::memory_order_relaxed);
    }
    m.count.store(static_cast<int>(pts.size()), std::memory_order_release);
}

void ModerProcessor::loadCurvesFromState() {
    for (int path = 0; path < params::kNumPaths; ++path)
        for (int k = 0; k < params::kInsertsPerPath; ++k)
            setInsertCurve(path, k, insertCurve(path, k));
}

// ---------------------------------------------------------------------------------------------
// Inserts

namespace {
bool validSlot(int path, int slot) {
    return path >= 0 && path < params::kNumPaths && slot >= 0 && slot < params::kInsertsPerPath;
}
} // namespace

std::vector<int> ModerProcessor::laneInserts(int path, int lane) const {
    std::vector<int> out;
    if (path < 0 || path >= params::kNumPaths)
        return out;
    const auto& store = fx_[static_cast<size_t>(path)];
    for (int k = 0; k < params::kInsertsPerPath; ++k)
        if (store[static_cast<size_t>(k)].lane.load() == lane)
            out.push_back(k);
    std::stable_sort(out.begin(), out.end(), [&store](int x, int y) {
        return store[static_cast<size_t>(x)].order.load() < store[static_cast<size_t>(y)].order.load();
    });
    return out;
}

int ModerProcessor::insertLane(int path, int slot) const {
    return validSlot(path, slot) ? fx_[static_cast<size_t>(path)][static_cast<size_t>(slot)].lane.load() : -1;
}

int ModerProcessor::insertKind(int path, int slot) const {
    return insertLane(path, slot) < 0 ? params::KindOff : juce::roundToInt(insertValue(path, slot, params::FieldKind));
}

float ModerProcessor::insertValue(int path, int slot, int field) const {
    if (!validSlot(path, slot) || field < 0 || field >= params::kNumInsertFields)
        return 0.0f;
    return fx_[static_cast<size_t>(path)][static_cast<size_t>(slot)].v[static_cast<size_t>(field)].load();
}

void ModerProcessor::setInsertValue(int path, int slot, int field, float value) {
    if (!validSlot(path, slot) || field < 0 || field >= params::kNumInsertFields)
        return;
    auto& t = insertField(field);
    value = t.convertFrom0to1(t.convertTo0to1(value)); // clamp (and snap) to the range
    fx_[static_cast<size_t>(path)][static_cast<size_t>(slot)].v[static_cast<size_t>(field)].store(value);
    const int a = automationSlotOf(params::fxId(path, slot, params::insertFieldNames[field]));
    if (a >= 0)
        autoParams_[static_cast<size_t>(a)]->setValueNotifyingHost(t.convertTo0to1(value));
    if (field == params::FieldKind)
        refreshAutomationNames();
}

void ModerProcessor::insertGesture(int path, int slot, int field, bool starting) {
    if (!validSlot(path, slot) || field < 0 || field >= params::kNumInsertFields)
        return;
    const int a = automationSlotOf(params::fxId(path, slot, params::insertFieldNames[field]));
    if (a < 0)
        return;
    auto* param = autoParams_[static_cast<size_t>(a)];
    starting ? param->beginChangeGesture() : param->endChangeGesture();
}

void ModerProcessor::renumberLane(int path, int lane, int skipSlot, int insertSlot, int insertAt) {
    auto list = laneInserts(path, lane);
    list.erase(std::remove(list.begin(), list.end(), skipSlot), list.end());
    if (insertSlot >= 0) {
        list.erase(std::remove(list.begin(), list.end(), insertSlot), list.end());
        const auto at = insertAt < 0 || insertAt > static_cast<int>(list.size()) ? list.size() : static_cast<size_t>(insertAt);
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(at), insertSlot);
    }
    auto& store = fx_[static_cast<size_t>(path)];
    for (size_t i = 0; i < list.size(); ++i)
        store[static_cast<size_t>(list[i])].order.store(static_cast<int>(i));
    if (insertSlot >= 0)
        store[static_cast<size_t>(insertSlot)].lane.store(lane);
}

int ModerProcessor::addInsert(int path, int lane, int kind, int index) {
    if (path < 0 || path >= params::kNumPaths || lane < 0 || lane >= params::kNumLanes || kind == params::KindOff)
        return -1;
    auto& store = fx_[static_cast<size_t>(path)];
    int slot = 0;
    while (slot < params::kInsertsPerPath && store[static_cast<size_t>(slot)].lane.load() >= 0)
        ++slot;
    if (slot == params::kInsertsPerPath)
        return -1;
    auto& s = store[static_cast<size_t>(slot)];
    for (int f = 0; f < params::kNumInsertFields; ++f)
        s.v[static_cast<size_t>(f)].store(insertField(f).convertFrom0to1(insertField(f).getDefaultValue()));
    s.v[params::FieldKind].store(static_cast<float>(kind));
    setInsertCurve(path, slot, {});
    renumberLane(path, lane, -1, slot, index); // sets the order, then the lane (the audio thread picks it up)
    refreshAutomationNames();
    return slot;
}

void ModerProcessor::removeInsert(int path, int slot) {
    if (insertLane(path, slot) < 0)
        return;
    auto& s = fx_[static_cast<size_t>(path)][static_cast<size_t>(slot)];
    const int lane = s.lane.load();
    s.lane.store(-1);
    s.v[params::FieldKind].store(static_cast<float>(params::KindOff));
    renumberLane(path, lane, slot, -1, -1);
    setInsertCurve(path, slot, {});
    const auto prefix = params::fxPrefix(path, slot);
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (modDest(m).startsWith(prefix))
            clearModSlot(m);
    for (int a = 0; a < params::kNumAutomationSlots; ++a)
        if (apvts_.state.getProperty(params::autoDestProperty(a)).toString().startsWith(prefix))
            clearAutomation(a);
    refreshAutomationNames();
}

void ModerProcessor::moveInsert(int path, int slot, int lane, int index) {
    const int from = insertLane(path, slot);
    if (from < 0 || lane < 0 || lane >= params::kNumLanes)
        return;
    if (from != lane)
        renumberLane(path, from, slot, -1, -1);
    renumberLane(path, lane, -1, slot, index);
    refreshAutomationNames();
}

juce::String ModerProcessor::insertLabel(int path, int slot) const {
    const int lane = insertLane(path, slot);
    if (lane < 0)
        return {};
    const int kind = insertKind(path, slot);
    juce::String name = params::insertKinds[kind];
    auto choice = [&](int field, const juce::StringArray& names) {
        return names[juce::jlimit(0, names.size() - 1, juce::roundToInt(insertValue(path, slot, field)))];
    };
    if (kind == params::KindFilter)
        name = choice(params::FieldFilter, params::filterTypes);
    else if (kind == params::KindDistortion)
        name = choice(params::FieldDistMode, params::distortionModes);
    else if (kind == params::KindRing)
        name = choice(params::FieldRingMode, params::ringModes);
    else if (kind == params::KindResonator)
        name = "Reso " + choice(params::FieldResMode, params::resonatorModes);
    else if (kind == params::KindFormant)
        name = "Formant " + params::vowelText(insertValue(path, slot, params::FieldFmVowel));
    const auto list = laneInserts(path, lane);
    const auto pos = std::find(list.begin(), list.end(), slot) - list.begin();
    return name + " (" + juce::String(static_cast<int>(pos) + 1) + ")";
}

juce::String ModerProcessor::modDestName(const juce::String& destId) const {
    int path = 0, slot = 0, field = 0, pool = 0, key = 0;
    if (params::parseBusFxId(destId, pool, key)) {
        const int bus = busFx_[static_cast<size_t>(pool)].bus.load();
        if (bus < 0)
            return "(removed effect)";
        const auto chain = busFxChain(bus);
        const auto at = std::find(chain.begin(), chain.end(), pool) - chain.begin();
        const int type = juce::roundToInt(busFxValue(pool, params::BusFxType));
        const auto& info = moderfx::fxInfo(type);
        const juce::String what = key == params::BusFxOn ? juce::String("On") : key == params::BusFxMode ? juce::String("Mode")
                                : key == params::BusFxMix ? juce::String("Mix") : info.params[static_cast<size_t>(key - params::BusFxP1)];
        return params::busName(bus) + " FX " + juce::String(static_cast<int>(at) + 1) + " " + info.name + " " + what;
    }
    if (params::parseFxId(destId, path, slot, field)) {
        const int lane = insertLane(path, slot);
        if (lane < 0)
            return "(removed insert)";
        return params::pathName(path) + " Lane " + juce::String(lane + 1) + " " + insertLabel(path, slot) + " " +
               insertField(field).getName(64);
    }
    const auto* d = params::modDestById(destId);
    return d != nullptr ? d->fullName() : juce::String();
}

void ModerProcessor::clearInserts() {
    for (int path = 0; path < params::kNumPaths; ++path)
        for (int k = 0; k < params::kInsertsPerPath; ++k) {
            auto& s = fx_[static_cast<size_t>(path)][static_cast<size_t>(k)];
            s.lane.store(-1);
            s.order.store(0);
            for (int f = 0; f < params::kNumInsertFields; ++f)
                s.v[static_cast<size_t>(f)].store(insertField(f).convertFrom0to1(insertField(f).getDefaultValue()));
        }
}

// The inserts in the state: an FX child with one INSERT per used slot (path, slot, lane, order, values by id).
void ModerProcessor::saveInsertsToState() {
    static const juce::Identifier fxType{"FX"}, insType{"INSERT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(fxType), nullptr);
    juce::ValueTree fx{fxType};
    for (int path = 0; path < params::kNumPaths; ++path)
        for (int k = 0; k < params::kInsertsPerPath; ++k) {
            const auto& s = fx_[static_cast<size_t>(path)][static_cast<size_t>(k)];
            if (s.lane.load() < 0)
                continue;
            juce::ValueTree ins{insType};
            ins.setProperty("path", path, nullptr);
            ins.setProperty("slot", k, nullptr);
            ins.setProperty("lane", s.lane.load(), nullptr);
            ins.setProperty("order", s.order.load(), nullptr);
            for (int f = 0; f < params::kNumInsertFields; ++f)
                ins.setProperty(params::insertFieldNames[f], s.v[static_cast<size_t>(f)].load(), nullptr);
            fx.appendChild(ins, nullptr);
        }
    apvts_.state.appendChild(fx, nullptr);
}

void ModerProcessor::loadInsertsFromState() {
    clearInserts();
    const auto fx = apvts_.state.getChildWithName("FX");
    for (const auto& ins : fx) {
        const int path = ins.getProperty("path", -1), k = ins.getProperty("slot", -1), lane = ins.getProperty("lane", -1);
        if (!validSlot(path, k) || lane < 0 || lane >= params::kNumLanes)
            continue;
        auto& s = fx_[static_cast<size_t>(path)][static_cast<size_t>(k)];
        for (int f = 0; f < params::kNumInsertFields; ++f) {
            auto& t = insertField(f);
            const float def = t.convertFrom0to1(t.getDefaultValue());
            s.v[static_cast<size_t>(f)].store(t.convertFrom0to1(t.convertTo0to1(ins.getProperty(params::insertFieldNames[f], def))));
        }
        s.order.store(ins.getProperty("order", 0));
        s.lane.store(lane);
    }
}

// ---------------------------------------------------------------------------------------------
// Automation slots

int ModerProcessor::automationSlotOf(const juce::String& fxDestId) const {
    if (fxDestId.isEmpty())
        return -1;
    for (int a = 0; a < params::kNumAutomationSlots; ++a)
        if (apvts_.state.getProperty(params::autoDestProperty(a)).toString() == fxDestId)
            return a;
    return -1;
}

// What an automation slot drives, packed for the audio thread: an insert (path * 1024 + slot * 32 + field) or
// a bus effect setting (kBusFxTarget + pool * 16 + key); -1 = nothing (or a removed effect).
namespace {
constexpr int kBusFxTarget = 1 << 20;
}

int ModerProcessor::assignAutomation(const juce::String& fxDestId) {
    int path = 0, slot = 0, field = 0, pool = 0, key = 0;
    const bool insert = params::parseFxId(fxDestId, path, slot, field) && insertLane(path, slot) >= 0;
    const bool busFx = !insert && params::parseBusFxId(fxDestId, pool, key) && busFx_[static_cast<size_t>(pool)].bus.load() >= 0;
    if (!insert && !busFx)
        return -1;
    if (const int existing = automationSlotOf(fxDestId); existing >= 0)
        return existing;
    for (int a = 0; a < params::kNumAutomationSlots; ++a)
        if (apvts_.state.getProperty(params::autoDestProperty(a)).toString().isEmpty()) {
            apvts_.state.setProperty(params::autoDestProperty(a), fxDestId, nullptr);
            auto* param = autoParams_[static_cast<size_t>(a)];
            if (insert) {
                param->setValueNotifyingHost(insertField(field).convertTo0to1(insertValue(path, slot, field)));
                autoTarget_[static_cast<size_t>(a)].store(path * 1024 + slot * 32 + field);
            } else {
                param->setValueNotifyingHost(params::busFxToNorm(key, busFxValue(pool, key)));
                autoTarget_[static_cast<size_t>(a)].store(kBusFxTarget + pool * 16 + key);
            }
            refreshAutomationNames();
            return a;
        }
    return -1;
}

void ModerProcessor::clearAutomation(int a) {
    if (a < 0 || a >= params::kNumAutomationSlots)
        return;
    autoTarget_[static_cast<size_t>(a)].store(-1);
    apvts_.state.removeProperty(params::autoDestProperty(a), nullptr);
    refreshAutomationNames();
}

void ModerProcessor::applyAutomation() noexcept {
    for (int a = 0; a < params::kNumAutomationSlots; ++a) {
        const int t = autoTarget_[static_cast<size_t>(a)].load(std::memory_order_relaxed);
        if (t < 0)
            continue;
        if (t >= kBusFxTarget) {
            const int pool = (t - kBusFxTarget) / 16, key = (t - kBusFxTarget) % 16;
            busFx_[static_cast<size_t>(pool)].v[static_cast<size_t>(key)].store(
                params::busFxFromNorm(key, autoParams_[static_cast<size_t>(a)]->get()), std::memory_order_relaxed);
            continue;
        }
        const int path = t / 1024, slot = t / 32 % 32, field = t % 32;
        const float v = insertField(field).convertFrom0to1(autoParams_[static_cast<size_t>(a)]->get());
        fx_[static_cast<size_t>(path)][static_cast<size_t>(slot)].v[static_cast<size_t>(field)].store(v, std::memory_order_relaxed);
    }
}

void ModerProcessor::refreshAutomationNames() {
    bool changed = false;
    for (int a = 0; a < params::kNumAutomationSlots; ++a) {
        auto* param = autoParams_[static_cast<size_t>(a)];
        if (param == nullptr)
            continue;
        const auto dest = apvts_.state.getProperty(params::autoDestProperty(a)).toString();
        const auto before = param->getName(128);
        param->setLabel(dest.isEmpty() ? juce::String() : modDestName(dest));
        changed = changed || param->getName(128) != before;
    }
    if (changed)
        updateHostDisplay(ChangeDetails().withParameterInfoChanged(true));
}

void ModerProcessor::loadAutomationFromState() {
    for (int a = 0; a < params::kNumAutomationSlots; ++a) {
        int path = 0, slot = 0, field = 0, pool = 0, key = 0;
        const auto dest = apvts_.state.getProperty(params::autoDestProperty(a)).toString();
        if (params::parseFxId(dest, path, slot, field) && insertLane(path, slot) >= 0)
            autoTarget_[static_cast<size_t>(a)].store(path * 1024 + slot * 32 + field);
        else if (params::parseBusFxId(dest, pool, key) && busFx_[static_cast<size_t>(pool)].bus.load() >= 0)
            autoTarget_[static_cast<size_t>(a)].store(kBusFxTarget + pool * 16 + key);
        else {
            autoTarget_[static_cast<size_t>(a)].store(-1);
            apvts_.state.removeProperty(params::autoDestProperty(a), nullptr);
        }
    }
    refreshAutomationNames();
}

// ---------------------------------------------------------------------------------------------
// Bus effects

std::vector<int> ModerProcessor::busFxChain(int bus) const {
    std::vector<int> out;
    for (int k = 0; k < params::kBusFxPool; ++k)
        if (busFx_[static_cast<size_t>(k)].bus.load() == bus)
            out.push_back(k);
    std::stable_sort(out.begin(), out.end(), [this](int a, int b) {
        return busFx_[static_cast<size_t>(a)].order.load() < busFx_[static_cast<size_t>(b)].order.load();
    });
    return out;
}

int ModerProcessor::busFxPoolSlot(int bus, int slot) const {
    if (bus < 0 || bus >= params::kNumFxBuses)
        return -1;
    const auto chain = busFxChain(bus);
    return slot >= 0 && slot < static_cast<int>(chain.size()) ? chain[static_cast<size_t>(slot)] : -1;
}

int ModerProcessor::busFxType(int bus, int slot) const {
    const int pool = busFxPoolSlot(bus, slot);
    return pool < 0 ? moderfx::FxNone : juce::jlimit(0, moderfx::NumFxTypes - 1, juce::roundToInt(busFxValue(pool, params::BusFxType)));
}

bool ModerProcessor::busFxOn(int bus, int slot) const {
    const int pool = busFxPoolSlot(bus, slot);
    return pool >= 0 && busFxValue(pool, params::BusFxOn) > 0.5f;
}

void ModerProcessor::setBusFxOn(int bus, int slot, bool on) {
    if (const int pool = busFxPoolSlot(bus, slot); pool >= 0) {
        busFxGesture(pool, params::BusFxOn, true);
        setBusFxValue(pool, params::BusFxOn, on ? 1.0f : 0.0f);
        busFxGesture(pool, params::BusFxOn, false);
    }
}

float ModerProcessor::busFxReductionDb(int bus, int slot) const noexcept {
    const int pool = busFxPoolSlot(bus, slot);
    return pool < 0 ? 0.0f : busFxPool_.getSlotReductionDb(pool);
}

float ModerProcessor::busFxValue(int pool, int key) const {
    if (pool < 0 || pool >= params::kBusFxPool || key < 0 || key >= params::kNumBusFxKeys)
        return 0.0f;
    return busFx_[static_cast<size_t>(pool)].v[static_cast<size_t>(key)].load();
}

void ModerProcessor::setBusFxValue(int pool, int key, float value) {
    if (pool < 0 || pool >= params::kBusFxPool || key < 0 || key >= params::kNumBusFxKeys)
        return;
    if (key == params::BusFxType) {
        const int type = juce::jlimit(0, moderfx::NumFxTypes - 1, juce::roundToInt(value));
        busFxPool_.ensureEngine(pool, type);
        value = static_cast<float>(type);
    } else {
        value = params::busFxFromNorm(key, params::busFxToNorm(key, value));
    }
    busFx_[static_cast<size_t>(pool)].v[static_cast<size_t>(key)].store(value);
    if (key == params::BusFxType)
        return;
    const int a = automationSlotOf(params::busFxDestId(pool, key));
    if (a >= 0) // the host sees the change (the audio thread then writes the same value back)
        autoParams_[static_cast<size_t>(a)]->setValueNotifyingHost(params::busFxToNorm(key, value));
}

void ModerProcessor::busFxGesture(int pool, int key, bool starting) {
    if (pool < 0 || pool >= params::kBusFxPool || key < 0 || key >= params::kNumBusFxKeys)
        return;
    const int a = automationSlotOf(params::busFxDestId(pool, key));
    if (a < 0)
        return;
    auto* param = autoParams_[static_cast<size_t>(a)];
    starting ? param->beginChangeGesture() : param->endChangeGesture();
}

void ModerProcessor::resetBusFxSlot(int pool, int type) {
    type = juce::jlimit(0, moderfx::NumFxTypes - 1, type);
    const auto& info = moderfx::fxInfo(type);
    setBusFxValue(pool, params::BusFxType, static_cast<float>(type));
    setBusFxValue(pool, params::BusFxMode, static_cast<float>(info.defaultMode));
    setBusFxValue(pool, params::BusFxMix, info.defaultMix);
    for (int k = 0; k < moderfx::numFxParams; ++k)
        setBusFxValue(pool, params::BusFxP1 + k, info.defaults[static_cast<size_t>(k)]);
    setBusFxValue(pool, params::BusFxOn, type != moderfx::FxNone ? 1.0f : 0.0f);
}

void ModerProcessor::setBusFxType(int bus, int slot, int type) {
    if (const int pool = busFxPoolSlot(bus, slot); pool >= 0) {
        busFxPool_.restart(pool);
        resetBusFxSlot(pool, type);
        refreshAutomationNames();
    }
}

// Re-numbers a bus's chain 0.., without `skipPool`, with `insertPool` placed at `insertAt` (-1 = the end).
void ModerProcessor::renumberBus(int bus, int skipPool, int insertPool, int insertAt) {
    auto chain = busFxChain(bus);
    chain.erase(std::remove(chain.begin(), chain.end(), skipPool), chain.end());
    if (insertPool >= 0) {
        chain.erase(std::remove(chain.begin(), chain.end(), insertPool), chain.end());
        const auto at = insertAt < 0 || insertAt > static_cast<int>(chain.size()) ? chain.size() : static_cast<size_t>(insertAt);
        chain.insert(chain.begin() + static_cast<std::ptrdiff_t>(at), insertPool);
    }
    for (size_t i = 0; i < chain.size(); ++i)
        busFx_[static_cast<size_t>(chain[i])].order.store(static_cast<int>(i));
    if (insertPool >= 0)
        busFx_[static_cast<size_t>(insertPool)].bus.store(bus);
}

int ModerProcessor::addBusFx(int bus, int type) {
    if (bus < 0 || bus >= params::kNumFxBuses)
        return -1;
    int pool = 0;
    while (pool < params::kBusFxPool && busFx_[static_cast<size_t>(pool)].bus.load() >= 0)
        ++pool;
    if (pool == params::kBusFxPool)
        return -1;
    busFxPool_.restart(pool);
    resetBusFxSlot(pool, type);
    renumberBus(bus, -1, pool, -1); // sets the order, then the bus (the audio thread picks it up)
    refreshAutomationNames();
    return busFxCount(bus) - 1;
}

void ModerProcessor::clearBusFxAutomation(int pool) {
    const auto prefix = "busfx" + juce::String(pool + 1) + "_";
    for (int a = 0; a < params::kNumAutomationSlots; ++a)
        if (apvts_.state.getProperty(params::autoDestProperty(a)).toString().startsWith(prefix))
            clearAutomation(a);
}

void ModerProcessor::removeBusFx(int bus, int slot) {
    const int pool = busFxPoolSlot(bus, slot);
    if (pool < 0)
        return;
    auto& f = busFx_[static_cast<size_t>(pool)];
    f.bus.store(-1);
    f.v[params::BusFxOn].store(0.0f);
    renumberBus(bus, pool, -1, -1);
    clearBusFxAutomation(pool);
    const auto prefix = "busfx" + juce::String(pool + 1) + "_"; // its mod routes go with it
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (modDest(m).startsWith(prefix))
            clearModSlot(m);
    refreshAutomationNames();
}

void ModerProcessor::moveBusFx(int bus, int from, int to) {
    const int pool = busFxPoolSlot(bus, from);
    if (pool < 0)
        return;
    renumberBus(bus, -1, pool, juce::jlimit(0, busFxCount(bus) - 1, to));
    refreshAutomationNames();
}

int ModerProcessor::moveBusFxToBus(int fromBus, int from, int toBus, int index) {
    if (fromBus < 0 || fromBus >= params::kNumFxBuses || toBus < 0 || toBus >= params::kNumFxBuses)
        return -1;
    const int pool = busFxPoolSlot(fromBus, from);
    if (pool < 0)
        return -1;
    if (fromBus == toBus) {
        const int to = juce::jlimit(0, busFxCount(fromBus) - 1, index < 0 ? busFxCount(fromBus) - 1 : index);
        moveBusFx(fromBus, from, to);
        return to;
    }
    // The same pool slot (its engine, tail and automation) joins the other chain
    const int count = busFxCount(toBus);
    index = index < 0 ? count : juce::jlimit(0, count, index);
    renumberBus(fromBus, pool, -1, -1);
    renumberBus(toBus, -1, pool, index);
    refreshAutomationNames();
    return index;
}

void ModerProcessor::clearBusFx() {
    for (int k = 0; k < params::kBusFxPool; ++k) {
        auto& f = busFx_[static_cast<size_t>(k)];
        f.bus.store(-1);
        f.order.store(0);
        for (auto& v : f.v)
            v.store(0.0f);
        f.v[params::BusFxMix].store(0.5f);
        busFxPool_.restart(k);
    }
}

// The bus effects in the state: a BUSFX child with one SLOT per used pool slot (pool, bus, order, values by key).
void ModerProcessor::saveBusFxToState() {
    static const juce::Identifier busFxType{"BUSFX"}, slotType{"SLOT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(busFxType), nullptr);
    juce::ValueTree tree{busFxType};
    for (int k = 0; k < params::kBusFxPool; ++k) {
        const auto& f = busFx_[static_cast<size_t>(k)];
        if (f.bus.load() < 0)
            continue;
        juce::ValueTree slot{slotType};
        slot.setProperty("pool", k, nullptr);
        slot.setProperty("bus", f.bus.load(), nullptr);
        slot.setProperty("order", f.order.load(), nullptr);
        for (int key = 0; key < params::kNumBusFxKeys; ++key)
            slot.setProperty(juce::Identifier(params::busFxKeys[key]), f.v[static_cast<size_t>(key)].load(), nullptr);
        tree.appendChild(slot, nullptr);
    }
    apvts_.state.appendChild(tree, nullptr);
}

void ModerProcessor::loadBusFxFromState() {
    clearBusFx();
    auto load = [this](int pool, int bus, int order, auto&& value) {
        auto& f = busFx_[static_cast<size_t>(pool)];
        const int type = juce::jlimit(0, moderfx::NumFxTypes - 1, juce::roundToInt(value(params::BusFxType, 0.0f)));
        busFxPool_.ensureEngine(pool, type);
        f.v[params::BusFxType].store(static_cast<float>(type));
        for (int key = 1; key < params::kNumBusFxKeys; ++key)
            f.v[static_cast<size_t>(key)].store(params::busFxFromNorm(key, params::busFxToNorm(key, value(key, key == params::BusFxMix ? 0.5f : 0.0f))));
        f.order.store(order);
        f.bus.store(bus);
    };
    const auto tree = apvts_.state.getChildWithName("BUSFX");
    if (tree.isValid()) {
        for (const auto& slot : tree) {
            const int pool = slot.getProperty("pool", -1), bus = slot.getProperty("bus", -1);
            if (pool < 0 || pool >= params::kBusFxPool || bus < 0 || bus >= params::kNumFxBuses)
                continue;
            load(pool, bus, slot.getProperty("order", 0), [&slot](int key, float def) {
                return static_cast<float>(slot.getProperty(juce::Identifier(params::busFxKeys[key]), def));
            });
        }
        return;
    }
    // An older state: four parameter slots per bus (PARAM children, plain values), packed from the first
    int pool = 0;
    for (int bus = 0; bus < params::kNumFxBuses; ++bus)
        for (int s = 0; s < 4 && pool < params::kBusFxPool; ++s) {
            auto param = [this, bus, s](int key, float def) {
                const auto child = apvts_.state.getChildWithProperty("id", params::legacyBusFxId(bus, s, params::busFxKeys[key]));
                return child.isValid() ? static_cast<float>(child.getProperty("value", def)) : def;
            };
            if (juce::roundToInt(param(params::BusFxType, 0.0f)) == moderfx::FxNone)
                break;
            load(pool++, bus, s, param);
        }
}

int ModerProcessor::lanesIntoBus(int bus) const {
    int mask = 0;
    const auto& pp = paths_[static_cast<size_t>(params::kVoicePath)];
    for (int l = 0; l < params::kNumLanes; ++l) {
        const int choice = juce::roundToInt(pp.lanes[static_cast<size_t>(l)].output->load());
        const int out = params::laneOutputValue(choice);
        if (out > l && out < params::kNumLanes)
            continue; // into a later lane
        const int b = out <= -2 && out >= -1 - params::kNumBuses ? -2 - out : params::kMainBus;
        if (b == bus)
            mask |= 1 << l;
    }
    return mask;
}

// ---------------------------------------------------------------------------------------------
// FM slots: the operator store

std::vector<std::unique_ptr<juce::RangedAudioParameter>> ModerProcessor::makeFmFieldTemplates() {
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> out(params::kNumFmFields);
    const auto percent = percentAttr();
    auto put = [&out](int field, std::unique_ptr<RangedAudioParameter> p) { out[static_cast<size_t>(field)] = std::move(p); };
    put(params::FmCoarse, std::make_unique<AudioParameterInt>(ParameterID{"coarse", 1}, "Ratio", 0, 32, 1,
                                                              AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                  return v <= 0 ? String("0.5") : String(v);
                                                              })));
    put(params::FmFine, std::make_unique<AudioParameterFloat>(ParameterID{"fine", 1}, "Fine", NormalisableRange<float>{0.0f, 0.99f, 0.01f}, 0.0f,
                                                              Attr().withStringFromValueFunction([](float v, int) {
                                                                  return "+" + String(roundToInt(v * 100.0f)) + " %";
                                                              }).withValueFromStringFunction([](const String& t) {
                                                                  return t.getFloatValue() / 100.0f;
                                                              })));
    put(params::FmDetune, std::make_unique<AudioParameterFloat>(ParameterID{"detune", 1}, "Detune", NormalisableRange<float>{-50.0f, 50.0f, 0.1f}, 0.0f,
                                                                Attr().withStringFromValueFunction([](float v, int) {
                                                                    return (v > 0.04f ? "+" : "") + String(v, 1) + " ct";
                                                                })));
    put(params::FmFixed, std::make_unique<AudioParameterBool>(ParameterID{"fixed", 1}, "Fixed", false));
    put(params::FmFixedHz, std::make_unique<AudioParameterFloat>(ParameterID{"hz", 1}, "Fixed Freq", hzRange(1.0f, 20000.0f), 440.0f,
                                                                 Attr().withStringFromValueFunction([](float v, int) { return hzText(v); })
                                                                     .withValueFromStringFunction([](const String& t) { return hzFromText(t); })));
    put(params::FmLevel, std::make_unique<AudioParameterFloat>(ParameterID{"level", 1}, "Level", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
    put(params::FmVelocity, std::make_unique<AudioParameterFloat>(ParameterID{"velocity", 1}, "Velocity", NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
    put(params::FmKeyScale, std::make_unique<AudioParameterFloat>(ParameterID{"keyscale", 1}, "Key Scale", NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                                  Attr().withStringFromValueFunction([](float v, int) {
                                                                      const int pct = roundToInt(v * 100.0f);
                                                                      return (pct > 0 ? "+" : "") + String(pct) + " %";
                                                                  }).withValueFromStringFunction([](const String& t) { return t.getFloatValue() / 100.0f; })));
    // Envelope: instant and full by default, so a carrier follows the oscillator's amp envelope until shaped.
    put(params::FmAttack, std::make_unique<AudioParameterFloat>(ParameterID{"attack", 1}, "Attack", timeRange(), 0.0f, timeAttr()));
    put(params::FmHold, std::make_unique<AudioParameterFloat>(ParameterID{"hold", 1}, "Hold", timeRange(), 0.0f, timeAttr()));
    put(params::FmDecay, std::make_unique<AudioParameterFloat>(ParameterID{"decay", 1}, "Decay", timeRange(), 300.0f, timeAttr()));
    put(params::FmSustain, std::make_unique<AudioParameterFloat>(ParameterID{"sustain", 1}, "Sustain", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
    put(params::FmRelease, std::make_unique<AudioParameterFloat>(ParameterID{"release", 1}, "Release", timeRange(), 3000.0f, timeAttr()));
    // DX7 operator (raw DX7 values), used in DX7 mode
    auto dxInt = [](const char* id, const char* name, int lo, int hi, int def) {
        return std::make_unique<AudioParameterInt>(ParameterID{id, 1}, name, lo, hi, def);
    };
    for (int i = 0; i < 4; ++i) {
        const String n(i + 1);
        put(params::FmDxR1 + i, dxInt(params::fmFieldNames[params::FmDxR1 + i], ("Rate " + n).toRawUTF8(), 0, 99, 99));
        put(params::FmDxL1 + i, dxInt(params::fmFieldNames[params::FmDxL1 + i], ("Level " + n).toRawUTF8(), 0, 99, i < 3 ? 99 : 0));
    }
    put(params::FmDxOut, dxInt("dx_out", "Output", 0, 99, 99));
    put(params::FmDxVel, dxInt("dx_vel", "Velocity Sens", 0, 7, 0));
    put(params::FmDxAms, dxInt("dx_ams", "Amp Mod Sens", 0, 3, 0));
    put(params::FmDxRateScale, dxInt("dx_rs", "Rate Scaling", 0, 7, 0));
    put(params::FmDxBreak, std::make_unique<AudioParameterInt>(ParameterID{"dx_bp", 1}, "Break Point", 0, 99, 39,
                                                               AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                   static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
                                                                   const int note = v + 21; // DX7 octave naming: MIDI 60 = C3
                                                                   return String(names[note % 12]) + String(note / 12 - 2);
                                                               })));
    put(params::FmDxLeftDepth, dxInt("dx_ld", "Left Depth", 0, 99, 0));
    put(params::FmDxRightDepth, dxInt("dx_rd", "Right Depth", 0, 99, 0));
    auto curve = [](const char* id, const char* name) {
        return std::make_unique<AudioParameterInt>(ParameterID{id, 1}, name, 0, 3, 0, AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
            return params::dxCurves[jlimit(0, 3, v)];
        }));
    };
    put(params::FmDxLeftCurve, curve("dx_lc", "Left Curve"));
    put(params::FmDxRightCurve, curve("dx_rc", "Right Curve"));
    put(params::FmDxDetune, std::make_unique<AudioParameterInt>(ParameterID{"dx_det", 1}, "Detune", -7, 7, 0,
                                                                AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                    return (v > 0 ? "+" : "") + String(v);
                                                                })));
    // Chip operator registers (raw chip values), used in voice mode with a chip model
    put(params::FmChAr, dxInt("ch_ar", "Attack Rate", 0, 31, 31));
    put(params::FmChD1r, dxInt("ch_d1r", "Decay 1 Rate", 0, 31, 0));
    put(params::FmChD2r, dxInt("ch_d2r", "Decay 2 Rate", 0, 31, 0));
    put(params::FmChRr, dxInt("ch_rr", "Release Rate", 0, 15, 15));
    put(params::FmChSl, std::make_unique<AudioParameterInt>(ParameterID{"ch_sl", 1}, "Sustain Level", 0, 15, 0,
                                                            AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                return v == 0 ? String("0 dB") : "-" + String(v == 15 ? 93 : v * 3) + " dB";
                                                            })));
    put(params::FmChTl, std::make_unique<AudioParameterInt>(ParameterID{"ch_tl", 1}, "Total Level", 0, 127, 0,
                                                            AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                return v == 0 ? String("0 dB") : "-" + String(static_cast<float>(v) * 0.75f, 1) + " dB";
                                                            })));
    put(params::FmChKs, dxInt("ch_ks", "Key Scale Rate", 0, 3, 0));
    put(params::FmChMul, std::make_unique<AudioParameterInt>(ParameterID{"ch_mul", 1}, "Multiple", 0, 15, 1,
                                                             AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                 return v == 0 ? String("x0.5") : "x" + String(v);
                                                             })));
    put(params::FmChDt1, std::make_unique<AudioParameterInt>(ParameterID{"ch_dt1", 1}, "Detune 1", -3, 3, 0,
                                                             AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                 return (v > 0 ? "+" : "") + String(v);
                                                             })));
    put(params::FmChDt2, std::make_unique<AudioParameterInt>(ParameterID{"ch_dt2", 1}, "Detune 2", 0, 3, 0,
                                                             AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                 static const char* const t[] = {"x1", "x1.41", "x1.57", "x1.73"};
                                                                 return String(t[jlimit(0, 3, v)]);
                                                             })));
    put(params::FmChAm, std::make_unique<AudioParameterBool>(ParameterID{"ch_am", 1}, "Tremolo", false));
    put(params::FmChSsg, std::make_unique<AudioParameterInt>(ParameterID{"ch_ssg", 1}, "Looping Envelope", 0, 15, 0,
                                                             AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                 if (v < 8)
                                                                     return String("Off");
                                                                 static const char* const t[] = {"Saw Down", "Down Hold", "Tri Down", "Down High",
                                                                                                 "Saw Up", "Up High", "Tri Up", "Up Hold"};
                                                                 return String(t[v & 7]);
                                                             })));
    put(params::FmChWave, std::make_unique<AudioParameterChoice>(ParameterID{"ch_wave", 1}, "Waveform", params::pcWaves, 0));
    put(params::FmChKsl, std::make_unique<AudioParameterInt>(ParameterID{"ch_ksl", 1}, "Key Scale Level", 0, 3, 0,
                                                             AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                 static const char* const t[] = {"0", "1.5 dB/oct", "3 dB/oct", "6 dB/oct"};
                                                                 return String(t[jlimit(0, 3, v)]);
                                                             })));
    put(params::FmChSus, std::make_unique<AudioParameterBool>(ParameterID{"ch_sus", 1}, "Sustain", true));
    put(params::FmChVib, std::make_unique<AudioParameterBool>(ParameterID{"ch_vib", 1}, "Vibrato", false));
    return out;
}

std::vector<std::unique_ptr<juce::RangedAudioParameter>> ModerProcessor::makeFmVoiceTemplates() {
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> out(params::kNumFmVoiceFields);
    auto put = [&out](int field, std::unique_ptr<RangedAudioParameter> p) { out[static_cast<size_t>(field)] = std::move(p); };
    auto dxInt = [](int field, const char* name, int lo, int hi, int def) {
        return std::make_unique<AudioParameterInt>(ParameterID{params::fmVoiceFieldNames[field], 1}, name, lo, hi, def);
    };
    put(params::FmvDx, std::make_unique<AudioParameterBool>(ParameterID{"dx", 1}, "Voice Mode", false));
    for (int i = 0; i < 4; ++i) {
        put(params::FmvPitchR1 + i, dxInt(params::FmvPitchR1 + i, "Pitch Rate", 0, 99, 99));
        put(params::FmvPitchL1 + i, dxInt(params::FmvPitchL1 + i, "Pitch Level", 0, 99, 50));
    }
    put(params::FmvLfoSpeed, dxInt(params::FmvLfoSpeed, "LFO Speed", 0, 99, 35));
    put(params::FmvLfoDelay, dxInt(params::FmvLfoDelay, "LFO Delay", 0, 99, 0));
    put(params::FmvLfoPmd, dxInt(params::FmvLfoPmd, "LFO Pitch Depth", 0, 99, 0));
    put(params::FmvLfoAmd, dxInt(params::FmvLfoAmd, "LFO Amp Depth", 0, 99, 0));
    put(params::FmvLfoWave, std::make_unique<AudioParameterChoice>(ParameterID{"lfo_wave", 1}, "LFO Wave", params::dxLfoWaves, 0));
    put(params::FmvLfoSync, std::make_unique<AudioParameterBool>(ParameterID{"lfo_sync", 1}, "LFO Key Sync", true));
    put(params::FmvPitchModSens, dxInt(params::FmvPitchModSens, "Pitch Mod Sens", 0, 7, 3));
    put(params::FmvOscSync, std::make_unique<AudioParameterBool>(ParameterID{"osc_sync", 1}, "Osc Key Sync", true));
    put(params::FmvTranspose, std::make_unique<AudioParameterInt>(ParameterID{"transpose", 1}, "Transpose", -24, 24, 0,
                                                                  AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                                      return (v > 0 ? "+" : "") + String(v) + " st";
                                                                  })));
    put(params::FmvModel, std::make_unique<AudioParameterChoice>(ParameterID{"model", 1}, "Engine Model", params::fmModels, 0));
    put(params::FmvChLfoFreq, dxInt(params::FmvChLfoFreq, "Chip LFO Rate", 0, 255, 0));
    put(params::FmvChLfoOn, std::make_unique<AudioParameterBool>(ParameterID{"ch_lfo_on", 1}, "Chip LFO On", true));
    put(params::FmvChAmd, dxInt(params::FmvChAmd, "Chip AM Depth", 0, 127, 0));
    put(params::FmvChPmd, dxInt(params::FmvChPmd, "Chip PM Depth", 0, 127, 0));
    put(params::FmvChLfoWave, std::make_unique<AudioParameterChoice>(ParameterID{"ch_lfo_wave", 1}, "Chip LFO Wave", params::chipLfoWaves, 2));
    put(params::FmvChAms, dxInt(params::FmvChAms, "Chip AM Sens", 0, 3, 0));
    put(params::FmvChPms, dxInt(params::FmvChPms, "Chip PM Sens", 0, 7, 0));
    put(params::FmvChDeepAm, std::make_unique<AudioParameterBool>(ParameterID{"ch_deep_am", 1}, "Deep Tremolo", false));
    put(params::FmvChDeepVib, std::make_unique<AudioParameterBool>(ParameterID{"ch_deep_vib", 1}, "Deep Vibrato", false));
    put(params::FmvChCharacter, std::make_unique<AudioParameterBool>(ParameterID{"ch_character", 1}, "Chip Character", false));
    return out;
}

float ModerProcessor::fmVoiceDefault(int field) const {
    auto& t = fmVoiceField(field);
    return t.convertFrom0to1(t.getDefaultValue());
}

float ModerProcessor::fmVoiceValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumFmVoiceFields)
        return 0.0f;
    return fm_[static_cast<size_t>(slot)].voice[static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setFmVoiceValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumFmVoiceFields)
        return;
    auto& t = fmVoiceField(field);
    fm_[static_cast<size_t>(slot)].voice[static_cast<size_t>(field)].store(t.convertFrom0to1(t.convertTo0to1(value)));
}

void ModerProcessor::loadDxVoice(int slot, const moder::dx7::VoiceData& voice, const juce::String& source, bool fitAmpEnvelope) {
    namespace dx = moder::dx7;
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    moder::FmSettings f;
    dx::toFmSettings(voice, f);
    auto at = [&voice](int i) { return static_cast<float>(voice[static_cast<size_t>(i)]); };
    for (int t = 0; t < params::kNumFmOps; ++t) {
        for (int k = 0; k < params::kNumFmOps; ++k)
            setFmRoute(slot, t, k, f.mod[static_cast<size_t>(t)][static_cast<size_t>(k)]);
        setFmRoute(slot, t, params::kFmOut, f.out[static_cast<size_t>(t)]);
    }
    for (int k = 0; k < params::kNumFmOps; ++k) {
        for (int fld = 0; fld < params::kNumFmFields; ++fld) // moder's own operator settings back to their defaults
            setFmValue(slot, k, fld, fmDefault(k, fld));
        const int b = dx::opBase(k);
        const auto& d = f.ops[static_cast<size_t>(k)].dx;
        const bool fixed = at(b + dx::OpMode) > 0.5f;
        setFmValue(slot, k, params::FmFixed, fixed ? 1.0f : 0.0f);
        setFmValue(slot, k, params::FmCoarse, at(b + dx::OpCoarse));
        setFmValue(slot, k, params::FmFine, at(b + dx::OpFine) * 0.01f);
        setFmValue(slot, k, params::FmFixedHz, f.ops[static_cast<size_t>(k)].fixedHz);
        for (int i = 0; i < 4; ++i) {
            setFmValue(slot, k, params::FmDxR1 + i, d.rate[static_cast<size_t>(i)]);
            setFmValue(slot, k, params::FmDxL1 + i, d.level[static_cast<size_t>(i)]);
        }
        setFmValue(slot, k, params::FmDxOut, d.outputLevel);
        setFmValue(slot, k, params::FmDxVel, d.velSens);
        setFmValue(slot, k, params::FmDxAms, d.ampModSens);
        setFmValue(slot, k, params::FmDxRateScale, d.rateScale);
        setFmValue(slot, k, params::FmDxBreak, d.breakPoint);
        setFmValue(slot, k, params::FmDxLeftDepth, d.leftDepth);
        setFmValue(slot, k, params::FmDxRightDepth, d.rightDepth);
        setFmValue(slot, k, params::FmDxLeftCurve, d.leftCurve);
        setFmValue(slot, k, params::FmDxRightCurve, d.rightCurve);
        setFmValue(slot, k, params::FmDxDetune, d.detune);
        // the same operator as chip registers, for switching the voice to a chip model
        setChipFields(slot, k, moder::fmimport::chipFromClassic(d, juce::roundToInt(at(b + dx::OpCoarse)), moder::FmChipModel::Arcade4));
    }
    for (int fld = params::FmvModel; fld < params::kNumFmVoiceFields; ++fld)
        setFmVoiceValue(slot, fld, fmVoiceDefault(fld));
    setFmVoiceValue(slot, params::FmvChAmd, static_cast<float>(f.dx.lfoAmd) * 127.0f / 99.0f);
    setFmVoiceValue(slot, params::FmvChPmd, static_cast<float>(f.dx.lfoPmd) * 127.0f / 99.0f);
    setFmVoiceValue(slot, params::FmvChLfoFreq, static_cast<float>(f.dx.lfoSpeed) * 255.0f / 99.0f);
    setFmVoiceValue(slot, params::FmvChPms, f.dx.pitchModSens);
    const auto& x = f.dx;
    for (int i = 0; i < 4; ++i) {
        setFmVoiceValue(slot, params::FmvPitchR1 + i, x.pitchRate[static_cast<size_t>(i)]);
        setFmVoiceValue(slot, params::FmvPitchL1 + i, x.pitchLevel[static_cast<size_t>(i)]);
    }
    setFmVoiceValue(slot, params::FmvLfoSpeed, x.lfoSpeed);
    setFmVoiceValue(slot, params::FmvLfoDelay, x.lfoDelay);
    setFmVoiceValue(slot, params::FmvLfoPmd, x.lfoPmd);
    setFmVoiceValue(slot, params::FmvLfoAmd, x.lfoAmd);
    setFmVoiceValue(slot, params::FmvLfoWave, x.lfoWave);
    setFmVoiceValue(slot, params::FmvLfoSync, x.lfoSync ? 1.0f : 0.0f);
    setFmVoiceValue(slot, params::FmvPitchModSens, x.pitchModSens);
    setFmVoiceValue(slot, params::FmvOscSync, x.oscSync ? 1.0f : 0.0f);
    setFmVoiceValue(slot, params::FmvTranspose, x.transpose);
    setFmVoiceValue(slot, params::FmvDx, 1.0f);
    setParam(apvts_, params::keyId(slot, "fm_amount"), 1.0f);
    setParam(apvts_, params::keyId(slot, "fm_feedback"), 1.0f);
    fmNames_[static_cast<size_t>(slot)] = {juce::String(dx::voiceName(voice)), source};

    if (!fitAmpEnvelope)
        return;
    const int env = juce::roundToInt(apvts_.getRawParameterValue(params::oscAmpEnvId(params::keyOsc(slot)))->load());
    if (env < 0 || env >= params::kAmpEnvNone)
        return;
    // The longest release among the carriers, at a middle note and full velocity
    double release = 0.05;
    for (int k = 0; k < params::kNumFmOps; ++k) {
        if (f.out[static_cast<size_t>(k)] <= 0.0f)
            continue;
        const auto& d = f.ops[static_cast<size_t>(k)].dx;
        const int ol = dx::operatorOutLevel(d.outputLevel, 60, 100, d.breakPoint, d.leftDepth, d.rightDepth, d.leftCurve, d.rightCurve, d.velSens);
        release = std::max(release, dx::releaseSeconds(d.rate, d.level, ol, dx::scaleRate(60, d.rateScale), 10.0));
    }
    const int e = env + 1;
    setParam(apvts_, params::envId(e, "attack"), 0.0f);
    setParam(apvts_, params::envId(e, "hold"), 0.0f);
    setParam(apvts_, params::envId(e, "sustain"), 1.0f);
    setParam(apvts_, params::envId(e, "release"), static_cast<float>(std::min(10000.0, release * 1000.0 * 1.1)));
}

void ModerProcessor::leaveDxMode(int slot) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    // Feedback cells: DX7 scaling (cell 1 = feedback 7) back to moder's (a cell of 1 is about the same as DX7 feedback 5)
    for (int t = 0; t < params::kNumFmOps; ++t)
        for (int k = 0; k <= t; ++k)
            setFmRoute(slot, t, k, fmRoute(slot, t, k) * (k == t ? 1.0f : 0.15f));
    for (int k = 0; k < params::kNumFmOps; ++k) // a rough match of the DX7 output level
        setFmValue(slot, k, params::FmLevel, std::pow(2.0f, (static_cast<float>(moder::dx7::scaleOutLevel(juce::roundToInt(fmValue(slot, k, params::FmDxOut)))) - 127.0f) / 8.0f));
    setFmVoiceValue(slot, params::FmvDx, 0.0f);
    fmNames_[static_cast<size_t>(slot)] = {};
}

void ModerProcessor::setChipFields(int slot, int k, const moder::FmOperator::Chip& c) {
    setFmValue(slot, k, params::FmChAr, c.ar);
    setFmValue(slot, k, params::FmChD1r, c.d1r);
    setFmValue(slot, k, params::FmChD2r, c.d2r);
    setFmValue(slot, k, params::FmChRr, c.rr);
    setFmValue(slot, k, params::FmChSl, c.sl);
    setFmValue(slot, k, params::FmChTl, c.tl);
    setFmValue(slot, k, params::FmChKs, c.ks);
    setFmValue(slot, k, params::FmChMul, c.mul);
    setFmValue(slot, k, params::FmChDt1, c.dt1);
    setFmValue(slot, k, params::FmChDt2, c.dt2);
    setFmValue(slot, k, params::FmChAm, c.am ? 1.0f : 0.0f);
    setFmValue(slot, k, params::FmChSsg, c.ssg);
    setFmValue(slot, k, params::FmChWave, c.wave);
    setFmValue(slot, k, params::FmChKsl, c.ksl);
    setFmValue(slot, k, params::FmChSus, c.sustain ? 1.0f : 0.0f);
    setFmValue(slot, k, params::FmChVib, c.vib ? 1.0f : 0.0f);
}

moder::FmOperator::Chip ModerProcessor::chipFields(int slot, int k) const {
    moder::FmSettings f;
    readFm(slot, f);
    return f.ops[static_cast<size_t>(k)].chip;
}

void ModerProcessor::loadChipVoice(int slot, const moder::fmimport::ChipPatch& p, const juce::String& source, bool fitAmpEnvelope) {
    namespace fi = moder::fmimport;
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    // the classic approximation first (classic fields, pitch envelope, amp envelope fit), then the chip itself
    loadDxVoice(slot, fi::toClassic(p), source, fitAmpEnvelope);
    moder::FmMatrix mod{};
    std::array<float, moder::kNumFmOps> out{};
    fi::routing(p, mod, out);
    for (int t = 0; t < params::kNumFmOps; ++t) {
        for (int k = 0; k < params::kNumFmOps; ++k)
            setFmRoute(slot, t, k, mod[static_cast<size_t>(t)][static_cast<size_t>(k)]);
        setFmRoute(slot, t, params::kFmOut, out[static_cast<size_t>(t)]);
    }
    for (int k = 0; k < params::kNumFmOps; ++k) {
        setFmValue(slot, k, params::FmLevel, 0.0f); // operators the patch doesn't use stay off
        setFmValue(slot, k, params::FmFixed, 0.0f);
    }
    for (int i = 0; i < p.numOps(); ++i) {
        const int k = fi::engineOp(i);
        setChipFields(slot, k, p.ops[static_cast<size_t>(i)]);
        setFmValue(slot, k, params::FmLevel, 1.0f);
    }
    const auto& v = p.voice;
    setFmVoiceValue(slot, params::FmvChLfoFreq, v.lfoFreq);
    setFmVoiceValue(slot, params::FmvChLfoOn, v.lfoOn ? 1.0f : 0.0f);
    setFmVoiceValue(slot, params::FmvChAmd, v.amd);
    setFmVoiceValue(slot, params::FmvChPmd, v.pmd);
    setFmVoiceValue(slot, params::FmvChLfoWave, v.lfoWave);
    setFmVoiceValue(slot, params::FmvChAms, v.ams);
    setFmVoiceValue(slot, params::FmvChPms, v.pms);
    setFmVoiceValue(slot, params::FmvChDeepAm, v.deepAm ? 1.0f : 0.0f);
    setFmVoiceValue(slot, params::FmvChDeepVib, v.deepVib ? 1.0f : 0.0f);
    setFmVoiceValue(slot, params::FmvTranspose, 0.0f);
    setFmVoiceValue(slot, params::FmvOscSync, 1.0f);
    setFmVoiceValue(slot, params::FmvModel, static_cast<float>(p.model));
    fmNames_[static_cast<size_t>(slot)] = {juce::String(p.name), source};
}

void ModerProcessor::setFmModel(int slot, moder::FmChipModel model) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    const auto from = fmModel(slot);
    if (!fmIsDx(slot)) // picking a model turns voice mode on
        setFmVoiceValue(slot, params::FmvDx, 1.0f);
    if (from == model)
        return;
    if (from != moder::FmChipModel::Classic6 && model != moder::FmChipModel::Classic6)
        for (int k = 0; k < params::kNumFmOps; ++k)
            setChipFields(slot, k, moder::fmimport::convertChip(chipFields(slot, k), from, model));
    if (!fmIsDx(slot))
        setFmVoiceValue(slot, params::FmvDx, 1.0f);
    setFmVoiceValue(slot, params::FmvModel, static_cast<float>(model));
}

ModerProcessor::FmSnapshot ModerProcessor::captureFm(int slot) const {
    FmSnapshot s;
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return s;
    const auto& st = fm_[static_cast<size_t>(slot)];
    for (size_t t = 0; t < s.route.size(); ++t)
        for (size_t k = 0; k < s.route[t].size(); ++k)
            s.route[t][k] = st.route[t][k].load();
    for (size_t k = 0; k < s.v.size(); ++k)
        for (size_t f = 0; f < s.v[k].size(); ++f)
            s.v[k][f] = st.v[k][f].load();
    for (size_t f = 0; f < s.voice.size(); ++f)
        s.voice[f] = st.voice[f].load();
    const auto& sp = slots_[static_cast<size_t>(slot)];
    s.amount = sp.fmAmount->load();
    s.feedback = sp.fmFeedback->load();
    s.name = fmNames_[static_cast<size_t>(slot)].name;
    s.source = fmNames_[static_cast<size_t>(slot)].source;
    const int env = juce::roundToInt(apvts_.getRawParameterValue(params::oscAmpEnvId(params::keyOsc(slot)))->load());
    if (env >= 0 && env < params::kAmpEnvNone) {
        s.ampEnv = env;
        for (size_t i = 0; i < s.envValues.size(); ++i)
            s.envValues[i] = apvts_.getRawParameterValue(params::envId(env + 1, kEnvStages[i]))->load();
    }
    return s;
}

void ModerProcessor::restoreFm(int slot, const FmSnapshot& s) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    auto& st = fm_[static_cast<size_t>(slot)];
    for (size_t t = 0; t < s.route.size(); ++t)
        for (size_t k = 0; k < s.route[t].size(); ++k)
            st.route[t][k].store(s.route[t][k]);
    for (size_t k = 0; k < s.v.size(); ++k)
        for (size_t f = 0; f < s.v[k].size(); ++f)
            st.v[k][f].store(s.v[k][f]);
    for (size_t f = 0; f < s.voice.size(); ++f)
        st.voice[f].store(s.voice[f]);
    setParam(apvts_, params::keyId(slot, "fm_amount"), s.amount);
    setParam(apvts_, params::keyId(slot, "fm_feedback"), s.feedback);
    fmNames_[static_cast<size_t>(slot)] = {s.name, s.source};
    if (s.ampEnv >= 0)
        for (size_t i = 0; i < s.envValues.size(); ++i)
            setParam(apvts_, params::envId(s.ampEnv + 1, kEnvStages[i]), s.envValues[i]);
}

float ModerProcessor::fmDefault(int, int field) const {
    auto& t = fmField(field);
    return t.convertFrom0to1(t.getDefaultValue());
}

float ModerProcessor::fmValue(int slot, int op, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || op < 0 || op >= params::kNumFmOps || field < 0 || field >= params::kNumFmFields)
        return 0.0f;
    return fm_[static_cast<size_t>(slot)].v[static_cast<size_t>(op)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setFmValue(int slot, int op, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || op < 0 || op >= params::kNumFmOps || field < 0 || field >= params::kNumFmFields)
        return;
    auto& t = fmField(field);
    fm_[static_cast<size_t>(slot)].v[static_cast<size_t>(op)][static_cast<size_t>(field)].store(t.convertFrom0to1(t.convertTo0to1(value)));
}

float ModerProcessor::fmRoute(int slot, int to, int from) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || to < 0 || to >= params::kNumFmOps || from < 0 || from > params::kFmOut)
        return 0.0f;
    return fm_[static_cast<size_t>(slot)].route[static_cast<size_t>(to)][static_cast<size_t>(from)].load(std::memory_order_relaxed);
}

void ModerProcessor::setFmRoute(int slot, int to, int from, float amount) {
    if (slot < 0 || slot >= params::kNumSlotKeys || to < 0 || to >= params::kNumFmOps || from < 0 || from > params::kFmOut)
        return;
    fm_[static_cast<size_t>(slot)].route[static_cast<size_t>(to)][static_cast<size_t>(from)].store(juce::jlimit(0.0f, 1.0f, amount));
}

void ModerProcessor::applyFmPreset(int slot, int algorithm) {
    moder::FmSettings f;
    if (algorithm >= 0)
        moder::applyFmAlgorithm(algorithm, f.mod, f.out);
    for (int t = 0; t < params::kNumFmOps; ++t) {
        for (int k = 0; k < params::kNumFmOps; ++k)
            setFmRoute(slot, t, k, f.mod[static_cast<size_t>(t)][static_cast<size_t>(k)]);
        setFmRoute(slot, t, params::kFmOut, f.out[static_cast<size_t>(t)]);
    }
}

void ModerProcessor::clearFm() {
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        auto& st = fm_[static_cast<size_t>(s)];
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int f = 0; f < params::kNumFmFields; ++f)
                st.v[static_cast<size_t>(k)][static_cast<size_t>(f)].store(fmDefault(k, f));
        for (int f = 0; f < params::kNumFmVoiceFields; ++f)
            st.voice[static_cast<size_t>(f)].store(fmVoiceDefault(f));
        fmNames_[static_cast<size_t>(s)] = {};
        applyFmPreset(s, -1);
    }
}

void ModerProcessor::readFm(int slot, moder::FmSettings& out) const {
    const auto& st = fm_[static_cast<size_t>(slot)];
    for (size_t t = 0; t < static_cast<size_t>(params::kNumFmOps); ++t) {
        for (size_t k = 0; k < static_cast<size_t>(params::kNumFmOps); ++k)
            out.mod[t][k] = st.route[t][k].load(std::memory_order_relaxed);
        out.out[t] = st.route[t][static_cast<size_t>(params::kFmOut)].load(std::memory_order_relaxed);
    }
    for (int k = 0; k < params::kNumFmOps; ++k) {
        const auto& v = st.v[static_cast<size_t>(k)];
        auto get = [&v](int f) { return v[static_cast<size_t>(f)].load(std::memory_order_relaxed); };
        auto& op = out.ops[static_cast<size_t>(k)];
        op.ratio = params::fmRatio(get(params::FmCoarse), get(params::FmFine));
        op.detuneCents = get(params::FmDetune);
        op.fixed = get(params::FmFixed) > 0.5f;
        op.fixedHz = get(params::FmFixedHz);
        op.level = get(params::FmLevel);
        op.velocity = get(params::FmVelocity);
        op.keyScale = get(params::FmKeyScale);
        op.env.attack = get(params::FmAttack) * 0.001f;
        op.env.hold = get(params::FmHold) * 0.001f;
        op.env.decay = get(params::FmDecay) * 0.001f;
        op.env.sustain = get(params::FmSustain);
        op.env.release = get(params::FmRelease) * 0.001f;
        auto u8 = [&get](int f) { return static_cast<std::uint8_t>(juce::jlimit(0, 99, juce::roundToInt(get(f)))); };
        auto& d = op.dx;
        for (size_t i = 0; i < 4; ++i) {
            d.rate[i] = u8(params::FmDxR1 + static_cast<int>(i));
            d.level[i] = u8(params::FmDxL1 + static_cast<int>(i));
        }
        d.outputLevel = u8(params::FmDxOut);
        d.velSens = u8(params::FmDxVel);
        d.ampModSens = u8(params::FmDxAms);
        d.rateScale = u8(params::FmDxRateScale);
        d.breakPoint = u8(params::FmDxBreak);
        d.leftDepth = u8(params::FmDxLeftDepth);
        d.rightDepth = u8(params::FmDxRightDepth);
        d.leftCurve = u8(params::FmDxLeftCurve);
        d.rightCurve = u8(params::FmDxRightCurve);
        d.detune = static_cast<std::int8_t>(juce::jlimit(-7, 7, juce::roundToInt(get(params::FmDxDetune))));
        auto ci = [&get](int f, int lo, int hi) { return juce::jlimit(lo, hi, juce::roundToInt(get(f))); };
        auto& c = op.chip;
        c.ar = static_cast<std::uint8_t>(ci(params::FmChAr, 0, 31));
        c.d1r = static_cast<std::uint8_t>(ci(params::FmChD1r, 0, 31));
        c.d2r = static_cast<std::uint8_t>(ci(params::FmChD2r, 0, 31));
        c.rr = static_cast<std::uint8_t>(ci(params::FmChRr, 0, 15));
        c.sl = static_cast<std::uint8_t>(ci(params::FmChSl, 0, 15));
        c.tl = static_cast<std::uint8_t>(ci(params::FmChTl, 0, 127));
        c.ks = static_cast<std::uint8_t>(ci(params::FmChKs, 0, 3));
        c.mul = static_cast<std::uint8_t>(ci(params::FmChMul, 0, 15));
        c.dt1 = static_cast<std::int8_t>(ci(params::FmChDt1, -3, 3));
        c.dt2 = static_cast<std::uint8_t>(ci(params::FmChDt2, 0, 3));
        c.am = get(params::FmChAm) > 0.5f;
        c.ssg = static_cast<std::uint8_t>(ci(params::FmChSsg, 0, 15));
        c.wave = static_cast<std::uint8_t>(ci(params::FmChWave, 0, 7));
        c.ksl = static_cast<std::uint8_t>(ci(params::FmChKsl, 0, 3));
        c.sustain = get(params::FmChSus) > 0.5f;
        c.vib = get(params::FmChVib) > 0.5f;
    }
    auto voice = [&st](int f) { return st.voice[static_cast<size_t>(f)].load(std::memory_order_relaxed); };
    auto vu8 = [&voice](int f) { return static_cast<std::uint8_t>(juce::jlimit(0, 99, juce::roundToInt(voice(f)))); };
    auto& x = out.dx;
    x.on = voice(params::FmvDx) > 0.5f;
    for (size_t i = 0; i < 4; ++i) {
        x.pitchRate[i] = vu8(params::FmvPitchR1 + static_cast<int>(i));
        x.pitchLevel[i] = vu8(params::FmvPitchL1 + static_cast<int>(i));
    }
    x.lfoSpeed = vu8(params::FmvLfoSpeed);
    x.lfoDelay = vu8(params::FmvLfoDelay);
    x.lfoPmd = vu8(params::FmvLfoPmd);
    x.lfoAmd = vu8(params::FmvLfoAmd);
    x.lfoWave = vu8(params::FmvLfoWave);
    x.lfoSync = voice(params::FmvLfoSync) > 0.5f;
    x.pitchModSens = vu8(params::FmvPitchModSens);
    x.oscSync = voice(params::FmvOscSync) > 0.5f;
    x.transpose = static_cast<std::int8_t>(juce::jlimit(-24, 24, juce::roundToInt(voice(params::FmvTranspose))));
    auto vi = [&voice](int f, int lo, int hi) { return static_cast<std::uint8_t>(juce::jlimit(lo, hi, juce::roundToInt(voice(f)))); };
    x.model = static_cast<moder::FmChipModel>(vi(params::FmvModel, 0, static_cast<int>(moder::FmChipModel::kCount) - 1));
    auto& c = x.chip;
    c.lfoFreq = vi(params::FmvChLfoFreq, 0, 255);
    c.lfoOn = voice(params::FmvChLfoOn) > 0.5f;
    c.amd = vi(params::FmvChAmd, 0, 127);
    c.pmd = vi(params::FmvChPmd, 0, 127);
    c.lfoWave = vi(params::FmvChLfoWave, 0, 3);
    c.ams = vi(params::FmvChAms, 0, 3);
    c.pms = vi(params::FmvChPms, 0, 7);
    c.deepAm = voice(params::FmvChDeepAm) > 0.5f;
    c.deepVib = voice(params::FmvChDeepVib) > 0.5f;
    c.character = voice(params::FmvChCharacter) > 0.5f;
}

moder::FmSettings ModerProcessor::fmSettings(int slot) const {
    moder::FmSettings out;
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return out;
    readFm(slot, out);
    const auto& sp = slots_[static_cast<size_t>(slot)];
    out.amount = sp.fmAmount->load();
    out.feedback = sp.fmFeedback->load();
    return out;
}

static juce::Identifier fmRouteProperty(int to, int from) {
    return "r" + juce::String(to + 1) + "_" + (from == params::kFmOut ? juce::String("out") : juce::String(from + 1));
}

// The FM store in the state: an FM child with one SLOT per slot that differs from the defaults
// (key, then routing cells rT_F / rT_out and fmopN_<field> properties for the values that differ).
void ModerProcessor::saveFmToState() {
    static const juce::Identifier fmType{"FM"}, slotType{"SLOT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(fmType), nullptr);
    juce::ValueTree fm{fmType};
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t{slotType};
        for (int to = 0; to < params::kNumFmOps; ++to)
            for (int from = 0; from <= params::kFmOut; ++from) {
                const float v = fmRoute(s, to, from);
                const float def = to == 0 && from == params::kFmOut ? 1.0f : 0.0f;
                if (!juce::approximatelyEqual(v, def))
                    t.setProperty(fmRouteProperty(to, from), v, nullptr);
            }
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int f = 0; f < params::kNumFmFields; ++f) {
                const float v = fmValue(s, k, f);
                if (!juce::approximatelyEqual(v, fmDefault(k, f)))
                    t.setProperty("fmop" + juce::String(k + 1) + "_" + params::fmFieldNames[f], v, nullptr);
            }
        for (int f = 0; f < params::kNumFmVoiceFields; ++f) {
            const float v = fmVoiceValue(s, f);
            if (!juce::approximatelyEqual(v, fmVoiceDefault(f)))
                t.setProperty(juce::String("fmv_") + params::fmVoiceFieldNames[f], v, nullptr);
        }
        const auto& names = fmNames_[static_cast<size_t>(s)];
        if (names.name.isNotEmpty())
            t.setProperty("dx_name", names.name, nullptr);
        if (names.source.isNotEmpty())
            t.setProperty("dx_source", names.source, nullptr);
        if (t.getNumProperties() == 0)
            continue;
        t.setProperty("key", s, nullptr);
        fm.appendChild(t, nullptr);
    }
    apvts_.state.appendChild(fm, nullptr);
}

void ModerProcessor::loadFmFromState() {
    clearFm();
    for (const auto& t : apvts_.state.getChildWithName("FM")) {
        const int s = t.getProperty("key", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int to = 0; to < params::kNumFmOps; ++to)
            for (int from = 0; from <= params::kFmOut; ++from) {
                const auto id = fmRouteProperty(to, from);
                if (t.hasProperty(id))
                    setFmRoute(s, to, from, t.getProperty(id));
            }
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int f = 0; f < params::kNumFmFields; ++f) {
                const juce::Identifier id{"fmop" + juce::String(k + 1) + "_" + params::fmFieldNames[f]};
                if (t.hasProperty(id))
                    setFmValue(s, k, f, t.getProperty(id));
            }
        for (int f = 0; f < params::kNumFmVoiceFields; ++f) {
            const juce::Identifier id{juce::String("fmv_") + params::fmVoiceFieldNames[f]};
            if (t.hasProperty(id))
                setFmVoiceValue(s, f, t.getProperty(id));
        }
        fmNames_[static_cast<size_t>(s)] = {t.getProperty("dx_name").toString(), t.getProperty("dx_source").toString()};
    }
}

// ---------------------------------------------------------------------------------------------
// Spectral store

float ModerProcessor::spectralValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumSpectralFields)
        return 0.0f;
    return spectral_[static_cast<size_t>(slot)].v[static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setSpectralValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumSpectralFields)
        return;
    const auto& f = params::spectralFields[field];
    spectral_[static_cast<size_t>(slot)].v[static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, value), std::memory_order_relaxed);
}

float ModerProcessor::lensValue(int slot, int lens, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || lens < 0 || lens >= moder::kNumSpectralLenses || field < 0 || field >= params::kNumLensFields)
        return 0.0f;
    return spectral_[static_cast<size_t>(slot)].lens[static_cast<size_t>(lens)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setLensValue(int slot, int lens, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || lens < 0 || lens >= moder::kNumSpectralLenses || field < 0 || field >= params::kNumLensFields)
        return;
    const auto& f = params::lensFields[field];
    spectral_[static_cast<size_t>(slot)].lens[static_cast<size_t>(lens)][static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, value),
                                                                                                         std::memory_order_relaxed);
}

moder::SpectralSettings ModerProcessor::spectralSettings(int slot) const {
    moder::SpectralSettings out;
    auto v = [&](int f) { return spectralValue(slot, f); };
    out.play = static_cast<moder::SpectralPlay>(juce::jlimit(0, static_cast<int>(moder::SpectralPlay::Count) - 1, juce::roundToInt(v(params::SpPlay))));
    out.speed = v(params::SpSpeed);
    out.loopLength = v(params::SpLoop);
    out.loopFade = v(params::SpLoopFade);
    out.jitter = v(params::SpJitter);
    out.diffuse = v(params::SpDiffuse);
    out.contrast = v(params::SpContrast);
    out.tilt = v(params::SpTilt);
    out.keyTrack = v(params::SpKeyTrack);
    out.root = juce::roundToInt(v(params::SpRoot));
    out.stereo = v(params::SpStereo);
    out.paint = paint_[static_cast<size_t>(slot)].load(std::memory_order_acquire);
    for (int t = 0; t < moder::kNumLensTypes; ++t)
        out.paintParam[static_cast<size_t>(t)] = v(params::SpPaintParam + t);
    for (int l = 0; l < moder::kNumSpectralLenses; ++l) {
        auto f = [&](int field) { return lensValue(slot, l, field); };
        auto& lens = out.lenses[static_cast<size_t>(l)];
        lens.type = static_cast<moder::LensType>(juce::jlimit(0, moder::kNumLensTypes - 1, juce::roundToInt(f(params::LnType))));
        lens.t0 = f(params::LnT0);
        lens.t1 = f(params::LnT1);
        lens.f0 = f(params::LnF0);
        lens.f1 = f(params::LnF1);
        lens.amount = f(params::LnAmount);
        lens.param = f(params::LnParam);
        lens.feather = f(params::LnFeather);
        lens.drift = f(params::LnDrift);
        lens.driftRate = f(params::LnRate);
        lens.macro = juce::roundToInt(f(params::LnMacro));
    }
    return out;
}

moder::SpectralPaint* ModerProcessor::spectralPaint(int slot, bool create) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return nullptr;
    auto& p = paintStore_[static_cast<size_t>(slot)];
    if (p == nullptr && create) {
        p = std::make_unique<moder::SpectralPaint>();
        paint_[static_cast<size_t>(slot)].store(p.get(), std::memory_order_release);
    }
    return p.get();
}

void ModerProcessor::resetSpectral(int slot) {
    if (auto* paint = spectralPaint(slot, false))
        paint->clear(-1);
    for (int f = 0; f < params::kNumSpectralFields; ++f)
        setSpectralValue(slot, f, params::spectralFields[f].def);
    for (int l = 0; l < moder::kNumSpectralLenses; ++l)
        for (int f = 0; f < params::kNumLensFields; ++f)
            setLensValue(slot, l, f, params::lensFields[f].def);
}

void ModerProcessor::clearSpectral() {
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        resetSpectral(s);
}

// The spectral store in the state: a SPECTRAL child with one SLOT per slot that differs from the defaults
// (key, then <field> and lensN_<field> properties for the values that differ).
void ModerProcessor::saveSpectralToState() {
    static const juce::Identifier type{"SPECTRAL"}, slotType{"SLOT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(type), nullptr);
    juce::ValueTree root{type};
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t{slotType};
        for (int f = 0; f < params::kNumSpectralFields; ++f)
            if (const float v = spectralValue(s, f); !juce::approximatelyEqual(v, params::spectralFields[f].def))
                t.setProperty(params::spectralFields[f].name, v, nullptr);
        for (int l = 0; l < moder::kNumSpectralLenses; ++l)
            for (int f = 0; f < params::kNumLensFields; ++f)
                if (const float v = lensValue(s, l, f); !juce::approximatelyEqual(v, params::lensFields[f].def))
                    t.setProperty("lens" + juce::String(l + 1) + "_" + params::lensFields[f].name, v, nullptr);
        if (const auto* paint = spectralPaint(s, false))
            for (int lt = 1; lt < moder::kNumLensTypes; ++lt)
                if ((paint->used.load() >> lt & 1u) != 0) {
                    juce::MemoryBlock cells(static_cast<size_t>(moder::SpectralPaint::kW * moder::SpectralPaint::kH));
                    auto* out = static_cast<std::uint8_t*>(cells.getData());
                    for (int y = 0; y < moder::SpectralPaint::kH; ++y)
                        for (int x = 0; x < moder::SpectralPaint::kW; ++x)
                            out[y * moder::SpectralPaint::kW + x] = paint->cell(lt, x, y);
                    t.setProperty("paint_cells_" + params::lensTypes[lt].toLowerCase(), cells.toBase64Encoding(), nullptr);
                }
        if (t.getNumProperties() == 0)
            continue;
        t.setProperty("key", s, nullptr);
        root.appendChild(t, nullptr);
    }
    apvts_.state.appendChild(root, nullptr);
}

void ModerProcessor::loadSpectralFromState() {
    clearSpectral();
    for (const auto& t : apvts_.state.getChildWithName("SPECTRAL")) {
        const int s = t.getProperty("key", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int f = 0; f < params::kNumSpectralFields; ++f)
            if (const juce::Identifier id{params::spectralFields[f].name}; t.hasProperty(id))
                setSpectralValue(s, f, t.getProperty(id));
        for (int l = 0; l < moder::kNumSpectralLenses; ++l)
            for (int f = 0; f < params::kNumLensFields; ++f)
                if (const juce::Identifier id{"lens" + juce::String(l + 1) + "_" + params::lensFields[f].name}; t.hasProperty(id))
                    setLensValue(s, l, f, t.getProperty(id));
        for (int type = 1; type < moder::kNumLensTypes; ++type) {
            const juce::Identifier id{"paint_cells_" + params::lensTypes[type].toLowerCase()};
            juce::MemoryBlock cells;
            if (!t.hasProperty(id) || !cells.fromBase64Encoding(t.getProperty(id).toString())
                || cells.getSize() != static_cast<size_t>(moder::SpectralPaint::kW * moder::SpectralPaint::kH))
                continue;
            auto* paint = spectralPaint(s, true);
            const auto* in = static_cast<const std::uint8_t*>(cells.getData());
            bool any = false;
            for (size_t i = 0; i < cells.getSize(); ++i) {
                paint->cells[static_cast<size_t>(type)][i].store(in[i], std::memory_order_relaxed);
                any = any || in[i] != 0;
            }
            if (any)
                paint->used.fetch_or(1u << type);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Granular store

float ModerProcessor::granularValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumGranularFields)
        return 0.0f;
    return (*granular_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setGranularValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumGranularFields)
        return;
    const auto& f = params::granularFields[field];
    (*granular_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, value), std::memory_order_relaxed);
}

moder::GranularSettings ModerProcessor::granularSettings(int slot) const {
    moder::GranularSettings out;
    auto v = [&](int f) { return granularValue(slot, f); };
    auto choice = [&](int f, int count) { return juce::jlimit(0, count - 1, juce::roundToInt(v(f))); };
    out.scan = static_cast<moder::GrainScan>(choice(params::GrScan, static_cast<int>(moder::GrainScan::Count)));
    out.speed = v(params::GrSpeed);
    out.loopLength = v(params::GrLoop);
    out.startRand = v(params::GrStartRand);
    out.seamFade = v(params::GrXFade);
    out.sizeMs = v(params::GrSize);
    out.sizeSync = v(params::GrSizeSync) > 0.5f;
    out.sizeSixteenths = v(params::GrSizeDiv);
    out.emit = static_cast<moder::GrainEmit>(choice(params::GrEmit, static_cast<int>(moder::GrainEmit::Count)));
    out.density = v(params::GrDensity);
    out.rateSixteenths = v(params::GrRateDiv);
    out.jitter = v(params::GrJitter);
    out.maxGrains = juce::roundToInt(v(params::GrMaxGrains));
    out.spray = v(params::GrSpray);
    out.pitchRand = v(params::GrPitchRand);
    out.quant = static_cast<moder::GrainQuant>(choice(params::GrQuant, static_cast<int>(moder::GrainQuant::Count)));
    out.panRand = v(params::GrPanRand);
    out.levelRand = v(params::GrLevelRand);
    out.sizeRand = v(params::GrSizeRand);
    out.reverse = v(params::GrReverse);
    out.window = static_cast<moder::GrainWindow>(choice(params::GrWindow, static_cast<int>(moder::GrainWindow::Count)));
    out.skew = v(params::GrSkew);
    out.glide = v(params::GrGlide);
    out.pitch = v(params::GrPitch);
    out.keyTrack = v(params::GrKeyTrack);
    out.root = juce::roundToInt(v(params::GrRoot)); // (bpm: set by the audio thread when it copies these)
    return out;
}

void ModerProcessor::resetGranular(int slot) {
    for (int f = 0; f < params::kNumGranularFields; ++f)
        setGranularValue(slot, f, params::granularFields[f].def);
}

void ModerProcessor::clearGranular() {
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        resetGranular(s);
}

// The granular store in the state: a GRANULAR child with one SLOT per slot that differs from the defaults (key, then
// the <field> properties that differ).
void ModerProcessor::saveGranularToState() {
    static const juce::Identifier type{"GRANULAR"}, slotType{"SLOT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(type), nullptr);
    juce::ValueTree root{type};
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t{slotType};
        for (int f = 0; f < params::kNumGranularFields; ++f)
            if (const float v = granularValue(s, f); !juce::approximatelyEqual(v, params::granularFields[f].def))
                t.setProperty(params::granularFields[f].name, v, nullptr);
        if (t.getNumProperties() == 0)
            continue;
        t.setProperty("key", s, nullptr);
        root.appendChild(t, nullptr);
    }
    apvts_.state.appendChild(root, nullptr);
}

void ModerProcessor::loadGranularFromState() {
    clearGranular();
    for (const auto& t : apvts_.state.getChildWithName("GRANULAR")) {
        const int s = t.getProperty("key", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int f = 0; f < params::kNumGranularFields; ++f)
            if (const juce::Identifier id{params::granularFields[f].name}; t.hasProperty(id))
                setGranularValue(s, f, t.getProperty(id));
    }
}

// ---------------------------------------------------------------------------------------------
// VCO64 table store

float ModerProcessor::vco64TableValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumVco64TableFields)
        return 0.0f;
    return (*vco64Table_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setVco64TableValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumVco64TableFields)
        return;
    const auto& f = params::vco64TableFields[field];
    const float v = field == params::VtSpeed ? value : std::round(value); // (every field but the speed is a step)
    (*vco64Table_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, v), std::memory_order_relaxed);
}

void ModerProcessor::readVco64Table(int slot, moder::Vco64Settings& into) const {
    auto v = [&](int f) { return vco64TableValue(slot, f); };
    auto i = [&](int f) { return juce::roundToInt(v(f)); };
    into.tableOn = v(params::VtOn) > 0.5f;
    into.tableMode = juce::jlimit(0, 2, i(params::VtMode));
    into.tableSpeed = v(params::VtSpeed);
    into.tableLength = juce::jlimit(2, moder::kVco64TableRows, i(params::VtLength));
    for (int r = 0; r < moder::kVco64TableRows; ++r) {
        auto& row = into.rows[static_cast<size_t>(r)];
        const int base = params::VtRows + 3 * r;
        row.semis = i(base + params::VtSemis);
        row.wave = params::vco64TableWaveBits[juce::jlimit(0, 7, i(base + params::VtWave))];
        row.pw = i(base + params::VtPw);
    }
}

void ModerProcessor::resetVco64Table(int slot) {
    for (int f = 0; f < params::kNumVco64TableFields; ++f)
        setVco64TableValue(slot, f, params::vco64TableFields[f].def);
}

void ModerProcessor::clearVco64Tables() {
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        resetVco64Table(s);
}

// As the granular store: a VCO64TABLE child with one SLOT per slot that differs from the defaults.
void ModerProcessor::saveVco64TablesToState() {
    static const juce::Identifier type{"VCO64TABLE"}, slotType{"SLOT"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(type), nullptr);
    juce::ValueTree root{type};
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t{slotType};
        for (int f = 0; f < params::kNumVco64TableFields; ++f)
            if (const float v = vco64TableValue(s, f); !juce::approximatelyEqual(v, params::vco64TableFields[f].def))
                t.setProperty(params::vco64TableFields[f].name, v, nullptr);
        if (t.getNumProperties() == 0)
            continue;
        t.setProperty("key", s, nullptr);
        root.appendChild(t, nullptr);
    }
    apvts_.state.appendChild(root, nullptr);
}

void ModerProcessor::loadVco64TablesFromState() {
    clearVco64Tables();
    for (const auto& t : apvts_.state.getChildWithName("VCO64TABLE")) {
        const int s = t.getProperty("key", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int f = 0; f < params::kNumVco64TableFields; ++f)
            if (const juce::Identifier id{params::vco64TableFields[f].name}; t.hasProperty(id))
                setVco64TableValue(s, f, t.getProperty(id));
    }
}

// ---------------------------------------------------------------------------------------------
// WaveChain store

float ModerProcessor::chainValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumChainFields)
        return 0.0f;
    return (*chain_)[static_cast<size_t>(slot)].v[static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setChainValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumChainFields)
        return;
    const auto& f = params::chainFields[field];
    (*chain_)[static_cast<size_t>(slot)].v[static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, value), std::memory_order_relaxed);
}

float ModerProcessor::stepValue(int slot, int step, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || step < 0 || step >= moder::kMaxWaveChainSteps || field < 0 || field >= params::kNumStepFields)
        return 0.0f;
    return (*chain_)[static_cast<size_t>(slot)].step[static_cast<size_t>(step)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setStepValue(int slot, int step, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || step < 0 || step >= moder::kMaxWaveChainSteps || field < 0 || field >= params::kNumStepFields)
        return;
    const auto& f = params::stepFields[field];
    (*chain_)[static_cast<size_t>(slot)].step[static_cast<size_t>(step)][static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, value),
                                                                                                      std::memory_order_relaxed);
}

moder::WaveChainSettings ModerProcessor::waveChainSettings(int slot) const {
    moder::WaveChainSettings out;
    auto v = [&](int f) { return chainValue(slot, f); };
    out.numSteps = juce::jlimit(1, moder::kMaxWaveChainSteps, juce::roundToInt(v(params::ChSteps)));
    out.play = static_cast<moder::WaveChainPlay>(juce::jlimit(0, static_cast<int>(moder::WaveChainPlay::Count) - 1, juce::roundToInt(v(params::ChPlay))));
    out.loopStart = juce::roundToInt(v(params::ChLoopStart));
    out.loopEnd = juce::roundToInt(v(params::ChLoopEnd));
    out.sync = v(params::ChSync) > 0.5f;
    out.rate = v(params::ChRate);
    for (int k = 0; k < out.numSteps; ++k) {
        auto f = [&](int field) { return stepValue(slot, k, field); };
        auto& st = out.steps[static_cast<size_t>(k)];
        st.source = juce::roundToInt(f(params::StSource));
        st.seconds = f(params::StSeconds);
        st.sixteenths = f(params::StSixteenths);
        st.fade = f(params::StFade);
        st.level = f(params::StLevel);
        st.pan = f(params::StPan);
        st.semitones = juce::roundToInt(f(params::StSemis));
        st.cents = f(params::StCents);
        st.keyTrack = f(params::StKeyTrack) > 0.5f;
        st.fixedKey = juce::roundToInt(f(params::StKey));
        st.start = f(params::StStart);
    }
    return out;
}

juce::StringArray ModerProcessor::waveChainSources(int slot) const {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return {};
    return (*chain_)[static_cast<size_t>(slot)].sources;
}

int ModerProcessor::addWaveChainSource(int slot, const juce::File& file) {
    if (slot < 0 || slot >= params::kNumSlotKeys || file == juce::File{})
        return -1;
    auto& c = (*chain_)[static_cast<size_t>(slot)];
    const auto stored = storedPath(file);
    if (const int existing = c.sources.indexOf(stored); existing >= 0)
        return existing; // one entry per file: steps share it
    if (c.sources.size() >= moder::kMaxWaveChainSources)
        return -1;
    c.sources.add(stored);
    requestWaveChainSources(slot);
    return c.sources.size() - 1;
}

void ModerProcessor::replaceWaveChainSource(int slot, int index, const juce::File& file) {
    if (slot < 0 || slot >= params::kNumSlotKeys || file == juce::File{})
        return;
    auto& c = (*chain_)[static_cast<size_t>(slot)];
    if (index < 0 || index >= c.sources.size())
        return;
    c.sources.set(index, storedPath(file));
    requestWaveChainSources(slot);
}

void ModerProcessor::removeWaveChainSource(int slot, int index) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    auto& c = (*chain_)[static_cast<size_t>(slot)];
    if (index < 0 || index >= c.sources.size())
        return;
    c.sources.remove(index);
    for (int k = 0; k < moder::kMaxWaveChainSteps; ++k) {
        const int src = juce::roundToInt(stepValue(slot, k, params::StSource));
        if (src == index)
            setStepValue(slot, k, params::StSource, -1.0f);
        else if (src > index)
            setStepValue(slot, k, params::StSource, static_cast<float>(src - 1));
    }
    requestWaveChainSources(slot);
}

void ModerProcessor::copyStep(int slot, int from, int to) {
    for (int f = 0; f < params::kNumStepFields; ++f)
        setStepValue(slot, to, f, stepValue(slot, from, f));
}

void ModerProcessor::insertWaveChainStep(int slot, int at) {
    const int n = juce::roundToInt(chainValue(slot, params::ChSteps));
    if (n >= moder::kMaxWaveChainSteps)
        return;
    at = juce::jlimit(0, n, at);
    for (int k = n; k > at; --k)
        copyStep(slot, k - 1, k);
    if (at > 0)
        copyStep(slot, at - 1, at); // a copy of the step before it
    setChainValue(slot, params::ChSteps, static_cast<float>(n + 1));
    // The loop range keeps covering the same steps
    const int ls = juce::roundToInt(chainValue(slot, params::ChLoopStart)), le = juce::roundToInt(chainValue(slot, params::ChLoopEnd));
    if (ls >= at && at > 0)
        setChainValue(slot, params::ChLoopStart, static_cast<float>(ls + 1));
    if (le >= at - 1)
        setChainValue(slot, params::ChLoopEnd, static_cast<float>(le + 1));
}

void ModerProcessor::removeWaveChainStep(int slot, int at) {
    const int n = juce::roundToInt(chainValue(slot, params::ChSteps));
    if (n <= 1 || at < 0 || at >= n)
        return;
    for (int k = at; k < n - 1; ++k)
        copyStep(slot, k + 1, k);
    for (int f = 0; f < params::kNumStepFields; ++f)
        setStepValue(slot, n - 1, f, params::stepFields[f].def);
    setChainValue(slot, params::ChSteps, static_cast<float>(n - 1));
    const int ls = juce::roundToInt(chainValue(slot, params::ChLoopStart)), le = juce::roundToInt(chainValue(slot, params::ChLoopEnd));
    if (ls > at)
        setChainValue(slot, params::ChLoopStart, static_cast<float>(ls - 1));
    if (le >= at && le > 0)
        setChainValue(slot, params::ChLoopEnd, static_cast<float>(le - 1));
}

void ModerProcessor::moveWaveChainStep(int slot, int from, int to) {
    const int n = juce::roundToInt(chainValue(slot, params::ChSteps));
    if (from < 0 || from >= n || to < 0 || to >= n || from == to)
        return;
    std::array<float, params::kNumStepFields> held{};
    for (int f = 0; f < params::kNumStepFields; ++f)
        held[static_cast<size_t>(f)] = stepValue(slot, from, f);
    const int dir = to > from ? 1 : -1;
    for (int k = from; k != to; k += dir)
        copyStep(slot, k + dir, k);
    for (int f = 0; f < params::kNumStepFields; ++f)
        setStepValue(slot, to, f, held[static_cast<size_t>(f)]);
}

void ModerProcessor::resetWaveChain(int slot) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    for (int f = 0; f < params::kNumChainFields; ++f)
        setChainValue(slot, f, params::chainFields[f].def);
    for (int k = 0; k < moder::kMaxWaveChainSteps; ++k)
        for (int f = 0; f < params::kNumStepFields; ++f)
            setStepValue(slot, k, f, params::stepFields[f].def);
    (*chain_)[static_cast<size_t>(slot)].sources.clear();
    requestWaveChainSources(slot); // the loader drops what the slot played
}

void ModerProcessor::clearWaveChain() {
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        resetWaveChain(s);
}

void ModerProcessor::requestWaveChainSources(int slot) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    std::vector<std::optional<moder::SampleMap>> maps;
    std::vector<std::string> tables, names;
    for (const auto& stored : (*chain_)[static_cast<size_t>(slot)].sources) {
        const auto file = resolveStoredPath(stored);
        names.push_back(file.getFileNameWithoutExtension().toStdString());
        if (isWaveChainOscillator(file)) {
            tables.push_back(file.getFullPathName().toStdString());
            maps.emplace_back(); // (unused: the table plays)
            continue;
        }
        tables.emplace_back();
        if (file.hasFileExtension("sfz")) {
            maps.push_back(moder::readSfz(file.getFullPathName().toStdString()));
            continue;
        }
        moder::SampleMap map; // a plain sample: one zone over every key, rooted at C4
        map.name = names.back();
        moder::MapSample sample;
        sample.path = file.getFullPathName().toStdString();
        map.samples.push_back(sample);
        map.zones.push_back(moder::MapZone{});
        maps.push_back(std::move(map));
    }
    sources_.requestWaveChain(slot, std::move(maps), std::move(tables), std::move(names));
}

void ModerProcessor::auditionWaveChainStep(int slot, int step) {
    auditionSlot_.store(slot, std::memory_order_relaxed);
    auditionStep_.store(step, std::memory_order_relaxed);
    auditionGen_.fetch_add(1, std::memory_order_release);
}

void ModerProcessor::renderAudition(int numSamples) {
    auto& a = *audition_;
    if (const auto gen = auditionGen_.load(std::memory_order_acquire); gen != a.seen) {
        a.seen = gen;
        a.slot = auditionSlot_.load(std::memory_order_relaxed);
        const int k = auditionStep_.load(std::memory_order_relaxed);
        a.active = false;
        if (a.slot >= 0 && a.slot < SourceManager::kNumSlots && k >= 0 && k < moder::kMaxWaveChainSteps) {
            const auto full = waveChainSettings(a.slot);
            a.set = full;
            a.set.steps[0] = full.steps[static_cast<size_t>(k)];
            a.set.steps[0].fade = 0.0f;
            a.set.numSteps = 1;
            a.set.play = moder::WaveChainPlay::Once;
            a.set.loopStart = a.set.loopEnd = 0;
            a.set.bpm = synthParams_.bpm;
            a.voice.noteOn(); // (what still sounds from the last audition fades out under the new one)
            a.elapsed = 0.0;
            a.gain = 1.0f;
            // An oscillator would ring on: it lasts the step; a sample plays out (capped)
            const auto* chain = sources_.getWaveChain(a.slot);
            const int src = a.set.steps[0].source;
            const bool osc = chain != nullptr && chain->table(src) != nullptr;
            a.limit = osc ? std::max(0.15, full.stepSeconds(k)) : 8.0;
            a.active = src >= 0;
        }
    }
    if (!a.active)
        return;
    const auto* chain = sources_.getWaveChain(a.slot);
    if (chain == nullptr) {
        a.active = false;
        return;
    }
    if (static_cast<int>(a.left.size()) < numSamples) {
        a.left.resize(static_cast<size_t>(numSamples)); // (only if the host breaks its block size)
        a.right.resize(static_cast<size_t>(numSamples));
    }
    std::fill_n(a.left.begin(), numSamples, 0.0f);
    std::fill_n(a.right.begin(), numSamples, 0.0f);
    moder::WaveChainChunk c;
    c.playedNote = 60.0;
    c.sampleRate = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
    c.levelStart = c.levelEnd = 0.7f;
    a.voice.render(*chain, a.set, c, a.left.data(), a.right.data(), nullptr, numSamples);
    const double block = numSamples / c.sampleRate;
    // Past the limit: a 10 ms fade out (whatever the block size), then stop
    if (a.elapsed + block >= a.limit) {
        const float step = static_cast<float>(1.0 / (0.010 * c.sampleRate));
        const int from = std::clamp(static_cast<int>((a.limit - a.elapsed) * c.sampleRate), 0, numSamples);
        for (int i = from; i < numSamples; ++i) {
            a.gain = std::max(0.0f, a.gain - step);
            a.left[static_cast<size_t>(i)] *= a.gain;
            a.right[static_cast<size_t>(i)] *= a.gain;
        }
        if (a.gain <= 0.0f)
            a.active = false;
    }
    a.elapsed += block;
    mainBuffer_.addFrom(0, 0, a.left.data(), numSamples);
    mainBuffer_.addFrom(1, 0, a.right.data(), numSamples);
    if (a.voice.idle())
        a.active = false;
}

bool ModerProcessor::isWaveChainOscillator(const juce::File& file) {
    // Wavetables and single cycles play as oscillators: a folder (one frame per file), or a .wav under Wavetables
    return file.isDirectory() || (file.hasFileExtension("wav") && file.isAChildOf(wavetableRoot()));
}

// The chain store in the state: a WAVECHAIN child with one SLOT per slot that differs from the defaults (key, the
// <field> and s<step>_<field> properties that differ, a SOURCE child per source with its stored path).
void ModerProcessor::saveWaveChainToState() {
    static const juce::Identifier type{"WAVECHAIN"}, slotType{"SLOT"}, sourceType{"SOURCE"}, pathId{"path"};
    apvts_.state.removeChild(apvts_.state.getChildWithName(type), nullptr);
    juce::ValueTree root{type};
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t{slotType};
        for (int f = 0; f < params::kNumChainFields; ++f)
            if (const float v = chainValue(s, f); !juce::approximatelyEqual(v, params::chainFields[f].def))
                t.setProperty(params::chainFields[f].name, v, nullptr);
        for (int k = 0; k < moder::kMaxWaveChainSteps; ++k)
            for (int f = 0; f < params::kNumStepFields; ++f)
                if (const float v = stepValue(s, k, f); !juce::approximatelyEqual(v, params::stepFields[f].def))
                    t.setProperty("s" + juce::String(k + 1) + "_" + params::stepFields[f].name, v, nullptr);
        for (const auto& path : (*chain_)[static_cast<size_t>(s)].sources) {
            juce::ValueTree src{sourceType};
            src.setProperty(pathId, path, nullptr);
            t.appendChild(src, nullptr);
        }
        if (t.getNumProperties() == 0 && t.getNumChildren() == 0)
            continue;
        t.setProperty("key", s, nullptr);
        root.appendChild(t, nullptr);
    }
    apvts_.state.appendChild(root, nullptr);
}

void ModerProcessor::loadWaveChainFromState() {
    clearWaveChain();
    for (const auto& t : apvts_.state.getChildWithName("WAVECHAIN")) {
        const int s = t.getProperty("key", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int f = 0; f < params::kNumChainFields; ++f)
            if (const juce::Identifier id{params::chainFields[f].name}; t.hasProperty(id))
                setChainValue(s, f, t.getProperty(id));
        for (int k = 0; k < moder::kMaxWaveChainSteps; ++k)
            for (int f = 0; f < params::kNumStepFields; ++f)
                if (const juce::Identifier id{"s" + juce::String(k + 1) + "_" + params::stepFields[f].name}; t.hasProperty(id))
                    setStepValue(s, k, f, t.getProperty(id));
        for (const auto& src : t)
            if (src.hasType("SOURCE") && (*chain_)[static_cast<size_t>(s)].sources.size() < moder::kMaxWaveChainSources)
                (*chain_)[static_cast<size_t>(s)].sources.add(src.getProperty("path").toString());
    }
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        requestWaveChainSources(s);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new ModerProcessor();
}

// ---------------------------------------------------------------------------------------------
// Phase distortion store

float ModerProcessor::pdValue(int slot, int field) const {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumPdFields)
        return 0.0f;
    return (*pd_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].load(std::memory_order_relaxed);
}

void ModerProcessor::setPdValue(int slot, int field, float value) {
    if (slot < 0 || slot >= params::kNumSlotKeys || field < 0 || field >= params::kNumPdFields)
        return;
    const auto& f = params::pdFields[field];
    (*pd_)[static_cast<size_t>(slot)][static_cast<size_t>(field)].store(juce::jlimit(f.min, f.max, std::round(value)), std::memory_order_relaxed);
}

moder::PdSettings ModerProcessor::pdSettings(int slot) const {
    moder::PdSettings s;
    auto i = [&](int f) { return juce::roundToInt(pdValue(slot, f)); };
    s.lineMode = juce::jlimit(0, moder::kNumPdLineModes - 1, i(params::PdLine));
    s.ring = i(params::PdRing) != 0;
    s.noise = i(params::PdNoise) != 0;
    s.octave = i(params::PdOctave);
    s.detuneDown = i(params::PdDetDown) != 0;
    s.detuneOctave = i(params::PdDetOct);
    s.detuneNote = i(params::PdDetNote);
    s.detuneFine = i(params::PdDetFine);
    s.vibWave = i(params::PdVibWave);
    s.vibDelay = i(params::PdVibDelay);
    s.vibRate = i(params::PdVibRate);
    s.vibDepth = i(params::PdVibDepth);
    for (int l = 0; l < 2; ++l) {
        auto& line = s.lines[static_cast<size_t>(l)];
        line.wave1 = i(params::pdLineField(l, params::PdWave1));
        line.wave2 = i(params::pdLineField(l, params::PdWave2));
        line.dcwKeyFollow = i(params::pdLineField(l, params::PdDcwKf));
        line.dcaKeyFollow = i(params::pdLineField(l, params::PdDcaKf));
        moder::PdEnvelope* envs[3] = {&line.dco, &line.dcw, &line.dca};
        for (int e = 0; e < 3; ++e) {
            auto& env = *envs[e];
            env.sustain = i(params::pdEnvField(l, e, params::PdSus));
            env.end = i(params::pdEnvField(l, e, params::PdEnd));
            for (int k = 0; k < moder::kPdSteps; ++k) {
                env.rate[static_cast<size_t>(k)] = static_cast<std::uint8_t>(i(params::pdEnvField(l, e, params::PdRate + k)));
                env.level[static_cast<size_t>(k)] = static_cast<std::uint8_t>(i(params::pdEnvField(l, e, params::PdLevel + k)));
            }
        }
    }
    return s;
}

void ModerProcessor::setPdSettings(int slot, const moder::PdSettings& s) {
    auto set = [&](int f, int v) { setPdValue(slot, f, static_cast<float>(v)); };
    set(params::PdLine, s.lineMode);
    set(params::PdRing, s.ring ? 1 : 0);
    set(params::PdNoise, s.noise ? 1 : 0);
    set(params::PdOctave, s.octave);
    set(params::PdDetDown, s.detuneDown ? 1 : 0);
    set(params::PdDetOct, s.detuneOctave);
    set(params::PdDetNote, s.detuneNote);
    set(params::PdDetFine, s.detuneFine);
    set(params::PdVibWave, s.vibWave);
    set(params::PdVibDelay, s.vibDelay);
    set(params::PdVibRate, s.vibRate);
    set(params::PdVibDepth, s.vibDepth);
    for (int l = 0; l < 2; ++l) {
        const auto& line = s.lines[static_cast<size_t>(l)];
        set(params::pdLineField(l, params::PdWave1), line.wave1);
        set(params::pdLineField(l, params::PdWave2), line.wave2);
        set(params::pdLineField(l, params::PdDcwKf), line.dcwKeyFollow);
        set(params::pdLineField(l, params::PdDcaKf), line.dcaKeyFollow);
        const moder::PdEnvelope* envs[3] = {&line.dco, &line.dcw, &line.dca};
        for (int e = 0; e < 3; ++e) {
            const auto& env = *envs[e];
            set(params::pdEnvField(l, e, params::PdSus), env.sustain);
            set(params::pdEnvField(l, e, params::PdEnd), env.end);
            for (int k = 0; k < moder::kPdSteps; ++k) {
                set(params::pdEnvField(l, e, params::PdRate + k), env.rate[static_cast<size_t>(k)]);
                set(params::pdEnvField(l, e, params::PdLevel + k), env.level[static_cast<size_t>(k)]);
            }
        }
    }
}

void ModerProcessor::resetPd(int slot) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    for (int f = 0; f < params::kNumPdFields; ++f)
        setPdValue(slot, f, params::pdFields[f].def);
    pdNames_[static_cast<size_t>(slot)] = {};
}

void ModerProcessor::loadPdVoice(int slot, const moder::PdSettings& voice, const juce::String& name, bool fitAmpEnvelope) {
    if (slot < 0 || slot >= params::kNumSlotKeys)
        return;
    setPdSettings(slot, voice);
    pdNames_[static_cast<size_t>(slot)] = name;
    if (!fitAmpEnvelope)
        return;
    const int env = juce::roundToInt(apvts_.getRawParameterValue(params::oscAmpEnvId(params::keyOsc(slot)))->load());
    if (env < 0 || env >= params::kAmpEnvNone)
        return;
    // The longest DCA release of the sounding lines: from the sustain level down through the steps after it
    const int mode = juce::jlimit(0, moder::kNumPdLineModes - 1, voice.lineMode);
    double release = 0.05;
    for (int l = 0; l < 2; ++l) {
        if ((mode == moder::kPdLine1 || mode == moder::kPdLine11) && l == 1)
            continue;
        if (mode == moder::kPdLine2 && l == 0)
            continue;
        const auto& e = voice.lines[static_cast<size_t>(l)].dca;
        const int end = juce::jlimit(0, moder::kPdSteps - 1, e.end);
        const int from = e.sustain >= 0 && e.sustain < end ? e.sustain : end;
        double level = e.level[static_cast<size_t>(juce::jmax(0, from))], t = 0.0;
        for (int k = e.sustain >= 0 && e.sustain < end ? from + 1 : end; k <= end; ++k) {
            const double target = e.level[static_cast<size_t>(k)];
            t += std::abs(target - level) / moder::pd::segmentPerSecond(e.rate[static_cast<size_t>(k)]);
            level = target;
        }
        release = std::max(release, t);
    }
    const int e = env + 1;
    setParam(apvts_, params::envId(e, "attack"), 0.0f);
    setParam(apvts_, params::envId(e, "hold"), 0.0f);
    setParam(apvts_, params::envId(e, "sustain"), 1.0f);
    setParam(apvts_, params::envId(e, "release"), static_cast<float>(std::min(10000.0, release * 1000.0 * 1.1)));
}

void ModerProcessor::clearPd() {
    for (int s = 0; s < params::kNumSlotKeys; ++s)
        resetPd(s);
}

// As the VCO64 table store: a PHASEDIST child with one SLOT per slot that differs from the defaults (or has a name).
void ModerProcessor::savePdToState() {
    static const juce::Identifier type{"PHASEDIST"}, slotType{"SLOT"};
    auto state = apvts_.state;
    state.removeChild(state.getChildWithName(type), nullptr);
    juce::ValueTree tree(type);
    for (int s = 0; s < params::kNumSlotKeys; ++s) {
        juce::ValueTree t(slotType);
        for (int f = 0; f < params::kNumPdFields; ++f)
            if (const float v = pdValue(s, f); !juce::approximatelyEqual(v, params::pdFields[f].def))
                t.setProperty(params::pdFields[f].name, v, nullptr);
        if (pdNames_[static_cast<size_t>(s)].isNotEmpty())
            t.setProperty("voice_name", pdNames_[static_cast<size_t>(s)], nullptr);
        if (t.getNumProperties() > 0) {
            t.setProperty("slot", s, nullptr);
            tree.appendChild(t, nullptr);
        }
    }
    state.appendChild(tree, nullptr);
}

void ModerProcessor::loadPdFromState() {
    clearPd();
    for (const auto& t : apvts_.state.getChildWithName("PHASEDIST")) {
        const int s = t.getProperty("slot", -1);
        if (s < 0 || s >= params::kNumSlotKeys)
            continue;
        for (int f = 0; f < params::kNumPdFields; ++f)
            if (const juce::Identifier id{params::pdFields[f].name}; t.hasProperty(id))
                setPdValue(s, f, t.getProperty(id));
        pdNames_[static_cast<size_t>(s)] = t.getProperty("voice_name").toString();
    }
}
