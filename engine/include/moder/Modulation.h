#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace moder {

// ---------------------------------------------------------------------------------------------
// Modulation (aptum's model): a route takes a source (per voice, evaluated every control block) and
// moves a destination knob within its own range: amount 1 = the knob's whole travel. The knob's
// travel is its normalised 0..1 position (log for frequencies, skewed for times), so +10 % on a
// cutoff is the same musical distance wherever the knob sits. The result is clamped to the range.

constexpr int kNumLfos = 8;
constexpr int kLfoPullPoints = 64; // resolution of an LFO's pull curve (one cycle)
constexpr int kNumEnvelopes = 8;  // 1 = amp, 2..8 = modulation
constexpr int kMaxModRoutes = 32;
constexpr int kControlBlock = 32; // samples per modulation step (the synth's render chunk)

// Choice parameter order: append only.
enum class ModSource : int {
    None = 0,
    Env1, Env2, Env3,
    Lfo1, Lfo2, Lfo3,
    Velocity, Note, ModWheel, Aftertouch, Random,
    Env4, Env5, Env6, Env7, Env8,
    Lfo4, Lfo5, Lfo6, Lfo7, Lfo8,
    ModSeq1, ModSeq2, ModSeq3,
    ArpSeq1, ArpSeq2, ArpSeq3, // the arp sequencers' current step, -1..1 = -24..+24 semitones
    EnvSeq1, EnvSeq2, EnvSeq3, // the envelope sequencers: 0..1, or -1..1 when set bipolar (see EnvSeq.h)
    ModSeq4, ArpSeq4, EnvSeq4, // the fourth of each (appended: sources are saved by index)
    Macro1, Macro2, Macro3, Macro4, Macro5, Macro6, Macro7, Macro8, // the macro knobs, 0..1 (global)
    Count
};

constexpr int kNumMacros = 8;

// Macro index (0..kNumMacros-1) of a source, -1 if it is not a macro.
inline int modSourceMacro(ModSource s) noexcept {
    return s >= ModSource::Macro1 && s <= ModSource::Macro8 ? static_cast<int>(s) - static_cast<int>(ModSource::Macro1) : -1;
}
inline ModSource macroModSource(int macro) noexcept { return static_cast<ModSource>(static_cast<int>(ModSource::Macro1) + macro); }

constexpr int kNumModSeqs = 4;
constexpr int kModSeqMaxSteps = 32;

// Mod sequencer index (0..kNumModSeqs-1) of a source, -1 if it is not a mod sequencer.
inline int modSourceModSeq(ModSource s) noexcept {
    if (s == ModSource::ModSeq4) return 3;
    return s >= ModSource::ModSeq1 && s <= ModSource::ModSeq3 ? static_cast<int>(s) - static_cast<int>(ModSource::ModSeq1) : -1;
}
inline ModSource modSeqSource(int modSeq) noexcept {
    return modSeq == 3 ? ModSource::ModSeq4 : static_cast<ModSource>(static_cast<int>(ModSource::ModSeq1) + modSeq);
}

// Arp sequencer index (0..3) of a source, -1 if it is not one.
inline int modSourceArpSeq(ModSource s) noexcept {
    if (s == ModSource::ArpSeq4) return 3;
    return s >= ModSource::ArpSeq1 && s <= ModSource::ArpSeq3 ? static_cast<int>(s) - static_cast<int>(ModSource::ArpSeq1) : -1;
}
inline ModSource arpSeqModSource(int arpSeq) noexcept {
    return arpSeq == 3 ? ModSource::ArpSeq4 : static_cast<ModSource>(static_cast<int>(ModSource::ArpSeq1) + arpSeq);
}

