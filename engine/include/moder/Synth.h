#pragma once

#include "moder/ArpSeq.h"
#include "moder/EnvSeq.h"
#include "moder/Envelope.h"
#include "moder/Lanes.h"
#include "moder/Modulation.h"
#include "moder/Oscillator.h"
#include "moder/Wavetable.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace moder {

constexpr int kNumOscillators = 8;
constexpr int kNumPaths = 1; // the voice path (slots feed its lanes directly)
constexpr int kVoicePath = 0;

struct OscillatorParameters {
    int octave = 0;         // -4..4
    int semitones = 0;      // -12..12 ("step")
    float fineCents = 0.0f; // -100..100
    bool muted = false;     // mute / solo (not a sound parameter: set by the host)
    GeneratorSlots slots{}; // each feeds the voice lanes it picks (GeneratorSlot::lanes), after this oscillator's amp envelope
    int ampEnv = 0;         // the envelope shaping this oscillator's volume: 0..kNumEnvelopes-1, -1 = none (gate)

    double pitchOffsetSemitones() const noexcept { return 12.0 * octave + semitones + fineCents / 100.0; }
};

// Voice allocation. Mono: one voice; a note pressed while another is held glides to it without retriggering,
// releasing it returns to the previous held note (last-note priority). Legato: polyphonic, but a note pressed
// while others are held joins the newest held voice's envelope / LFO / mod sequencer positions instead of restarting.
enum class VoiceMode { Poly = 0, Mono, Legato };

struct SynthParameters {
    std::array<OscillatorParameters, kNumOscillators> osc{};
    PathParameters voicePath;       // fed by the slots (each picks its lanes), after their oscillator's amp envelope
    AhdsrEnvelope::Parameters env1; // envelope 1 (the default amp envelope)
    std::array<AhdsrEnvelope::Parameters, kNumEnvelopes - 1> modEnv{}; // envelopes 2..8
    // scales each envelope, as a mod source and as an amp envelope (route velocity here for velocity volume)
    std::array<float, kNumEnvelopes> envAmount{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    std::array<LfoSettings, kNumLfos> lfo{};
    std::array<ModSeqSettings, kNumModSeqs> modSeq{};
    std::array<EnvSeqSettings, kNumEnvSeqs> envSeq{};
    ModRoutes mod;                  // the matrix
    double bpm = 120.0;             // for synced LFOs
    VoiceMode voiceMode = VoiceMode::Poly;
    float glideSeconds = 0.0f;      // portamento time, 0 = off
    bool glideAlways = false;       // glide from the previous note even when notes don't overlap
    float gain = 0.5f;              // linear output gain (fixed headroom; the plugin's levels are its bus volumes)
    std::array<float, kNumMacros> macros{}; // the macro knobs, 0..1 (mod sources)

    SynthParameters() {
        osc[0].slots[0].table = &builtinWavetable(Waveform::Saw);
        osc[0].slots[0].level = 1.0f;
    }
};

// A source's natural polarity with these settings (envelope sequencers switch theirs).
inline bool sourceIsBipolar(ModSource s, const SynthParameters& p) noexcept {
    const int q = modSourceEnvSeq(s);
    return q >= 0 ? p.envSeq[static_cast<size_t>(q)].bipolar : modSourceIsBipolar(s);
}

// A source with one value for the whole synth rather than one per voice: only these reach the global
// destinations (bus volume / pan / effects) and a global LFO's rate / amount. Global LFOs, free-running
// mod / envelope sequencers, the arp sequencers, mod wheel, aftertouch and the macros.
inline bool sourceIsGlobal(ModSource s, const SynthParameters& p) noexcept {
    if (const int l = modSourceLfo(s); l >= 0)
        return p.lfo[static_cast<size_t>(l)].global;
    if (const int q = modSourceModSeq(s); q >= 0)
        return p.modSeq[static_cast<size_t>(q)].trigger == ModSeqTrigger::Free;
    if (const int q = modSourceEnvSeq(s); q >= 0)
        return p.envSeq[static_cast<size_t>(q)].trigger == ModSeqTrigger::Free;
    return s == ModSource::ModWheel || s == ModSource::Aftertouch || modSourceMacro(s) >= 0 || modSourceArpSeq(s) >= 0;
}

// Whether a route can work: a global destination (or a global LFO's rate / amount) needs a global source.
inline bool modRouteWorks(ModSource s, const ModTarget& t, const SynthParameters& p) noexcept {
    const bool globalTarget = isGlobalParam(t.param) || (isLfoParam(t.param) && t.a < kNumLfos && p.lfo[t.a].global);
    return !globalTarget || sourceIsGlobal(s, p);
}

// A source value as a route reads it: its natural polarity converted to the route's.
inline float routeSourceValue(float v, ModSource s, bool bipolar, const SynthParameters& p) noexcept {
    const bool natural = sourceIsBipolar(s, p);
    if (bipolar && !natural)
        return 2.0f * v - 1.0f;
    if (!bipolar && natural)
        return 0.5f * v + 0.5f;
    return v;
}

// Shaper tables of every path, built by the synth when a curve changes.
using CurveTables = std::array<PathCurveTables, kNumPaths>;

// The matrix, checked and grouped by destination (rebuilt by setParameters).
struct ModPlan {
    struct Route {
        ModSource source = ModSource::None;
        float amount = 0.0f;
        bool bipolar = false;
        int target = 0; // index into targets
    };
    std::array<Route, kMaxModRoutes> routes{};
    std::array<int, kMaxModRoutes> routeOfInput{}; // ModRoutes index -> routes index (-1: dropped)
    int numRoutes = 0;
    std::array<ModTarget, kMaxModRoutes> targets{};
    int numTargets = 0;
    std::array<bool, kNumOscillators> oscSlots{};       // the oscillator has modulated slot values
    std::array<std::uint8_t, kNumOscillators> slotLevels{}; // bit s: slot s's level is modulated
    std::array<bool, kNumPaths> paths{};
    unsigned gatedEnvs = 0; // bit e: envelope e has an Env Gate route

