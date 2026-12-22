#include "PluginProcessor.h"

#include "Parameters.h"
#include "PluginEditor.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>

namespace {

constexpr int kOsc = 1;
constexpr const char* kPresetPrefix = "@presets/";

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

ModerProcessor::ModerProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts_(*this, nullptr, "MODER", createLayout()) {
    auto raw = [this](const juce::String& id) { return apvts_.getRawParameterValue(id); };

    octave_ = raw(params::oscId(kOsc, "octave"));
    semitones_ = raw(params::oscId(kOsc, "semi"));
    fine_ = raw(params::oscId(kOsc, "fine"));
    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
        auto& p = slots_[static_cast<size_t>(s)];
        p.type = raw(params::slotId(kOsc, s, "type"));
        p.shape = raw(params::slotId(kOsc, s, "shape"));
        p.index = raw(params::slotId(kOsc, s, "index"));
        p.level = raw(params::slotId(kOsc, s, "level"));
        p.model = raw(params::slotId(kOsc, s, "model"));
        p.pan = raw(params::slotId(kOsc, s, "pan"));
        p.octave = raw(params::slotId(kOsc, s, "octave"));
        p.semitones = raw(params::slotId(kOsc, s, "semitones"));
        p.phase = raw(params::slotId(kOsc, s, "phase"));
        p.width = raw(params::slotId(kOsc, s, "width"));
        p.unison = raw(params::slotId(kOsc, s, "unison"));
        p.detune = raw(params::slotId(kOsc, s, "detune"));
        p.blend = raw(params::slotId(kOsc, s, "blend"));
        p.spread = raw(params::slotId(kOsc, s, "spread"));
        p.stackOn = raw(params::slotId(kOsc, s, "stack_on"));
        p.stack = raw(params::slotId(kOsc, s, "stack"));
        p.stackInterval = raw(params::slotId(kOsc, s, "stack_interval"));
        p.stackDirection = raw(params::slotId(kOsc, s, "stack_direction"));
        p.stackAssign = raw(params::slotId(kOsc, s, "stack_assign"));
        p.detuneCurve = raw(params::slotId(kOsc, s, "detune_curve"));
        p.phaseRand = raw(params::slotId(kOsc, s, "unison_phase"));
        for (int w = 0; w < moder::kNumWarpStages; ++w) {
            p.warpMode[static_cast<size_t>(w)] = raw(params::warpModeId(kOsc, s, w));
            p.warpAmount[static_cast<size_t>(w)] = raw(params::warpAmountId(kOsc, s, w));
            p.warpSecond[static_cast<size_t>(w)] = raw(params::warpSecondId(kOsc, s, w));
            p.warpSource[static_cast<size_t>(w)] = raw(params::warpSourceId(kOsc, s, w));
        }
        p.oversample = raw(params::slotId(kOsc, s, "oversample"));
        p.noiseType = raw(params::slotId(kOsc, s, "noise_type"));
        p.noiseTone = raw(params::slotId(kOsc, s, "noise_tone"));
        p.noiseKeyTrack = raw(params::slotId(kOsc, s, "noise_keytrack"));
    }

    warpPoller_.startTimerHz(30);

    attack_ = raw(params::envId(1, "attack"));
    hold_ = raw(params::envId(1, "hold"));
    decay_ = raw(params::envId(1, "decay"));
    sustain_ = raw(params::envId(1, "sustain"));
    release_ = raw(params::envId(1, "release"));
    attackCurve_ = raw(params::envId(1, "attack_curve"));
    decayCurve_ = raw(params::envId(1, "decay_curve"));
    releaseCurve_ = raw(params::envId(1, "release_curve"));
    masterDb_ = raw(params::masterLevel);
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