// Envelope sequencer index (0..3) of a source, -1 if it is not one.
inline int modSourceEnvSeq(ModSource s) noexcept {
    if (s == ModSource::EnvSeq4) return 3;
    return s >= ModSource::EnvSeq1 && s <= ModSource::EnvSeq3 ? static_cast<int>(s) - static_cast<int>(ModSource::EnvSeq1) : -1;
}
inline ModSource envSeqModSource(int envSeq) noexcept {
    return envSeq == 3 ? ModSource::EnvSeq4 : static_cast<ModSource>(static_cast<int>(ModSource::EnvSeq1) + envSeq);
}

// Envelope index (0..kNumEnvelopes-1) of a source, -1 if it is not an envelope.
inline int modSourceEnvelope(ModSource s) noexcept {
    if (s >= ModSource::Env1 && s <= ModSource::Env3) return static_cast<int>(s) - static_cast<int>(ModSource::Env1);
    if (s >= ModSource::Env4 && s <= ModSource::Env8) return 3 + static_cast<int>(s) - static_cast<int>(ModSource::Env4);
    return -1;
}
inline ModSource envelopeModSource(int env) noexcept {
    return env < 3 ? static_cast<ModSource>(static_cast<int>(ModSource::Env1) + env)
                   : static_cast<ModSource>(static_cast<int>(ModSource::Env4) + env - 3);
}

// LFO index (0..kNumLfos-1) of a source, -1 if it is not an LFO.
inline int modSourceLfo(ModSource s) noexcept {
    if (s >= ModSource::Lfo1 && s <= ModSource::Lfo3) return static_cast<int>(s) - static_cast<int>(ModSource::Lfo1);
    if (s >= ModSource::Lfo4 && s <= ModSource::Lfo8) return 3 + static_cast<int>(s) - static_cast<int>(ModSource::Lfo4);
    return -1;
}
inline ModSource lfoModSource(int lfo) noexcept {
    return lfo < 3 ? static_cast<ModSource>(static_cast<int>(ModSource::Lfo1) + lfo)
                   : static_cast<ModSource>(static_cast<int>(ModSource::Lfo4) + lfo - 3);
}

// Natural polarity: LFOs and arp sequencers swing -1..1, everything else 0..1 (an envelope sequencer is
// switchable: see EnvSeqSettings::bipolar, which overrides this).
inline bool modSourceIsBipolar(ModSource s) noexcept { return modSourceLfo(s) >= 0 || modSourceArpSeq(s) >= 0; }

// What a route moves. a / b address it: osc 0..7, slot 0..7, path 0 (the voice path), lane 0..3, insert 0..11 (lane * 3 + k),
// envelope 0..7, LFO 0..7. Not saved by index (the plugin saves parameter ids), so the order is free.
enum class ModParam : std::uint8_t {
    None = 0,
    // oscillator (a = osc)
    OscPitch, OscFine,
    // generator slot (a = osc, b = slot)
    SlotLevel, SlotPan, SlotIndex, SlotPhase, SlotWidth, SlotDetune, SlotBlend, SlotSpread,
    SlotWarp1, SlotWarp2, SlotWarp3, SlotWarp4, SlotNoiseTone,
    SlotFmAmount, SlotFmFeedback, SlotFmLevel1, SlotFmLevel2, SlotFmLevel3, SlotFmLevel4, SlotFmLevel5, SlotFmLevel6,
    SlotVcoRing, SlotVcoRingHz, // VCO64 ring pitch: semitones above the note (Track) / Hz (Fixed)
    SlotPhysDecay, SlotPhysTone, SlotPhysPosition, SlotPhysMaterial, SlotPhysForce, // Physical macros (0..1)
    SlotPhysBody, SlotPhysTension, SlotPhysSpread, // (Physical: SlotPhysDecay..SlotPhysSpread)
    SlotPdWarp, // phase distortion: offset added to every DCW (-1..1)
    // lane (a = path, b = lane)
    LaneVolume, LanePan,
    // insert (a = path, b = insert)
    InsCutoff, InsRes, InsDrive, InsKeyTrack, InsMix, InsPre, InsPost, InsFloor,
    DistDrive, DistShape, DistOut, RingRatio, RingHz,
    ResTune, ResDecay, ResBright, FlRate, FlDepth, FlDelay, FlFeedback, FmVowel, FmShift, FmSharp,
    // envelope (a = envelope)
    EnvAttack, EnvHold, EnvDecay, EnvSustain, EnvRelease, EnvAmount,
    EnvGate, // not a value: the routed sources open and retrigger the envelope instead of the key (see Voice::modulate)
    // LFO (a = LFO)
    LfoRate, LfoAmount,
    // Global (after the voices, one value for all of them: only global sources reach these, see sourceIsGlobal).
    // Bus volume / pan: a = bus (the plugin's buses, main last). Bus effect setting: a = effect (pool slot), b = setting.
    BusVolume, BusPan, BusFx,
    Count
};