    // Global routes (into a global destination or a global LFO's rate / amount), evaluated once per control
    // block by the synth instead of per voice. A route that can't work (a per-voice source on a global
    // destination) is in neither list.
    std::array<Route, kMaxModRoutes> globalRoutes{};
    std::array<int, kMaxModRoutes> globalRouteOfInput{}; // ModRoutes index -> globalRoutes index (-1: not global)
    int numGlobalRoutes = 0;
    std::array<ModTarget, kMaxModRoutes> globalTargets{};
    int numGlobalTargets = 0;
};

// Everything a voice needs for one render chunk (built once per chunk by the synth).
struct VoiceChunk {
    const SynthParameters* params = nullptr;
    const CurveTables* curves = nullptr;
    std::array<const SlotRamps*, kNumOscillators> slots{};
    std::array<bool, kNumOscillators> oscActive{}; // any slot sounding (or still ramping down)
    const ModPlan* mod = nullptr;
    std::array<double, kNumLfos> freePhase{}; // free-running LFOs: the shared clock
    std::array<float, kNumLfos> globalLfo{};  // global LFOs: their output this block (every voice reads it)
    std::array<double, kNumModSeqs> modSeqFreePhase{}; // free-running mod sequencers: pattern phase 0..1
    std::array<double, kNumEnvSeqs> envSeqFreePos{};   // free-running envelope sequencers: position in units
    float modWheel = 0.0f, aftertouch = 0.0f;
    std::array<ArpSeqOutput, kNumArpSeqs> arpSeq{}; // the arp sequencers: gate, transposition, arp note (global)
    // VCO64 arps: the held keys, low to high (none: no key held), and the voice that plays them (the oldest held)
    std::array<int, kMaxArpNotes> chord{};
    int chordCount = 0;
    const void* chordVoice = nullptr;
};

class Voice {
public:
    void prepare(double sampleRate, int maxBlockSize);
    void setEnvelope(const AhdsrEnvelope::Parameters& p) noexcept { env_.setParameters(p); }
    void setNoiseSeed(std::uint32_t seed) noexcept {
        for (size_t o = 0; o < osc_.size(); ++o)
            osc_[o].setNoiseSeed(seed * kNumOscillators + static_cast<std::uint32_t>(o));
        for (size_t l = 0; l < lfo_.size(); ++l)
            lfo_[l].prepare(sampleRate_, seed * 7919u + static_cast<std::uint32_t>(l) * 104729u + 17u);
        rng_ = seed * 2654435761u + 1u;
    }