    // Oscillator 1
    const String osc = "Osc " + String(kOsc) + " ";
    layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::oscId(kOsc, "octave"), 1}, osc + "Octave", -4, 4, 0, signedInts));
    layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::oscId(kOsc, "semi"), 1}, osc + "Step", -12, 12, 0, signedInts));
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::oscId(kOsc, "fine"), 1}, osc + "Fine",
                                                     NormalisableRange<float>{-100.0f, 100.0f, 0.1f}, 0.0f,
                                                     Attr().withStringFromValueFunction([](float v, int) {
                                                         return (v > 0.04f ? "+" : "") + String(v, 1) + " ct";
                                                     })));

    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
        const String slot = osc + "Slot " + String(s + 1) + " ";
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "type"), 1}, slot + "Type",
                                                          params::generatorTypes,
                                                          s == 0 ? params::TypeBasic : params::TypeOff));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "shape"), 1}, slot + "Shape",
                                                          params::basicShapes, 1));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "index"), 1}, slot + "Index",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "level"), 1}, slot + "Level",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "model"), 1}, slot + "Model",
                                                          params::analogModels, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "pan"), 1}, slot + "Pan",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) { return panText(v); })
                                                             .withValueFromStringFunction([](const String& t) {
                                                                 const auto u = t.trim().toUpperCase();
                                                                 const float amount = u.retainCharacters("0123456789.").getFloatValue() / 100.0f;
                                                                 return u.startsWith("L") ? -amount : u.startsWith("R") ? amount : t.getFloatValue() / 100.0f;
                                                             })));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "octave"), 1}, slot + "Octave",
                                                       moder::kMinSlotOctave, moder::kMaxSlotOctave, 0, signedInts));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "semitones"), 1}, slot + "Semitones",
                                                       0, moder::kNumSlotSemitones - 1, 0, signedInts));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "phase"), 1}, slot + "Phase",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(roundToInt(v * 360.0f)) + String::fromUTF8("\xc2\xb0");
                                                         }).withValueFromStringFunction([](const String& t) {
                                                             return t.getFloatValue() / 360.0f;
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "width"), 1}, slot + "Pulse Width",
                                                         NormalisableRange<float>{0.01f, 0.99f}, 0.5f, percent));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "unison"), 1}, slot + "Unison",
                                                       1, moder::kMaxUnison, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return v == 1 ? String("Off") : String(v) + " voices";
                                                       })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "detune"), 1}, slot + "Unison Detune",
                                                         NormalisableRange<float>{0.0f, 100.0f, 0.0f, 0.5f}, 20.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             return String(v, 1) + " ct";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "blend"), 1}, slot + "Unison Blend",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.8f, percent));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "spread"), 1}, slot + "Unison Spread",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        layout.add(std::make_unique<AudioParameterBool>(ParameterID{params::slotId(kOsc, s, "stack_on"), 1}, slot + "Stack On", false));
        layout.add(std::make_unique<AudioParameterInt>(ParameterID{params::slotId(kOsc, s, "stack"), 1}, slot + "Stack Pitches",
                                                       1, moder::kMaxStack, 1,
                                                       AudioParameterIntAttributes().withStringFromValueFunction([](int v, int) {
                                                           return "+" + String(v);
                                                       })));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "stack_interval"), 1},
                                                          slot + "Unison Stack Interval", params::stackIntervals, 0));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "stack_direction"), 1},
                                                          slot + "Unison Stack Direction", params::stackDirections, 0));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "stack_assign"), 1},
                                                          slot + "Unison Stack Assign", params::stackAssigns, 0));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "detune_curve"), 1},
                                                          slot + "Unison Detune Curve", params::detuneCurves, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "unison_phase"), 1},
                                                         slot + "Unison Phase Random", NormalisableRange<float>{0.0f, 1.0f}, 1.0f, percent));
        for (int w = 0; w < moder::kNumWarpStages; ++w) {
            layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::warpModeId(kOsc, s, w), 1},
                                                              slot + "Warp " + String(w + 1) + " Mode", params::warpModes, 0));
            layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::warpAmountId(kOsc, s, w), 1},
                                                             slot + "Warp " + String(w + 1) + " Amount",
                                                             NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::warpSecondId(kOsc, s, w), 1},
                                                             slot + "Warp " + String(w + 1) + " Second",
                                                             NormalisableRange<float>{0.0f, 1.0f}, 0.5f, percent));
            layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::warpSourceId(kOsc, s, w), 1},
                                                              slot + "Warp " + String(w + 1) + " Source", params::warpSources,
                                                              juce::jmax(0, s - 1)));
        }
        for (int m = 0; m < moder::kNumMoods; ++m)
            layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::moodId(kOsc, s, m), 1},
                                                             slot + "Mood " + params::moodNames[m],
                                                             NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                             Attr().withStringFromValueFunction([](float v, int) {
                                                                 return (v > 0.004f ? "+" : "") + String(roundToInt(v * 100.0f)) + " %";
                                                             })));
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "oversample"), 1},
                                                          slot + "Warp Oversampling", params::oversampleModes,
                                                          params::kDefaultOversample));
        // Noise generator (octave / semitones of the slot are its rate offset, in plain semitone steps)
        layout.add(std::make_unique<AudioParameterChoice>(ParameterID{params::slotId(kOsc, s, "noise_type"), 1}, slot + "Noise Type",
                                                          params::noiseTypes, 0));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "noise_tone"), 1}, slot + "Noise Tone",
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f,
                                                         Attr().withStringFromValueFunction([](float v, int) {
                                                             const int pct = roundToInt(v * 100.0f);
                                                             return pct == 0 ? String("Flat") : (pct < 0 ? "Dark " : "Bright ") + String(std::abs(pct)) + " %";
                                                         })));
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::slotId(kOsc, s, "noise_keytrack"), 1}, slot + "Noise Key Track",
                                                         NormalisableRange<float>{0.0f, 1.0f}, 0.0f, percent));
    }

    // Envelope 1 (amp): times in ms, as in aptum
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, "attack"), 1}, "Env 1 Attack", timeRange(), 4.0f, timeAttr()));
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, "hold"), 1}, "Env 1 Hold", timeRange(), 0.0f, timeAttr()));
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, "decay"), 1}, "Env 1 Decay", timeRange(), 350.0f, timeAttr()));
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, "sustain"), 1}, "Env 1 Sustain",
                                                     NormalisableRange<float>{0.0f, 1.0f}, 0.75f, percent));
    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, "release"), 1}, "Env 1 Release", timeRange(), 280.0f, timeAttr()));
    for (const char* stage : {"attack_curve", "decay_curve", "release_curve"}) {
        const String name = String("Env 1 ") + (stage[0] == 'a' ? "Attack" : stage[0] == 'd' ? "Decay" : "Release") + " Curve";
        layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::envId(1, stage), 1}, name,
                                                         NormalisableRange<float>{-1.0f, 1.0f}, 0.0f, curve));
    }

    layout.add(std::make_unique<AudioParameterFloat>(ParameterID{params::masterLevel, 1}, "Master Level",
                                                     NormalisableRange<float>{-60.0f, 6.0f, 0.01f}, -6.0f,
                                                     Attr().withStringFromValueFunction([](float v, int) {
                                                         return v <= -59.99f ? String("-inf dB") : String(v, 1) + " dB";
                                                     })));
    return layout;
}

void ModerProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    pullParameters();
    synth_.prepare(sampleRate, samplesPerBlock);
}

bool ModerProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
    const auto out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
}

void ModerProcessor::pullParameters() {
    moder::SynthParameters p;

    p.osc1.octave = static_cast<int>(octave_->load());
    p.osc1.semitones = static_cast<int>(semitones_->load());
    p.osc1.fineCents = fine_->load();

    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
        const auto& sp = slots_[static_cast<size_t>(s)];
        auto& slot = p.osc1.slots[static_cast<size_t>(s)];
        slot.index = sp.index->load();
        slot.level = sp.level->load();
        slot.pan = sp.pan->load();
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
        default:
            slot.table = nullptr;
            break;
        }
        if (slot.noise) {
            slot.unison = 1;
            slot.stack = 0;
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

    p.env1.attack = attack_->load() * 0.001f; // ms -> s
    p.env1.hold = hold_->load() * 0.001f;
    p.env1.decay = decay_->load() * 0.001f;
    p.env1.sustain = sustain_->load();
    p.env1.release = release_->load() * 0.001f;
    p.env1.attackCurve = attackCurve_->load();
    p.env1.decayCurve = decayCurve_->load();
    p.env1.releaseCurve = releaseCurve_->load();

    p.gain = juce::Decibels::decibelsToGain(masterDb_->load(), -60.0f);
    synth_.setParameters(p);
}