inline bool isSlotParam(ModParam p) noexcept { return p >= ModParam::SlotLevel && p <= ModParam::SlotPdWarp; }
inline bool isOscParam(ModParam p) noexcept { return p >= ModParam::OscPitch && p <= ModParam::OscFine; }
inline bool isPathParam(ModParam p) noexcept { return p >= ModParam::LaneVolume && p <= ModParam::FmSharp; } // lanes and inserts
inline bool isLaneParam(ModParam p) noexcept { return p >= ModParam::LaneVolume && p <= ModParam::LanePan; }
inline bool isInsertParam(ModParam p) noexcept { return p >= ModParam::InsCutoff && p <= ModParam::FmSharp; }
inline bool isEnvParam(ModParam p) noexcept { return p >= ModParam::EnvAttack && p <= ModParam::EnvGate; }
inline bool isLfoParam(ModParam p) noexcept { return p >= ModParam::LfoRate && p <= ModParam::LfoAmount; }
// Destinations after the voices (the host applies them, see Synth::globalOffsetAt).
inline bool isGlobalParam(ModParam p) noexcept { return p >= ModParam::BusVolume && p <= ModParam::BusFx; }

struct ModTarget {
    ModParam param = ModParam::None;
    std::uint8_t a = 0, b = 0;

    bool operator==(const ModTarget&) const = default;
    bool valid() const noexcept { return param != ModParam::None && param < ModParam::Count; }
    // One int for lock-free hand-over (0 = none).
    std::int32_t pack() const noexcept { return static_cast<std::int32_t>(param) | (a << 8) | (b << 16); }
    static ModTarget unpack(std::int32_t v) noexcept {
        ModTarget t;
        t.param = static_cast<ModParam>(std::min(v & 0xff, static_cast<int>(ModParam::Count)));
        t.a = static_cast<std::uint8_t>((v >> 8) & 0xff);
        t.b = static_cast<std::uint8_t>((v >> 16) & 0xff);
        if (!t.valid())
            t = {};
        return t;
    }
};

// A destination's knob travel. Mirrors the plugin parameter's range (a plugin test checks they agree).
struct ModScale {
    enum class Kind { Linear, Log, Skew };
    float min = 0.0f, max = 1.0f;
    Kind kind = Kind::Linear;
    float skew = 1.0f; // Skew: plain = min + (max - min) * norm^(1 / skew) (as juce::NormalisableRange)

    float toNorm(float plain) const noexcept {
        plain = std::clamp(plain, min, max);
        switch (kind) {
        case Kind::Log: return std::log(plain / min) / std::log(max / min);
        case Kind::Skew: return std::pow((plain - min) / (max - min), skew);
        case Kind::Linear: break;
        }
        return (plain - min) / (max - min);
    }
    float fromNorm(float norm) const noexcept {
        norm = std::clamp(norm, 0.0f, 1.0f);
        switch (kind) {
        case Kind::Log: return min * std::exp(norm * std::log(max / min));
        case Kind::Skew: return min + (max - min) * std::pow(norm, 1.0f / skew);
        case Kind::Linear: break;
        }
        return min + (max - min) * norm;
    }
};