    // How a start behaves beyond the defaults. retrigger = false: only the pitch changes (mono legato).
    // glideFrom: pitch (in notes) to glide from, < 0 = none. join: take over this voice's envelope / LFO /
    // Mod sequencer positions (legato mode).
    struct StartOptions {
        bool retrigger = true;
        float glideFrom = -1.0f;
        const Voice* join = nullptr;
    };
    void start(int note, float velocity, std::uint64_t age, bool resetPhase, const SynthParameters& p) noexcept {
        start(note, velocity, age, resetPhase, p, StartOptions{});
    }
    void start(int note, float velocity, std::uint64_t age, bool resetPhase, const SynthParameters& p,
               const StartOptions& options) noexcept;
    // Current (gliding) pitch in notes.
    float pitchNote() const noexcept { return static_cast<float>(pitch_); }
    // VCO64 arps: take over another voice's (see SlotOscillator::adoptArp).
    void adoptArp(const Voice& from) noexcept {
        for (size_t o = 0; o < osc_.size(); ++o)
            osc_[o].adoptArp(from.osc_[o]);
    }
    void release() noexcept {
        released_ = true;
        env_.noteOff();
        for (auto& e : modEnv_)
            e.noteOff();
        for (auto& o : osc_)
            o.noteOff();
    }
    void kill() noexcept {
        env_.reset();
        for (auto& e : modEnv_)
            e.reset();
        for (auto& o : osc_)
            o.resetEnvelopes();
        released_ = false;
        note_ = -1;
    }

    // Adds this voice's stereo output to left/right [0..n), n <= the prepared max block size. With busL / busR
    // (kNumBuses buffers each) the voice lanes routed to a bus add there; without, they add to left/right.
    void render(float* left, float* right, int n, const VoiceChunk& chunk, float* const* busL = nullptr,
                float* const* busR = nullptr) noexcept;

    // Alive while any envelope an oscillator uses for its volume is (envelope 1 if none is), and while the key
    // is held when one of those envelopes is gated by a source (it may rest between steps).
    bool isActive() const noexcept {
        if (!released_ && note_ >= 0 && (gatedMask_ & ampMask_) != 0)
            return true;
        for (int e = 0; e < kNumEnvelopes; ++e)
            if ((ampMask_ >> e & 1u) != 0 && envelope(e).isActive())
                return true;
        return false;
    }
    bool isReleased() const noexcept { return released_; }
    int note() const noexcept { return note_; }
    std::uint64_t age() const noexcept { return age_; }
    float envelopeLevel() const noexcept { return env_.level(); }
    // For meters: a voice lane's peak output over the last block (ch 0 = left, 1 = right).
    float lanePeak(int lane, int ch) const noexcept { return voicePath_.lanePeak(lane, ch); }

    // For displays: the summed modulation (in knob travel) of a matrix route's destination, as of the
    // last control block (route = index into SynthParameters::mod.routes); LFO phase 0..1.
    float modOffset(int route) const noexcept;
    double lfoPhase(int lfo) const noexcept { return lfo_[static_cast<size_t>(lfo)].phase(); }
    float lfoValue(int lfo) const noexcept { return lfo_[static_cast<size_t>(lfo)].lastValue(); }
    // Mod sequencer pattern phase 0..1 (retriggered: this voice's own; free: the shared clock) and output.
    double modSeqPhase(int modSeq) const noexcept { return modSeqShown_[static_cast<size_t>(modSeq)]; }
    float modSeqValue(int modSeq) const noexcept { return modSeqValue_[static_cast<size_t>(modSeq)]; }
    // Envelope sequencer position in its drawing (units) and output.
    double envSeqPos(int envSeq) const noexcept { return envSeqShown_[static_cast<size_t>(envSeq)]; }
    float envSeqValue(int envSeq) const noexcept { return envSeqValue_[static_cast<size_t>(envSeq)]; }