void ModerProcessor::handleMidi(const juce::MidiMessage& msg) {
    if (msg.isNoteOn())
        synth_.noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
    else if (msg.isNoteOff())
        synth_.noteOff(msg.getNoteNumber());
    else if (msg.isAllNotesOff() || msg.isAllSoundOff())
        synth_.allNotesOff();
}

void ModerProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
    juce::ScopedNoDenormals noDenormals;
    pullParameters(); // grabs the current source pointers; they stay valid until audioBlockFinished() x2

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    auto* const* channels = buffer.getArrayOfWritePointers();

    // Render up to each MIDI event so note timing is sample accurate.
    int pos = 0;
    for (const auto meta : midi) {
        const int eventPos = juce::jlimit(0, numSamples, meta.samplePosition);
        if (eventPos > pos) {
            synth_.render(channels, numChannels, pos, eventPos - pos);
            pos = eventPos;
        }
        handleMidi(meta.getMessage());
    }
    if (pos < numSamples)
        synth_.render(channels, numChannels, pos, numSamples - pos);

    for (int v = 0; v < UiVoices::kVoices; ++v) {
        const auto& voice = synth_.voice(v);
        uiVoices_.envPos[static_cast<size_t>(v)].store(voice.envelopePosition(), std::memory_order_relaxed);
        uiVoices_.age[static_cast<size_t>(v)].store(voice.age(), std::memory_order_relaxed);
    }

    sources_.audioBlockFinished();
}

void ModerProcessor::UiVoices::newest(std::array<float, kVoices>& pos, int count) const {
    std::array<float, kVoices> all{};
    std::array<std::uint64_t, kVoices> ages{};
    for (size_t v = 0; v < all.size(); ++v) {
        all[v] = envPos[v].load(std::memory_order_relaxed);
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
    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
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
    const auto text = apvts_.state.getProperty(params::slotFramesProperty(kOsc, slot)).toString();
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
    const auto legacy = apvts_.state.getProperty(params::slotCycleProperty(kOsc, slot)).toString();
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
    apvts_.state.setProperty(params::slotFramesProperty(kOsc, slot), block.toBase64Encoding(), nullptr);
    apvts_.state.removeProperty(params::slotCycleProperty(kOsc, slot), nullptr);
}

moder::Moods ModerProcessor::customMoods(int slot) const {
    moder::Moods m{};
    for (int i = 0; i < moder::kNumMoods; ++i)
        if (auto* v = apvts_.getRawParameterValue(params::moodId(kOsc, slot, i)))
            m[static_cast<size_t>(i)] = v->load();
    return m;
}

void ModerProcessor::resetCustomMoods(int slot) {
    for (int i = 0; i < moder::kNumMoods; ++i)
        if (auto* p = apvts_.getParameter(params::moodId(kOsc, slot, i)))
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
    if (auto* p = apvts_.getParameter(params::slotId(kOsc, slot, "type")))
        p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(params::TypeCustom)));
}