inline ModScale modScale(ModParam p) noexcept {
    using K = ModScale::Kind;
    constexpr float kTimeSkew = 0.21533828f; // juce setSkewForCentre(400) on 0..10000 ms
    switch (p) {
    case ModParam::OscPitch: return {-24.0f, 24.0f};      // semitones (virtual: no knob of its own)
    case ModParam::OscFine: return {-100.0f, 100.0f};     // cents
    case ModParam::SlotPan:
    case ModParam::LanePan:
    case ModParam::BusPan:
    case ModParam::SlotNoiseTone:
    case ModParam::SlotPdWarp:
    case ModParam::DistShape: return {-1.0f, 1.0f};
    case ModParam::SlotWidth: return {0.01f, 0.99f};
    case ModParam::SlotDetune: return {0.0f, 100.0f, K::Skew, 0.5f};
    case ModParam::InsCutoff: return {20.0f, 20000.0f, K::Log};
    case ModParam::InsPre:
    case ModParam::InsPost: return {-24.0f, 24.0f};
    case ModParam::InsFloor: return {-96.0f, -12.0f};
    case ModParam::DistDrive: return {0.0f, 48.0f};
    case ModParam::DistOut: return {-24.0f, 12.0f};
    case ModParam::RingRatio: return {0.125f, 16.0f, K::Log};
    case ModParam::RingHz:
    case ModParam::SlotVcoRingHz: return {1.0f, 5000.0f, K::Log};
    case ModParam::SlotVcoRing: return {-24.0f, 24.0f};
    case ModParam::ResTune: return {-24.0f, 24.0f};
    case ModParam::ResDecay: return {10.0f, 5000.0f, K::Log};
    case ModParam::FlRate: return {0.02f, 10.0f, K::Log};
    case ModParam::FlDelay: return {0.1f, 15.0f, K::Log};
    case ModParam::FlFeedback: return {-1.0f, 1.0f};
    case ModParam::FmVowel: return {0.0f, 4.0f};
    case ModParam::FmShift: return {-12.0f, 12.0f};
    case ModParam::EnvAttack:
    case ModParam::EnvHold:
    case ModParam::EnvDecay:
    case ModParam::EnvRelease: return {0.0f, 10000.0f, K::Skew, kTimeSkew}; // ms
    case ModParam::LfoRate: return {0.01f, 50.0f, K::Log};
    default: break;
    }
    return {0.0f, 1.0f}; // levels, lane volumes, index, phase, mixes, res, drive, key track, sustain, LFO amount
}

struct ModRoute {
    ModSource source = ModSource::None;
    ModTarget target;
    float amount = 0.0f;  // -1..1 of the destination's travel
    bool bipolar = false; // the source swings -1..1 (true) or 0..1 (false), whatever its natural polarity
};

struct ModRoutes {
    std::array<ModRoute, kMaxModRoutes> routes{};
    int count = 0;
};

// Bit e: envelope e has an Env Gate route (its gate follows the routed sources, not the key).
inline unsigned gatedEnvelopes(const ModRoutes& m) noexcept {
    unsigned mask = 0;
    for (int i = 0; i < std::clamp(m.count, 0, kMaxModRoutes); ++i) {
        const auto& r = m.routes[static_cast<size_t>(i)];
        if (r.source > ModSource::None && r.source < ModSource::Count && r.target.param == ModParam::EnvGate && r.target.a < kNumEnvelopes)
            mask |= 1u << r.target.a;
    }
    return mask;
}

// ---------------------------------------------------------------------------------------------
// LFO (aptum's): seven shapes, free rate or tempo divisions, free-running / retriggered / one shot,
// start phase, delay, fade-in, output smoothing and an amount.

enum class LfoShape : int { Sine = 0, Triangle, SawUp, SawDown, Square, SampleHold, SmoothRandom, Count };
enum class LfoTrigger : int { Free = 0, Retrigger, OneShot, Count };