    // An oscillator's slots (for displays: e.g. a phase distortion slot's running envelopes).
    const SlotOscillator& oscillator(int o) const noexcept { return osc_[static_cast<size_t>(o)]; }

    // For displays: -1 idle; 0..1 attack, 1..2 hold, 2..3 decay, 3 sustain, 4..5 release.
    // env 0 = amp, 1..7 = the modulation envelopes (idle once the voice is).
    float envelopePosition(int env = 0) const noexcept {
        using Stage = AhdsrEnvelope::Stage;
        if (env > 0 && !isActive())
            return -1.0f;
        const auto& e = env <= 0 ? env_ : modEnv_[static_cast<size_t>(std::min(env, kNumEnvelopes - 1) - 1)];
        switch (e.stage()) {
        case Stage::Attack: return e.stageProgress();
        case Stage::Hold: return 1.0f + e.stageProgress();
        case Stage::Decay: return 2.0f + e.stageProgress();
        case Stage::Sustain: return 3.0f;
        case Stage::Release: return 4.0f + e.stageProgress();
        case Stage::Idle: break;
        }
        return -1.0f;
    }

private:
    const AhdsrEnvelope& envelope(int e) const noexcept { return e == 0 ? env_ : modEnv_[static_cast<size_t>(e - 1)]; }
    AhdsrEnvelope& envelope(int e) noexcept { return e == 0 ? env_ : modEnv_[static_cast<size_t>(e - 1)]; }
    static unsigned ampMaskOf(const SynthParameters& p, const std::array<bool, kNumOscillators>* active) noexcept;

    // Evaluates the sources and applies the matrix: fills the per-voice overrides for this block.
    void modulate(int n, const VoiceChunk& chunk) noexcept;
    void applyGates(unsigned gated, const std::array<bool, kNumEnvelopes>& open, const std::array<bool, kNumEnvelopes>& trig) noexcept;
    void applyTarget(int t, const ModTarget& target, float offset, const VoiceChunk& chunk) noexcept;
    InsertParameters& insertCopy(int path, int insert, const SynthParameters& p) noexcept;

    std::array<SlotOscillator, kNumOscillators> osc_;
    PathProcessor voicePath_;
    CombPool combs_;
    SpectralPool spectral_; // the spectral slots' per-note state (see SlotOscillator::setSpectralPool)
    WaveChainPool chains_;  // the WaveChain slots' per-note state (see SlotOscillator::setWaveChainPool)
    GranularPool grains_;   // the granular slots' per-note state (see SlotOscillator::setGranularPool)
    PhysicalPool phys_;     // the physical slots' per-note state (see SlotOscillator::setPhysicalPool)
    AhdsrEnvelope env_;
    std::array<AhdsrEnvelope, kNumEnvelopes - 1> modEnv_;
    std::array<Lfo, kNumLfos> lfo_;
    std::vector<float> bufferL_, bufferR_;
    std::array<std::vector<float>, kNumEnvelopes> envBuf_; // per-sample envelope gain (level * amount) this block
    std::array<float, kNumEnvelopes> ampPrev_{};          // last block's envelope amounts (ramp starts)
    bool ampPrimed_ = false;                              // false: the next block starts the amount ramps at their end
    unsigned ampMask_ = 1;                                // bit e: an oscillator's volume follows envelope e
    std::array<std::vector<float>, kNumLanes> oscLaneL_, oscLaneR_, voiceLaneL_, voiceLaneR_; // oscillator lane scratch / voice lane inputs
    std::array<float*, kNumLanes> oscLaneLp_{}, oscLaneRp_{}, voiceLaneLp_{}, voiceLaneRp_{};
    std::array<std::vector<float>, kNumBuses> busL_, busR_; // the voice path's bus outputs
    std::array<float*, kNumBuses> busLp_{}, busRp_{};
    double sampleRate_ = 48000.0;
    int note_ = -1;
    double pitch_ = 0.0, glideStep_ = 0.0; // gliding pitch in notes, per-sample step
    int glideSamples_ = 0;                 // left in the glide
    float velocity_ = 0.0f, random_ = 0.0f;
    std::uint32_t rng_ = 1;
    bool released_ = false;
    std::uint64_t age_ = 0;