void ModerProcessor::updateCustomBakes() {
    for (int s = 0; s < moder::kNumGeneratorSlots; ++s) {
        auto& c = custom_[static_cast<size_t>(s)];
        if (static_cast<int>(slots_[static_cast<size_t>(s)].type->load()) != params::TypeCustom) {
            c.sentValid = false;
            continue;
        }
        auto text = apvts_.state.getProperty(params::slotFramesProperty(kOsc, s)).toString();
        if (text.isEmpty())
            text = apvts_.state.getProperty(params::slotCycleProperty(kOsc, s)).toString();
        if (text.isEmpty()) { // switched to Custom from the type menu: start from a sine
            setCustomFrames(s, {moder::harmonicsToCycle(moder::cycleToHarmonics(
                                   moder::sampleCycle(moder::builtinWavetable(moder::Waveform::Sine), 0.0f, 0.0f, moder::kCustomCycleSize)))});
            text = apvts_.state.getProperty(params::slotFramesProperty(kOsc, s)).toString();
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
    // the wavetable instead (one frame per file, e.g. an AKWF folder) and point Index at that file.
    if (kind == SourceKind::Wavetable && file.existsAsFile() &&
        moder::wavetableFrameCount(file.getFullPathName().toStdString()) <= 1) {
        const auto frames = wavetableFrames(file.getParentDirectory().getFullPathName().toStdString());
        const auto it = std::find(frames.begin(), frames.end(), std::filesystem::path(file.getFullPathName().toStdString()));
        if (frames.size() > 1 && it != frames.end()) {
            const auto position = static_cast<float>(it - frames.begin()) / static_cast<float>(frames.size() - 1);
            file = file.getParentDirectory();
            if (auto* index = apvts_.getParameter(params::slotId(kOsc, slot, "index")))
                index->setValueNotifyingHost(index->convertTo0to1(position));
        }
    }

    juce::String stored;
    if (file != juce::File{}) {
        const auto root = presetRoot();
        stored = file.isAChildOf(root) ? kPresetPrefix + file.getRelativePathFrom(root).replaceCharacter('\\', '/')
                                       : file.getFullPathName();
    }
    apvts_.state.setProperty(params::slotPathProperty(kOsc, slot, kind == SourceKind::Wavetable), stored, nullptr);
    sources_.request(slot, kind, file == juce::File{} ? std::filesystem::path{}
                                                      : std::filesystem::path(file.getFullPathName().toStdString()));
}

juce::File ModerProcessor::slotSource(int slot, SourceKind kind) const {
    const auto stored = apvts_.state.getProperty(params::slotPathProperty(kOsc, slot, kind == SourceKind::Wavetable)).toString();
    if (stored.isEmpty())
        return {};
    if (stored.startsWith(kPresetPrefix))
        return presetRoot().getChildFile(stored.substring(static_cast<int>(std::strlen(kPresetPrefix))));
    return juce::File{stored};
}

void ModerProcessor::reloadAllSources() {
    for (int s = 0; s < moder::kNumGeneratorSlots; ++s)
        for (auto kind : {SourceKind::Waveform, SourceKind::Wavetable}) {
            const auto file = slotSource(s, kind);
            sources_.request(s, kind, file == juce::File{} ? std::filesystem::path{}
                                                           : std::filesystem::path(file.getFullPathName().toStdString()));
        }
}

// ---------------------------------------------------------------------------------------------

juce::AudioProcessorEditor* ModerProcessor::createEditor() {
    return new ModerEditor(*this);
}

void ModerProcessor::getStateInformation(juce::MemoryBlock& destData) {
    if (auto xml = apvts_.copyState().createXml())
        copyXmlToBinary(*xml, destData);
}

void ModerProcessor::setStateInformation(const void* data, int sizeInBytes) {
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
        if (xml->hasTagName(apvts_.state.getType())) {
            apvts_.replaceState(juce::ValueTree::fromXml(*xml));
            reloadAllSources();
        }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new ModerProcessor();
}