struct LfoDivision {
    const char* name;
    double beats; // quarter notes per cycle
};
inline constexpr std::array<LfoDivision, 30> kLfoDivisions{{
    {"8/1", 32.0},   {"8/1 D", 48.0},    {"8/1 T", 64.0 / 3.0},  {"4/1", 16.0},   {"4/1 D", 24.0},    {"4/1 T", 32.0 / 3.0},
    {"2/1", 8.0},    {"2/1 D", 12.0},    {"2/1 T", 16.0 / 3.0},  {"1/1", 4.0},    {"1/1 D", 6.0},     {"1/1 T", 8.0 / 3.0},
    {"1/2", 2.0},    {"1/2 D", 3.0},     {"1/2 T", 4.0 / 3.0},   {"1/4", 1.0},    {"1/4 D", 1.5},     {"1/4 T", 2.0 / 3.0},
    {"1/8", 0.5},    {"1/8 D", 0.75},    {"1/8 T", 1.0 / 3.0},   {"1/16", 0.25},  {"1/16 D", 0.375},  {"1/16 T", 1.0 / 6.0},
    {"1/32", 0.125}, {"1/32 D", 0.1875}, {"1/32 T", 1.0 / 12.0}, {"1/64", 0.0625}, {"1/64 D", 0.09375}, {"1/64 T", 1.0 / 24.0},
}};
inline constexpr int kLfoDefaultDivision = 15; // 1/4

struct LfoSettings {
    LfoShape shape = LfoShape::Sine;
    float rateHz = 2.0f;
    bool sync = false;
    int division = kLfoDefaultDivision;
    LfoTrigger trigger = LfoTrigger::Retrigger;
    float phase = 0.0f;  // 0..1 start / offset
    float delay = 0.0f;  // seconds before it starts after a note
    float fade = 0.0f;   // seconds to fade in after the delay
    float smooth = 0.0f; // 0..1 output slew (rounds squares and S&H steps)
    float amount = 1.0f; // 0..1 output gain
    // Global: one LFO for the whole synth instead of one per voice. Every voice reads the same value and it
    // can move the global destinations (bus volume / pan / effects). It runs with or without notes; Retrigger /
    // One Shot restart it on a note-on, except a legato one (Mono / Legato with a key already down); a free
    // one restarts its delay / fade when a note starts from silence.
    bool global = false;
    // Pull (the wave editor's PULL, drawn on the LFO display): an offset added to the shape over one
    // cycle, linearly interpolated and wrapped; the sum is clamped to -1..1. Ignored by the random shapes.
    std::array<float, kLfoPullPoints> pull{};
};

inline bool lfoShapePullable(LfoShape s) noexcept { return s != LfoShape::SampleHold && s != LfoShape::SmoothRandom; }

// The pull offset at phase 0..1.
inline float lfoPullValue(const std::array<float, kLfoPullPoints>& pull, double p) noexcept {
    const double pos = (p - std::floor(p)) * kLfoPullPoints;
    const int i0 = static_cast<int>(pos) % kLfoPullPoints, i1 = (i0 + 1) % kLfoPullPoints;
    const auto f = static_cast<float>(pos - std::floor(pos));
    return pull[static_cast<size_t>(i0)] + (pull[static_cast<size_t>(i1)] - pull[static_cast<size_t>(i0)]) * f;
}

// Bump a pull curve: the point at `at` moves by `delta`, neighbours follow with a gaussian of width
// `width` (cycle fraction), wrapping around the cycle. Values stay within -2..2.
inline void lfoPullBump(std::array<float, kLfoPullPoints>& pull, double at, float delta, double width) noexcept {
    for (int i = 0; i < kLfoPullPoints; ++i) {
        double d = std::abs(static_cast<double>(i) / kLfoPullPoints - at);
        d = std::min(d, 1.0 - d);
        auto& v = pull[static_cast<size_t>(i)];
        v = std::clamp(v + delta * static_cast<float>(std::exp(-0.5 * (d / width) * (d / width))), -2.0f, 2.0f);
    }
}