    // Modulation state (valid for the current block)
    const ModPlan* plan_ = nullptr;
    bool modPrimed_ = false;                           // false: the next block starts its ramps at their end
    std::array<float, kMaxModRoutes> targetSum_{};     // per plan target, in knob travel
    std::array<float, kMaxModRoutes> targetPrev_{};    // last block's modulated value (ramp starts)
    std::array<SlotRamps, kNumOscillators> slotRamps_{};
    std::array<float, kNumOscillators> pitchMod_{};
    std::array<std::array<InsertParameters, kInsertsPerPath>, kNumPaths> insertCopy_{};
    std::array<std::uint32_t, kNumPaths> insertCopied_{}; // bit per insert: copied this block
    std::array<PathOverrides, kNumPaths> pathOv_{};
    AhdsrEnvelope::Parameters ampParams_;
    std::array<AhdsrEnvelope::Parameters, kNumEnvelopes - 1> modEnvParams_{};
    std::array<float, kNumEnvelopes> envAmount_{};
    std::array<LfoSettings, kNumLfos> lfoParams_{};
    std::array<float, kNumLfos> lfoRateMul_{};
    std::array<double, kNumModSeqs> modSeqPhase_{}, modSeqShown_{};
    std::array<float, kNumModSeqs> modSeqValue_{};
    std::array<double, kNumEnvSeqs> envSeqPos_{}, envSeqShown_{}; // units since the note / in the drawing
    std::array<float, kNumEnvSeqs> envSeqValue_{};

    // Env Gate: the envelopes whose gate follows routed sources, their gate state, and per source the last
    // block's gate (rising edges) and step (a new step retriggers)
    unsigned gatedMask_ = 0;
    std::array<bool, kNumEnvelopes> envGateOpen_{};
    std::array<bool, static_cast<size_t>(ModSource::Count)> srcGateOpen_{};
    std::array<int, kNumModSeqs> gateModSeqStep_{};
    std::array<double, kNumModSeqs> gateModSeqPhase_{};
    std::array<std::uint32_t, kNumArpSeqs> gateArpSeqCount_{};
    // Per arp sequencer, the transposition (semitones) of the oscillators on its gated envelopes. It follows the
    // sequencer while it opens this voice and holds otherwise (an arp on another key, a release tail).
    std::array<float, kNumArpSeqs> arpPitch_{};
    bool gateFresh_ = true; // the first block after a key: any open gate triggers
    void resetGates() noexcept {
        envGateOpen_.fill(false);
        srcGateOpen_.fill(false);
        gateModSeqStep_.fill(-1);
        gateModSeqPhase_.fill(0.0);
        gateFresh_ = true;
    }
};

// Polyphonic synth: kNumOscillators 8-slot oscillators (groups of slots sharing a pitch and an amp envelope), their
// slots feeding the voice path's lanes; per oscillator an amp envelope (any of the voice's envelopes). Envelopes and LFOs drive the modulation matrix,
// evaluated every kControlBlock samples.
// Not thread-safe: call everything from the audio thread (construction and prepare excepted).
// Wavetables referenced by the parameters must stay alive while the synth may still read them.
class Synth {
public:
    static constexpr int kMaxVoices = 16;
    static constexpr int kMaxChunk = kControlBlock; // render chunk = modulation step; bounds the per-voice buffers

    Synth();

    void prepare(double sampleRate, int maxBlockSize);
    void reset() noexcept;

    void setParameters(const SynthParameters& p) noexcept;
    // Swaps one mod sequencer's steps between setParameters calls (a pattern change mid-block).
    void setModSeqSteps(int modSeq, const ModSeqPattern& steps) noexcept {
        if (modSeq >= 0 && modSeq < kNumModSeqs)
            params_.modSeq[static_cast<size_t>(modSeq)].steps = steps;
    }

    void noteOn(int note, float velocity) noexcept; // velocity 0..1
    void noteOff(int note) noexcept;
    void allNotesOff() noexcept;
    void setModWheel(float v) noexcept { modWheel_ = std::clamp(v, 0.0f, 1.0f); }
    void setAftertouch(float v) noexcept { aftertouch_ = std::clamp(v, 0.0f, 1.0f); }
    // An arp sequencer's state (see ArpSeq.h): its value as a mod source (semitones / kArpSeqRange), and for
    // its Env Gate routes the gate, the step count (a change retriggers), the transposition and the arp note.
    void setArpSeq(int arpSeq, const ArpSeqOutput& out) noexcept {
        if (arpSeq >= 0 && arpSeq < kNumArpSeqs)
            arpSeq_[static_cast<size_t>(arpSeq)] = out;
    }
    // Host transport at the next render's first sample: playing synced free-running LFOs lock to the beat.
    void setTransport(bool playing, double ppq) noexcept {
        playing_ = playing;
        ppq_ = ppq;
    }

    // Writes (overwrites) the stereo synth output: channel 0 = L, 1 = R, further channels repeat L/R;
    // a single channel gets (L + R) / 2. Samples [start, start + n).
    // With buses (2 * kNumBuses channels: bus 1 L, bus 1 R, bus 2 L, ...) the voice lanes routed to a bus are
    // written (overwritten, master gain applied) there instead; without, they join the main output.
    void render(float* const* channels, int numChannels, int startSample, int numSamples,
                float* const* buses = nullptr) noexcept;

    // Global destinations (applied by the host after the voices). Call beginBlock before rendering a host block;
    // after it, globalOffsetAt gives a global target's summed modulation (knob travel) at a sample of that block
    // (target = index into modPlan().globalTargets; one value per control block).
    void beginBlock() noexcept { frames_ = 0; }
    float globalOffsetAt(int target, int sample) const noexcept;
    // For displays: a matrix route's summed destination modulation as of the last control block, when global;
    // whether the route works at all (see modRouteWorks), and a global LFO's phase and output.
    float globalModOffset(int route) const noexcept;
    bool routeIsGlobal(int route) const noexcept {
        return route >= 0 && route < kMaxModRoutes && plan_.globalRouteOfInput[static_cast<size_t>(route)] >= 0;
    }
    bool routeWorks(int route) const noexcept {
        return route >= 0 && route < kMaxModRoutes && (plan_.routeOfInput[static_cast<size_t>(route)] >= 0 || routeIsGlobal(route));
    }
    double globalLfoPhase(int lfo) const noexcept { return globalLfo_[static_cast<size_t>(lfo)].phase(); }
    float globalLfoValue(int lfo) const noexcept { return globalLfo_[static_cast<size_t>(lfo)].lastValue(); }

    int activeVoiceCount() const noexcept;
    const Voice& voice(int index) const noexcept { return voices_[static_cast<size_t>(index)]; }
    const ModPlan& modPlan() const noexcept { return plan_; }
    double freeLfoPhase(int lfo) const noexcept { return freePhase_[static_cast<size_t>(lfo)]; }
    double freeModSeqPhase(int modSeq) const noexcept { return modSeqFreePhase_[static_cast<size_t>(modSeq)]; }
    double freeEnvSeqPos(int envSeq) const noexcept { return envSeqFreePos_[static_cast<size_t>(envSeq)]; }
    // Swaps one envelope sequencer's drawing between setParameters calls (a pattern change mid-block).
    void setEnvSeqShape(int envSeq, const EnvSeqShape& shape) noexcept {
        if (envSeq >= 0 && envSeq < kNumEnvSeqs)
            params_.envSeq[static_cast<size_t>(envSeq)].shape = shape;
    }

private:
    struct SlotSmoothing {
        float level = 0.0f, index = 0.0f, phase = 0.0f, pan = 0.0f, width = 0.0f;
        std::array<float, kNumWarpStages> warp{};
        const Wavetable* table = nullptr;
    };