// Shape plus pull (-1..1) at phase 0..1.
inline float lfoPulledValue(const LfoSettings& s, double p, float rndA, float rndB) noexcept;

inline double lfoBeatsPerCycle(int division) noexcept {
    return kLfoDivisions[static_cast<size_t>(std::clamp(division, 0, static_cast<int>(kLfoDivisions.size()) - 1))].beats;
}

inline double lfoRateHz(const LfoSettings& s, double bpm) noexcept {
    if (s.sync)
        return (std::max(1.0, bpm) / 60.0) / lfoBeatsPerCycle(s.division);
    return std::max(0.0, static_cast<double>(s.rateHz));
}

// Raw shape value (-1..1) at phase 0..1. rndA / rndB: the random values of the previous / current cycle.
inline float lfoShapeValue(LfoShape shape, double p, float rndA, float rndB) noexcept {
    constexpr double kTwoPi = 6.283185307179586;
    switch (shape) {
    case LfoShape::Sine: return static_cast<float>(std::sin(kTwoPi * p));
    case LfoShape::Triangle: return static_cast<float>(p < 0.25 ? 4.0 * p : p < 0.75 ? 2.0 - 4.0 * p : 4.0 * p - 4.0);
    case LfoShape::SawUp: return static_cast<float>(2.0 * p - 1.0);
    case LfoShape::SawDown: return static_cast<float>(1.0 - 2.0 * p);
    case LfoShape::Square: return p < 0.5 ? 1.0f : -1.0f;
    case LfoShape::SampleHold: return rndB;
    case LfoShape::SmoothRandom: {
        const auto t = static_cast<float>(0.5 - 0.5 * std::cos(3.141592653589793 * p));
        return rndA + (rndB - rndA) * t;
    }
    case LfoShape::Count: break;
    }
    return 0.0f;
}

inline float lfoPulledValue(const LfoSettings& s, double p, float rndA, float rndB) noexcept {
    const float v = lfoShapeValue(s.shape, p, rndA, rndB);
    if (!lfoShapePullable(s.shape))
        return v;
    return std::clamp(v + lfoPullValue(s.pull, p), -1.0f, 1.0f);
}

class Lfo {
public:
    void prepare(double sampleRate, std::uint32_t seed) noexcept {
        fs_ = sampleRate;
        rng_ = seed != 0 ? seed : 1;
        nextRandom();
        nextRandom();
        smoothedValid_ = false;
    }

    // Note-on: restarts the delay / fade and sets the phase.
    void trigger(double startPhase) noexcept {
        phase_ = startPhase - std::floor(startPhase);
        elapsed_ = 0.0;
        done_ = false;
        nextRandom();
        smoothedValid_ = false;
    }
    void restartDelay() noexcept { elapsed_ = 0.0; }

    // Jump to a phase (free-running clock); wrapping past 1 draws a new random value.
    void setPhase(double p) noexcept {
        p -= std::floor(p);
        if (p < phase_ - 0.5)
            nextRandom();
        phase_ = p;
    }