    Voice* findVoiceForNote(int note) noexcept;
    void removeHeld(int note) noexcept;

    // Mono: the held keys, newest last, and the one voice playing them
    struct Held {
        int note;
        float velocity;
    };
    std::array<Held, 128> held_{};
    int heldCount_ = 0;
    Voice* monoVoice_ = nullptr;
    float lastNote_ = -1.0f; // the previous note, glide source

    // VCO64 arps (as VCO64Arp latches): the chord. A key pressed while none is held starts a new one; a key pressed
    // while others are held drops the latched notes whose keys are up, then joins. Releasing a key keeps it.
    std::array<bool, 128> pressed_{};
    int pressedCount_ = 0;
    std::array<int, kMaxArpNotes> latch_{};
    int latchCount_ = 0;
    Voice* arpVoice_ = nullptr; // the voice playing the arps: the oldest held one of the chord (none held: the last)
    void latchNote(int note) noexcept;
    void updateArpVoice(VoiceChunk& chunk) noexcept;
    void snapSmoothing() noexcept;
    void updateCurveTables() noexcept;
    void buildModPlan() noexcept;
    // The global sources and routes for one control block starting at `startSample` (fills chunk.globalLfo).
    void modulateGlobal(int n, int startSample, VoiceChunk& chunk) noexcept;
    void triggerGlobalLfos(bool keyWasDown) noexcept;

    std::vector<Voice> voices_; // kMaxVoices; on the heap (a voice is large)
    std::vector<float> scratchL_, scratchR_;
    std::array<std::vector<float>, kNumBuses> busScratchL_, busScratchR_;
    std::array<float*, kNumBuses> busScratchLp_{}, busScratchRp_{};

    SynthParameters params_;
    double sampleRate_ = 48000.0;
    float currentGain_ = 0.0f;
    float gainSmoothCoef_ = 0.0f;
    float slotSmoothCoef_ = 0.0f;
    std::array<std::array<SlotSmoothing, kNumGeneratorSlots>, kNumOscillators> slotSmooth_{};
    std::array<SlotRamps, kNumOscillators> ramps_{};
    std::unique_ptr<CurveTables> curveTables_ = std::make_unique<CurveTables>();
    std::array<std::array<ShaperCurve, kInsertsPerPath>, kNumPaths> builtCurves_{};
    bool curvesBuilt_ = false;
    std::uint64_t noteCounter_ = 0;
    ModPlan plan_;
    std::array<double, kNumLfos> freePhase_{};
    // Global LFOs (LfoSettings::global): one instance each, their settings with last block's modulation
    std::array<Lfo, kNumLfos> globalLfo_;
    std::array<LfoSettings, kNumLfos> globalLfoParams_{};
    std::array<float, kNumLfos> globalLfoRateMul_{};
    std::array<float, kMaxModRoutes> globalSum_{}; // per global target, the last control block's sum
    // This host block's global target sums, one frame per control block: frameStart_[f] = its first sample
    std::vector<float> frameSums_; // maxFrames_ * kMaxModRoutes
    std::vector<int> frameStart_;
    int frames_ = 0, maxFrames_ = 0;
    std::array<double, kNumModSeqs> modSeqFreePhase_{};
    std::array<double, kNumEnvSeqs> envSeqFreePos_{};
    float modWheel_ = 0.0f, aftertouch_ = 0.0f;
    std::array<ArpSeqOutput, kNumArpSeqs> arpSeq_{};
    bool playing_ = false;
    double ppq_ = 0.0;
};

} // namespace moder