    // The value (-1..1, times the amount) at the current position, then advances n samples.
    float process(const LfoSettings& s, double rateHz, int n) noexcept {
        double p = phase_ + static_cast<double>(s.phase);
        p -= std::floor(p);
        const float raw = lfoPulledValue(s, p, rndA_, rndB_);

        if (!smoothedValid_ || s.smooth <= 0.0f || rateHz <= 0.0) {
            smoothed_ = raw;
            smoothedValid_ = true;
        } else {
            const double tau = static_cast<double>(s.smooth) * 0.25 / rateHz;
            smoothed_ += (raw - smoothed_) * static_cast<float>(1.0 - std::exp(-static_cast<double>(n) / (tau * fs_)));
        }

        float gain = 1.0f;
        if (elapsed_ < static_cast<double>(s.delay))
            gain = 0.0f;
        else if (s.fade > 0.0f)
            gain = static_cast<float>(std::min(1.0, (elapsed_ - static_cast<double>(s.delay)) / static_cast<double>(s.fade)));
        lastValue_ = smoothed_ * gain * std::clamp(s.amount, 0.0f, 1.0f);

        const double dt = static_cast<double>(n) / fs_;
        elapsed_ = std::min(elapsed_ + dt, 1.0e9);
        if (!done_) {
            phase_ += rateHz * dt;
            while (phase_ >= 1.0) {
                if (s.trigger == LfoTrigger::OneShot) {
                    done_ = true;
                    phase_ = 1.0 - 1.0e-9;
                    break;
                }
                phase_ -= 1.0;
                nextRandom();
            }
        }
        return lastValue_;
    }

    double phase() const noexcept { return phase_; }
    float lastValue() const noexcept { return lastValue_; }

private:
    void nextRandom() noexcept {
        rng_ = rng_ * 1664525u + 1013904223u;
        rndA_ = rndB_;
        rndB_ = static_cast<float>(rng_ >> 8) / 8388608.0f - 1.0f;
    }

    double fs_ = 48000.0;
    double phase_ = 0.0;
    double elapsed_ = 1.0e9;
    float rndA_ = 0.0f, rndB_ = 0.0f;
    float smoothed_ = 0.0f, lastValue_ = 0.0f;
    bool smoothedValid_ = false, done_ = false;
    std::uint32_t rng_ = 1;
};

// ---------------------------------------------------------------------------------------------
// Mod sequencer: up to 32 steps (0..1 each with a shape and width, a unipolar source like an envelope), a free rate or a tempo
// division per step, free-running (one clock, locks to the host beat when synced) or retriggered per note,
// swing (every second step is late), glide into the next step, and an amount. Stateless: the value is a
// function of the pattern phase, so voices and displays agree.

enum class ModSeqTrigger : int { Free = 0, Retrigger, Count };
inline constexpr int kModSeqDefaultDivision = 21; // 1/16

// Per-step shape across its width (then 0 until the next step), times its level; the ramps bend by a curve.
enum class ModSeqShape : int { Flat = 0, RampUp, RampDown, Triangle, Count };
inline constexpr float kModSeqMinWidth = 0.05f;

// A bend 0..1 over t 0..1: curve 0 is a line; the bend is exponential, as a synth envelope's (and the
// envelope sequencer's segments).
inline float bentCurve(float t, float curve) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float a = std::clamp(curve, -1.0f, 1.0f) * 12.0f;
    if (std::abs(a) < 1.0e-3f)
        return t;
    return (std::exp(a * t) - 1.0f) / (std::exp(a) - 1.0f);
}

// A pattern: per step a level (0..1), a shape, a width (kModSeqMinWidth..1 of the step) and a curve (-1..1).
// The defaults (flat, full width, straight) play plain steps; [] reaches the levels.
struct ModSeqPattern {
    std::array<float, kModSeqMaxSteps> levels{};
    std::array<ModSeqShape, kModSeqMaxSteps> shapes{};
    std::array<float, kModSeqMaxSteps> widths = [] {
        std::array<float, kModSeqMaxSteps> w{};
        w.fill(1.0f);
        return w;
    }();
    std::array<float, kModSeqMaxSteps> curves{};
    float& operator[](size_t k) noexcept { return levels[k]; }
    float operator[](size_t k) const noexcept { return levels[k]; }
    bool operator==(const ModSeqPattern&) const = default;
};

// The shape (0..1) at x (0..1) through its width. The triangle's halves mirror each other.
inline float modSeqShapeAt(ModSeqShape shape, float curve, double x) noexcept {
    const auto t = static_cast<float>(std::clamp(x, 0.0, 1.0));
    switch (shape) {
        case ModSeqShape::RampUp: return bentCurve(t, curve);
        case ModSeqShape::RampDown: return 1.0f - bentCurve(t, curve);
        case ModSeqShape::Triangle: return bentCurve(t < 0.5f ? 2.0f * t : 2.0f - 2.0f * t, curve);
        case ModSeqShape::Flat:
        case ModSeqShape::Count: break;
    }
    return 1.0f;
}

// One step's value (0..1) at t (0..1) into it: its shape squeezed into its width, 0 after.
inline float modSeqStepValue(const ModSeqPattern& p, int step, double t) noexcept {
    const auto k = static_cast<size_t>(step);
    const double w = std::clamp(static_cast<double>(p.widths[k]), static_cast<double>(kModSeqMinWidth), 1.0);
    if (t >= w)
        return 0.0f;
    return std::clamp(p.levels[k], 0.0f, 1.0f) * modSeqShapeAt(p.shapes[k], p.curves[k], t / w);
}

struct ModSeqSettings {
    ModSeqPattern steps{};
    int length = 16;       // 1..kModSeqMaxSteps
    float rateHz = 8.0f;   // steps per second (not synced)
    bool sync = true;
    int division = kModSeqDefaultDivision; // one step
    ModSeqTrigger trigger = ModSeqTrigger::Retrigger;
    float swing = 0.0f;    // 0..1: 1 = the off step starts 3/4 of the way through its pair
    float glide = 0.0f;    // 0..1 of a step spent sliding into the next value
    float amount = 1.0f;   // 0..1 output gain
    float gate = 0.5f;     // 0..1 of a step its gate (an Env Gate route) stays open; steps at 0 stay closed
};

inline double modSeqStepsPerSecond(const ModSeqSettings& s, double bpm) noexcept {
    if (s.sync)
        return (std::max(1.0, bpm) / 60.0) / lfoBeatsPerCycle(s.division);
    return std::max(0.0, static_cast<double>(s.rateHz));
}
inline int modSeqLength(const ModSeqSettings& s) noexcept { return std::clamp(s.length, 1, kModSeqMaxSteps); }
// Beats for the whole pattern (synced).
inline double modSeqBeatsPerPattern(const ModSeqSettings& s) noexcept { return lfoBeatsPerCycle(s.division) * modSeqLength(s); }

// The step at pattern phase p (0..1) and how far into it (0..1), with swing.
inline int modSeqStepAt(const ModSeqSettings& s, double p, double* into = nullptr) noexcept {
    const int len = modSeqLength(s);
    const double pos = (p - std::floor(p)) * len;
    const double pair = std::floor(pos * 0.5);
    const double f = pos - 2.0 * pair;
    const double split = 1.0 + 0.5 * std::clamp(static_cast<double>(s.swing), 0.0, 1.0);
    int step = static_cast<int>(2.0 * pair);
    double t = f / split;
    if (f >= split) {
        ++step;
        t = (f - split) / (2.0 - split);
    }
    if (step >= len) { // odd length: the last step has no partner
        step = len - 1;
        t = std::clamp(pos - static_cast<double>(step), 0.0, 1.0);
    }
    if (into != nullptr)
        *into = t;
    return step;
}

// The output (0..1, times the amount) at pattern phase p.
inline float modSeqValueAt(const ModSeqSettings& s, double p) noexcept {
    const int len = modSeqLength(s);
    double t = 0.0;
    const int step = modSeqStepAt(s, p, &t);
    float v = modSeqStepValue(s.steps, step, t);
    const double glide = std::clamp(static_cast<double>(s.glide), 0.0, 1.0);
    if (glide > 0.0 && t > 1.0 - glide) {
        const float next = modSeqStepValue(s.steps, (step + 1) % len, 0.0);
        double k = (t - (1.0 - glide)) / glide;
        k = k * k * (3.0 - 2.0 * k);
        v += (next - v) * static_cast<float>(k);
    }
    return v * std::clamp(s.amount, 0.0f, 1.0f);
}

} // namespace moder
