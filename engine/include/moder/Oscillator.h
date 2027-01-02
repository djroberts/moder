#pragma once

#include "moder/AnalogModels.h"
#include "moder/Dx7.h"
#include "moder/Fm.h"
#include "moder/FmChip.h"
#include "moder/Granular.h"
#include "moder/Multisample.h"
#include "moder/Noise.h"
#include "moder/Oversample.h"
#include "moder/PhaseDist.h"
#include "moder/Physical.h"
#include "moder/Spectral.h"
#include "moder/Unison.h"
#include "moder/Vco64.h"
#include "moder/WaveChain.h"
#include "moder/Warp.h"
#include "moder/Wavetable.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <vector>

namespace moder {

constexpr int kNumGeneratorSlots = 8;
constexpr int kMinSlotOctave = -4;
constexpr int kMaxSlotOctave = 4;
constexpr int kNumSlotSemitones = 12; // 0..11 above the octave, tuned in 5-limit just intonation
// Lanes of the voice path (see Lanes.h). A slot feeds any of the voice lanes (bit l = lane l).
constexpr int kNumLanes = 4;
constexpr unsigned kAllLanes = (1u << kNumLanes) - 1u;

// Just-intonation ratio for a slot semitone step. Every ratio is exact and its denominator divides 45, so
// together with the octaves (2^-4..2^4) a slot always repeats within the oscillator's 720-cycle super-cycle.
constexpr std::array<double, kNumSlotSemitones> kJustRatios = {
    1.0, 16.0 / 15.0, 9.0 / 8.0, 6.0 / 5.0, 5.0 / 4.0, 4.0 / 3.0, 45.0 / 32.0, 3.0 / 2.0, 8.0 / 5.0, 5.0 / 3.0, 9.0 / 5.0, 15.0 / 8.0,
};

// What a generator slot plays. table == nullptr or level == 0 -> slot is silent.
struct GeneratorSlot {
    const Wavetable* table = nullptr;
    const AnalogTable* analog = nullptr; // set: play this pitch-banded analog model instead of `table`
                                         // (`table` must still be set, e.g. to the ideal shape)
    float index = 0.0f;      // 0..1 position across the table's frames (morphs between neighbours)
    float level = 0.0f;      // linear gain
    bool muted = false;      // mute / solo: silent output (still feeds later slots as a source)
    float pan = 0.0f;        // -1 (left) .. 1 (right), equal-power balance of the whole slot
    int octave = 0;          // kMinSlotOctave..kMaxSlotOctave, relative to the oscillator
    int semitones = 0;       // 0..11 on top of the octave, just intonation (stays phase-locked, see kJustRatios)
    float phase = 0.0f;      // 0..1 offset, in the slot's own cycle (i.e. after the octave)
    float pulseWidth = 0.0f; // > 0: pulse = table(p) - table(p + width) (use with the saw table), 0 = off
    int unison = 1;          // 1..kMaxUnison voices
    float detuneCents = 0.0f;// outermost unison voices are +- this
    float blend = 1.0f;      // 0..1 level of the detuned voices relative to the centre one(s)
    float spread = 0.0f;     // 0..1 stereo spread of the unison voices
    int stack = 0;           // 0..kMaxStack extra stack pitches (see Unison.h)
    StackInterval stackInterval = StackInterval::Octaves;
    StackDirection stackDirection = StackDirection::Up;
    StackAssign stackAssign = StackAssign::Outward;
    DetuneCurve detuneCurve = DetuneCurve::Linear;
    float phaseRand = 1.0f;  // 0 = unison voices start on the shared phase, 1 = random start phases per note
    WarpStack warp;          // four modifier stages (phase / amplitude / spectral), see Warp.h
    int oversample = 0;      // 0 = auto (from pitch), else 1 (off), 2, 4, 8 or 16: rendering rate multiple while a warp is active
    // Noise: plays a noise source instead of `table` (which must still be non-null so the slot counts as active).
    // Its rate comes from its own clock: the played pitch scaled by noiseKeyTrack, plus the slot's octave and
    // semitones (as plain semitone steps). Unison, phase and pulse width do not apply, nor do the phase and spectral
    // warps; the amplitude warps do (see warpWorksOnNoise).
    bool noise = false;
    NoiseType noiseType = NoiseType::White;
    float noiseTone = 0.0f;     // -1 .. 1, see NoiseSettings
    float noiseKeyTrack = 0.0f; // 0 .. 1
    // FM: plays six FM operators (see Fm.h) instead of `table` (which must still be non-null so the slot counts
    // as active). They follow the slot's octave and semitones; unison and stack play whole detuned copies of the
    // operator set. Phase, pulse width and warps do not apply.
    // Each operator has its own envelope, triggered with the note (SlotOscillator::noteOn / noteOff).
    bool fm = false;
    FmSettings fmSettings;
    // Multisample: plays the regions of an SFZ instrument (see Multisample.h) instead of `table` (which must still
    // be non-null so the slot counts as active). The regions are picked at note start from the played pitch
    // (oscillator and slot transposition included) and the velocity; each runs at its own sample rate and follows
    // the pitch from there (glide, bends). Volume comes from the oscillator's envelope. Unison and stack play
    // detuned / stacked copies of the regions (each with its own playhead); phase, pulse width and warps do not apply.
    const Multisample* multisample = nullptr;
    SamplePlayheads* playheads = nullptr; // optional: where the regions play (for the zone editor)
                                          // (spectral slots report their scan head: region, position 0..1)
    // Spectral: resynthesises an analysed sample (see Spectral.h) instead of `table` (which must still be non-null so
    // the slot counts as active). `index` is the scan Position, the four warp amounts are its macros (warp modes don't
    // apply); unison voices are copies inside the resynthesis. Needs the oscillator's SpectralPool (setSpectralPool).
    const SpectralSource* spectral = nullptr;
    const SpectralSettings* spectralSettings = nullptr; // set with `spectral`; must outlive the render (null: defaults)
    // WaveChain: plays a chain of sample steps (see WaveChain.h) instead of `table` (which must still be non-null so
    // the slot counts as active). `index` picks the start step; unison and stack play detuned copies; the playheads
    // report (step, position in the step 0..1). Phase, pulse width and warps do not apply.
    const WaveChain* waveChain = nullptr;
    const WaveChainSettings* waveChainSettings = nullptr; // set with `waveChain`; must outlive the render
    // Granular: plays a cloud of grains from a sample (see Granular.h) instead of `table` (which must still be non-null
    // so the slot counts as active). `index` is Position, the four warp amounts are its macros (Size, Density, Spray,
    // Chaos; warps don't apply); unison voices are shared out between the grains. The playheads report the scan head
    // (region) and the grains (kGrainHeadTag + region). Needs the oscillator's GranularPool (setGranularPool).
    const GranularSource* granular = nullptr;
    const GranularSettings* granularSettings = nullptr; // set with `granular`; must outlive the render
    // VCO64: plays the C64-style chip oscillator (see Vco64.h) instead of `table` (which must still be non-null so the
    // slot counts as active). Octave / semitones and pulseWidth (> 0: the pulse's width) apply; its unison is its own
    // (Vco64Settings::voices / detuneSemis): the slot's unison, stack, phase and warps do not apply. Oversampled
    // 2x..16x, picked from the pitch at the note start (or at `oversample`).
    bool vco64 = false;
    Vco64Settings vco64Settings;
    // Physical: an exciter driving a resonator (see Physical.h) instead of `table` (which must still be non-null so
    // the slot counts as active). Octave / semitones apply; unison, stack, phase and warps do not. Needs the
    // oscillator's PhysicalPool (setPhysicalPool).
    bool physical = false;
    PhysicalSettings physicalSettings;
    // Phase distortion: two lines of warped cosines with their own 8-step envelopes (see PhaseDist.h) instead of
    // `table` (which must still be non-null so the slot counts as active). Octave / semitones apply; unison, stack,
    // phase and warps do not. pdWarp (-1..1) is added to every DCW (a modulation destination). Oversampled by pitch.
    bool pd = false;
    PdSettings pdSettings;
    float pdWarp = 0.0f;
    std::uint8_t lanes = 1;     // the voice lanes this slot feeds (bit l = lane l; 0 = none)
    std::array<float, kNumLanes> laneGain{1.0f, 1.0f, 1.0f, 1.0f}; // send level into each lane it feeds
};
using GeneratorSlots = std::array<GeneratorSlot, kNumGeneratorSlots>;

// A slot's values for one render chunk. Continuous values ramp start -> end (no zipper noise).
struct SlotRamp {
    const Wavetable* table = nullptr;
    const AnalogTable* analog = nullptr;
    float indexStart = 0.0f, indexEnd = 0.0f;
    float levelStart = 0.0f, levelEnd = 0.0f;
    bool muted = false;
    float panStart = 0.0f, panEnd = 0.0f;
    float phaseStart = 0.0f, phaseEnd = 0.0f;
    float widthStart = 0.0f, widthEnd = 0.0f; // 0 = not a pulse
    int octave = 0;
    int semitones = 0;
    int unison = 1;
    float detuneCents = 0.0f, blend = 1.0f, spread = 0.0f;
    int stack = 0;
    StackInterval stackInterval = StackInterval::Octaves;
    StackDirection stackDirection = StackDirection::Up;
    StackAssign stackAssign = StackAssign::Outward;
    DetuneCurve detuneCurve = DetuneCurve::Linear;
    float phaseRand = 1.0f;
    std::array<WarpMode, kNumWarpStages> warpMode{};
    std::array<float, kNumWarpStages> warpStart{}, warpEnd{}, warpSecond{};
    std::array<int, kNumWarpStages> warpSrc{};
    int oversample = 1;     // as GeneratorSlot::oversample
    bool noise = false;     // as GeneratorSlot::noise
    NoiseType noiseType = NoiseType::White;
    float noiseTone = 0.0f;
    float noiseKeyTrack = 0.0f;
    const FmSettings* fm = nullptr; // set: an FM slot (GeneratorSlot::fm). The values below override its own
    float fmAmount = 1.0f, fmFeedback = 0.0f;   // (the modulation matrix moves them; ramped by the oscillator)
    std::array<float, kNumFmOps> fmLevel{};
    const Multisample* multisample = nullptr; // as GeneratorSlot::multisample
    SamplePlayheads* playheads = nullptr;
    const SpectralSource* spectral = nullptr;            // as GeneratorSlot::spectral
    const SpectralSettings* spectralSettings = nullptr;  // set with `spectral`
    const WaveChain* waveChain = nullptr;                 // as GeneratorSlot::waveChain
    const WaveChainSettings* waveChainSettings = nullptr; // set with `waveChain`
    const GranularSource* granular = nullptr;             // as GeneratorSlot::granular
    const GranularSettings* granularSettings = nullptr;   // set with `granular`
    const Vco64Settings* vco64 = nullptr;                 // set: a VCO64 slot (GeneratorSlot::vco64). The two below override its
    float vcoRingSemis = 7.0f, vcoRingHz = 261.6256f;     // ring pitches (the modulation matrix moves them)
    const PhysicalSettings* physical = nullptr;           // set: a physical slot (GeneratorSlot::physical)
    PhysicalMacros phys;                                  // its macros (the modulation matrix moves them)
    const PdSettings* pd = nullptr;                       // set: a phase distortion slot (GeneratorSlot::pd)
    float pdWarp = 0.0f;                                  // its DCW offset (the modulation matrix moves it)
    std::uint8_t lanes = 1; // as GeneratorSlot::lanes
    std::array<float, kNumLanes> laneGain{1.0f, 1.0f, 1.0f, 1.0f}; // as GeneratorSlot::laneGain

    UnisonSettings unisonSettings() const noexcept {
        UnisonSettings u;
        u.voices = unison;
        u.detuneCents = detuneCents;
        u.blend = blend;
        u.spread = spread;
        u.stack = stack;
        u.interval = stackInterval;
        u.direction = stackDirection;
        u.assign = stackAssign;
        u.curve = detuneCurve;
        return u;
    }
};
using SlotRamps = std::array<SlotRamp, kNumGeneratorSlots>;

// One oscillator with kNumGeneratorSlots generator slots.
//
// Phase: one shared accumulator P counts base cycles over a 720-cycle "super-cycle" (16 * 45), so every
// slot ratio 2^octave * just-ratio(semitones) is an exact multiple of it:
// slot phase = frac(P * 2^octave * ratio + phase).
// All slots (and the centre unison voice of each slot) therefore stay sample-locked to each other.
// Detuned unison voices run their own accumulators at their detuned rate.
class SlotOscillator {
public:
    static constexpr double kSuperCycle = 720.0; // 2^-kMinSlotOctave * 45 (denominators of kJustRatios)

    void prepare(double sampleRate, int maxBlockSize) {
        sampleRate_ = sampleRate;
        ratio_ = BandlimitedTable::aliasFreeRatio(sampleRate);
        const auto n = static_cast<size_t>(maxBlockSize > 0 ? maxBlockSize : 1);
        base_.assign(n, 0.0);
        voicePhase_.assign(n, 0.0);
        panL_.assign(n, 1.0f);
        panR_.assign(n, 1.0f);
        slotL_.assign(n, 0.0f);
        slotR_.assign(n, 0.0f);
        for (auto& v : osBuf_)
            v.assign(n * kMaxOversample, 0.0f);
        decOut_.assign(n, 0.0f);
        for (auto& m : mono_)
            m.assign(n, 0.0f);
        sineTable(); // build the lookup now, not on the audio thread
        (void)vco64::tables(); // likewise the VCO64 DAC / waveform tables
        noiseBuf_.assign(n, 0.0f);
        setNoiseSeed(noiseSeed_);
        scratch_.prepare(static_cast<int>(n));
        for (auto& d : dec_)
            for (auto& c : d)
                c.reset();
        for (auto& f : fm_)
            for (auto& e : f.env)
                e.prepare(sampleRate);
    }

    // Note start / end for the FM operators' envelopes (every slot's, so a slot switched to FM mid-note waits for the next one).
    // Multisample slots pick their regions again at the next chunk.
    void noteOn(float velocity) noexcept {
        velocity_ = std::clamp(velocity, 0.0f, 1.0f);
        for (auto* v : spectral_)
            if (v != nullptr)
                v->noteOn();
        for (auto* c : chain_)
            if (c != nullptr)
                c->noteOn();
        for (auto* g : grain_)
            if (g != nullptr)
                g->noteOn();
        for (auto& m : samples_) {
            m.start = true;
            m.released = false;
        }
        for (auto& f : fm_) {
            for (auto& e : f.env)
                e.noteOn();
            f.dxStart = true;
            f.dxReleased = false;
        }
        for (auto& v : pd_) { // the envelopes start at the next render (a retrigger from where they are)
            v.started = false;
            v.keyUp = false;
            v.released = false;
        }
    }
    void noteOff() noexcept {
        for (auto& m : samples_)
            m.released = true; // loop_sustain regions play on past their loop
        for (auto* c : chain_)
            if (c != nullptr)
                c->noteOff(); // the chain leaves its loop and plays on to the end
        for (auto& f : fm_) {
            for (auto& e : f.env)
                e.noteOff();
            for (auto& e : f.dxEnv)
                e.keyUp();
            for (auto& e : f.chipEnv)
                e.keyOff();
            f.dxPitch.keyUp();
            f.dxReleased = true;
        }
        for (auto& v : pd_)
            v.keyUp = true;
    }
    void resetEnvelopes() noexcept {
        for (auto& f : fm_) {
            for (auto& e : f.env)
                e.reset();
            f.dxReady = false;
        }
        for (auto& v : pd_)
            v.fresh = true;
    }

    void setFrequency(double hz) noexcept { increment_ = hz / sampleRate_; }

    // The held chord for VCO64 slots with their arp on: the notes as semitone offsets from this voice's own note,
    // low to high, and whether this voice plays the arp (one voice does; in the others those slots are silent).
    // count 0 (no key held: a release tail) keeps the last chord and role. Before rendering.
    void setArpChord(const float* offsets, int count, bool owner) noexcept {
        if (count <= 0)
            return;
        chordCount_ = std::min(count, kMaxArpNotes);
        std::copy_n(offsets, chordCount_, chord_.begin());
        arpOwner_ = owner;
    }
    // Takes over another voice's arps (it hands them on: its key is up, this one's is held): the step clock, the
    // chord note, and the VCO64 phases, so the hand-over (a crossfade of the two) doesn't jump.
    void adoptArp(const SlotOscillator& from) noexcept {
        for (size_t si = 0; si < vco_.size(); ++si) {
            auto& to = vco_[si];
            const auto& f = from.vco_[si];
            to.arpPhase = f.arpPhase;
            to.arpIndex = f.arpIndex;
            to.arpDir = f.arpDir;
            to.tablePhase = f.tablePhase;
            to.tableIndex = f.tableIndex;
            to.tableDir = f.tableDir;
            to.tableDone = f.tableDone;
            to.lfsr = f.lfsr;
            to.lfsrFresh = f.lfsrFresh;
            to.voices = f.voices;
            to.phase = f.phase;
            to.ring = f.ring;
            to.dcX = f.dcX;
            to.dcY = f.dcY;
        }
    }

    // Where spectral slots take their per-note state (the voice's; shared by its oscillators). Before rendering.
    void setSpectralPool(SpectralPool* pool) noexcept {
        releaseSpectral();
        spectralPool_ = pool;
    }
    // The spectral state of slot `si` (null: not playing a spectral slot), for tests and displays.
    const SpectralVoice* spectralVoice(size_t si) const noexcept { return spectral_[si]; }

    // Where WaveChain slots take their per-note state (the voice's; shared by its oscillators). Before rendering;
    // without one, WaveChain slots are silent.
    void setWaveChainPool(WaveChainPool* pool) noexcept {
        releaseWaveChains();
        chainPool_ = pool;
    }

    // Where granular slots take their per-note state (the voice's; shared by its oscillators). Before rendering;
    // without one, granular slots are silent.
    void setGranularPool(GranularPool* pool) noexcept {
        releaseGranular();
        grainPool_ = pool;
    }
    // Where physical slots take their per-note state (the voice's; shared by its oscillators). Before rendering;
    // without one, physical slots are silent.
    void setPhysicalPool(PhysicalPool* pool) noexcept {
        releasePhysical();
        physPool_ = pool;
    }
    // The granular state of slot `si` (null: not playing a granular slot), for tests and displays.
    const GranularVoice* granularVoice(size_t si) const noexcept { return grain_[si]; }

    // Seeds the noise slots (each slot gets its own stream). Give every voice a different seed so chords don't
    // play the same noise; a note still always plays the same noise, as it re-seeds on every note start.
    void setNoiseSeed(std::uint32_t seed) noexcept {
        noiseSeed_ = seed;
        for (size_t s = 0; s < noise_.size(); ++s)
            noise_[s].prepare(sampleRate_, 0x2545F491u * (seed + 1u) + 0x9E3779B9u * static_cast<std::uint32_t>(s + 1));
    }

    // Note start: shared phase to 0, unison voices re-seeded.
    void resetPhase() noexcept {
        for (auto& g : noise_)
            g.reset();
        phase_ = 0.0;
        for (auto& s : unison_)
            s.voices = 0;
        autoOs_.fill(1); // auto oversampling is decided again for the new note
        for (auto& slot : adaaPrev_)
            for (auto& voice : slot)
                voice.fill(0.0);
        for (auto& f : fm_) {
            f.voices = 0;
            f.primed = false;
        }
        for (auto& r : physRestart_)
            r = 2; // full restart: silence and excite
        for (auto& v : pd_)
            v.fresh = true;
        for (auto& v : vco_) {
            v.voices = 0;
            v.arpPhase = 0.0;
            v.arpIndex = 0;
            v.arpDir = 1;
            v.arpPrimed = false;
            v.tablePhase = 0.0;
            v.tableIndex = 0;
            v.tableDir = 1;
            v.tableDone = false;
        }
    }
    // The phase distortion state of slot `si`, for tests and displays.
    const PdVoiceState& pdVoice(size_t si) const noexcept { return pd_[si]; }
    // A new note on a sounding voice (mono retrigger): the VCO64 tables back to their first row, nothing else.
    void restartTables() noexcept {
        for (auto& r : physRestart_)
            r = std::max(r, 1); // excite again, the resonator keeps ringing
        for (auto& v : vco_) {
            v.tablePhase = 0.0;
            v.tableIndex = 0;
            v.tableDir = 1;
            v.tableDone = false;
        }
    }
    double phase() const noexcept { return phase_; }
    int maxBlockSize() const noexcept { return static_cast<int>(base_.size()); }

    // Adds the summed slot output to left/right [0..n), whichever lanes the slots feed. n <= maxBlockSize().
    void render(float* left, float* right, int n, const SlotRamps& slots) noexcept {
        std::array<float*, kNumLanes> l, r;
        l.fill(left);
        r.fill(right);
        renderLanes(l.data(), r.data(), n, slots, true);
    }

    // Adds each slot's output to the lanes it feeds: laneL[l] / laneR[l] [0..n) for every bit l of its
    // `lanes`. Returns the lanes that received a sounding slot. `merged`: every lane pointer is the same
    // buffer, a slot is added once (lanes != 0).
    static bool unityGain(const SlotRamp& s, unsigned mask) noexcept {
        for (int lane = 0; lane < kNumLanes; ++lane)
            if ((mask >> lane & 1u) != 0 && s.laneGain[static_cast<size_t>(lane)] != 1.0f)
                return false;
        return true;
    }

    unsigned renderLanes(float* const* laneL, float* const* laneR, int n, const SlotRamps& slots, bool merged = false) noexcept {
        unsigned fed = 0;
        // Shared phase for this chunk
        double p = phase_;
        for (int i = 0; i < n; ++i) {
            base_[static_cast<size_t>(i)] = p;
            p += increment_;
            if (p >= kSuperCycle)
                p -= kSuperCycle;
        }
        const double chunkStart = phase_;
        phase_ = p;

        const float invN = 1.0f / static_cast<float>(n);

        // Slots that other (later) slots use as a modulation source are rendered even at level 0, and
        // leave their output (without level and pan) in mono_ for the stages that read it.
        std::array<bool, kNumGeneratorSlots> isSource{};
        for (size_t sj = 0; sj < slots.size(); ++sj)
            for (size_t w = 0; w < kNumWarpStages; ++w) {
                const int src = slots[sj].warpSrc[w];
                if (warpUsesSource(slots[sj].warpMode[w]) && src >= 0 && static_cast<size_t>(src) < sj)
                    isSource[static_cast<size_t>(src)] = true;
            }
        for (auto& m : mono_)
            std::fill_n(m.begin(), n, 0.0f);

        for (size_t si = 0; si < slots.size(); ++si) {
            const auto& s = slots[si];
            if (s.spectral == nullptr && spectral_[si] != nullptr) { // no longer spectral: give the state back
                if (spectralPool_ != nullptr)
                    spectralPool_->release(spectral_[si]);
                spectral_[si] = nullptr;
            }
            if (s.waveChain == nullptr && chain_[si] != nullptr) { // no longer a chain: give the state back
                if (chainPool_ != nullptr)
                    chainPool_->release(chain_[si]);
                chain_[si] = nullptr;
            }
            if (s.physical == nullptr && phys_[si] != nullptr) { // no longer physical: give the state back
                if (physPool_ != nullptr)
                    physPool_->release(phys_[si]);
                phys_[si] = nullptr;
            }
            if (s.granular == nullptr && grain_[si] != nullptr) { // no longer granular: give the state back
                if (grainPool_ != nullptr)
                    grainPool_->release(grain_[si]);
                grain_[si] = nullptr;
            }
            const unsigned mask = merged ? (s.lanes != 0 ? 1u : 0u) : (s.lanes & kAllLanes);
            const bool sounds = mask != 0 && !s.muted && (s.levelStart > 0.0f || s.levelEnd > 0.0f);
            if (s.table == nullptr || s.table->frames.empty() || (!sounds && !isSource[si])) {
                wasOversampled_[si] = false;
                continue;
            }
            // One lane: straight into it. Several (or none: only a source for later slots): into the
            // slot buffer, added to each lane afterwards.
            const bool direct = sounds && (mask & (mask - 1)) == 0 && (merged || unityGain(s, mask));
            float* left = slotL_.data();
            float* right = slotR_.data();
            if (direct) {
                int lane = 0;
                while ((mask >> lane & 1u) == 0)
                    ++lane;
                left = laneL[lane];
                right = laneR[lane];
            } else {
                std::fill_n(slotL_.begin(), n, 0.0f);
                std::fill_n(slotR_.begin(), n, 0.0f);
            }
            auto spread = [&] {
                if (!sounds)
                    return;
                fed |= mask;
                if (direct)
                    return;
                for (int lane = 0; lane < kNumLanes; ++lane)
                    if ((mask >> lane & 1u) != 0) {
                        const float g = merged ? 1.0f : s.laneGain[static_cast<size_t>(lane)];
                        for (int i = 0; i < n; ++i) {
                            laneL[lane][i] += slotL_[static_cast<size_t>(i)] * g;
                            laneR[lane][i] += slotR_[static_cast<size_t>(i)] * g;
                        }
                    }
            };

            if (s.fm != nullptr) {
                renderFm(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.physical != nullptr) {
                wasOversampled_[si] = false;
                renderPhysical(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.vco64 != nullptr) {
                renderVco64(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.pd != nullptr) {
                renderPd(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.spectral != nullptr) {
                wasOversampled_[si] = false;
                renderSpectral(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.waveChain != nullptr && s.waveChainSettings != nullptr) {
                wasOversampled_[si] = false;
                renderWaveChain(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.granular != nullptr && s.granularSettings != nullptr) {
                wasOversampled_[si] = false;
                renderGranular(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.multisample != nullptr) {
                wasOversampled_[si] = false;
                renderMultisample(si, s, left, right, n, isSource[si]);
                spread();
                continue;
            }

            if (s.noise) {
                // Own clock and stream: no shared phase, unison, phase / spectral warps or oversampling (see GeneratorSlot::noise).
                wasOversampled_[si] = false;
                NoiseSettings ns;
                ns.type = s.noiseType;
                ns.tone = s.noiseTone;
                ns.keyTrack = s.noiseKeyTrack;
                ns.rateSemis = static_cast<double>(std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave) * 12
                                                   + std::clamp(s.semitones, 0, kNumSlotSemitones - 1));
                const double hz = std::max(increment_ * sampleRate_, 1.0e-3);
                const double semis = 12.0 * std::log2(hz / 261.6255653005986); // played pitch relative to C4
                noise_[si].render(ns, semis, noiseBuf_.data(), n);

                // Amplitude warps (see warpWorksOnNoise). Phase-dependent ones (AM, RM, Window) use the oscillator's note phase.
                std::array<WarpMode, kNumWarpStages> nmodes = s.warpMode;
                for (size_t w = 0; w < nmodes.size(); ++w)
                    if (!warpWorksOnNoise(nmodes[w]) || (warpUsesSource(nmodes[w]) && !(s.warpSrc[w] >= 0 && static_cast<size_t>(s.warpSrc[w]) < si)))
                        nmodes[w] = WarpMode::Off;
                std::array<float, kNumWarpStages> dWarpN{}, amtN = s.warpStart;
                for (size_t w = 0; w < dWarpN.size(); ++w)
                    dWarpN[w] = (s.warpEnd[w] - s.warpStart[w]) * invN;
                StageSet nset;
                nset.prepare(nmodes, amtN, s.warpSecond, s.warpSrc);
                const bool nWarped = nset.nAmp > 0;
                auto& adaaN = adaaPrev_[si][0];

                const float dLevelN = (s.levelEnd - s.levelStart) * invN;
                const float dPanN = (s.panEnd - s.panStart) * invN;
                for (int i = 0; i < n; ++i) {
                    float x = noiseBuf_[static_cast<size_t>(i)];
                    const float fi = static_cast<float>(i);
                    if (nWarped) {
                        for (size_t w = 0; w < amtN.size(); ++w)
                            amtN[w] = s.warpStart[w] + dWarpN[w] * fi;
                        nset.prepare(nmodes, amtN, s.warpSecond, s.warpSrc);
                        AmpCoeffs::Ctx ctx;
                        ctx.xu = base_[static_cast<size_t>(i)];
                        ctx.ph = ctx.xu - std::floor(ctx.xu);
                        ctx.noise = nset.needNoise ? static_cast<float>(2.0 * nextRandom() - 1.0) : 0.0f;
                        for (int ka = 0; ka < nset.nAmp; ++ka) {
                            const auto& st = nset.amp[static_cast<size_t>(ka)];
                            if (st.isShaper()) {
                                x = static_cast<float>(st.shape(static_cast<double>(x), adaaN[static_cast<size_t>(ka)]));
                                continue;
                            }
                            if (warpUsesSource(st.mode)) {
                                ctx.mod = mono_[static_cast<size_t>(st.src)][static_cast<size_t>(i)];
                                ctx.shape = slots[static_cast<size_t>(st.src)].table;
                            }
                            x = st.apply(x, ctx);
                        }
                    }
                    const float gain = s.levelStart + dLevelN * fi;
                    const float pan = std::clamp(s.panStart + dPanN * fi, -1.0f, 1.0f);
                    left[i] += x * gain * std::sqrt(1.0f - pan);
                    right[i] += x * gain * std::sqrt(1.0f + pan);
                    if (isSource[si])
                        mono_[si][static_cast<size_t>(i)] += x;
                }
                spread();
                continue;
            }

            const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
            const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
            const double octMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
            const auto& frames = s.table->frames;
            const float lastFrame = static_cast<float>(frames.size() - 1);

            std::array<UnisonVoice, kMaxUnison> layout;
            const int voices = layoutUnison(s.unisonSettings(), layout);

            auto& state = unison_[si];
            if (state.voices != voices) {
                // (Re)seed: each voice starts phaseRand * (random part of its own cycle) away from the shared phase
                for (int k = 0; k < kMaxUnison; ++k) {
                    const double u = nextRandom();
                    const double cycle = octMul * (k < voices ? layout[static_cast<size_t>(k)].rate : 1.0);
                    state.phase[static_cast<size_t>(k)] =
                        std::fmod(chunkStart + std::clamp(static_cast<double>(s.phaseRand), 0.0, 1.0) * u / cycle, kSuperCycle);
                }
                state.voices = voices;
            }
            const float dLevel = (s.levelEnd - s.levelStart) * invN;
            const float dIndex = (s.indexEnd - s.indexStart) * invN;
            const float dPhase = (s.phaseEnd - s.phaseStart) * invN;
            const float dWidth = (s.widthEnd - s.widthStart) * invN;
            // A slot with any warp on renders `os` times oversampled and is decimated afterwards: a warp
            // makes harmonics (sync steps, bend / skew kinks) that no mip level can band-limit, and
            // oversampling moves the folding well away from the audible band.
            // (a cross-slot stage whose source isn't an earlier slot does nothing)
            std::array<WarpMode, kNumWarpStages> modes = s.warpMode;
            for (size_t w = 0; w < modes.size(); ++w)
                if (warpUsesSource(modes[w]) && !(s.warpSrc[w] >= 0 && static_cast<size_t>(s.warpSrc[w]) < si))
                    modes[w] = WarpMode::Off;
            std::array<float, kNumWarpStages> dWarp{}, stageAmt = s.warpStart;
            StageSet set;
            set.prepare(modes, stageAmt, s.warpSecond, s.warpSrc);
            const int activeStages = set.nPhase + set.nAmp;
            for (size_t w = 0; w < dWarp.size(); ++w)
                dWarp[w] = (s.warpEnd[w] - s.warpStart[w]) * invN;
            const bool warped = activeStages > 0;
            int os = 1;
            if (warped) {
                if (s.oversample > 0) {
                    os = std::clamp(s.oversample, 1, kMaxOversample);
                } else {
                    // Auto: from the highest pitch this slot plays. The factor is fixed for the life of a
                    // note and may only go up (a pitch bend / glide must not make it flip back and forth,
                    // and every change resets the decimator).
                    double maxRate = 1.0;
                    for (int k = 0; k < voices; ++k)
                        maxRate = std::max(maxRate, layout[static_cast<size_t>(k)].rate);
                    const int wanted = autoOversample(increment_ * octMul * maxRate * sampleRate_, activeStages);
                    autoOs_[si] = std::max(autoOs_[si], wanted);
                    os = autoOs_[si];
                }
            }
            const double osInv = 1.0 / os;
            const double warpMul = warped ? WarpStack{modes, s.warpEnd, s.warpSecond, s.warpSrc}.slope(s.warpStart) : 1.0;
            const double ratioEff = os > 1 ? BandlimitedTable::aliasFreeRatio(sampleRate_ * os) * os : ratio_; // in 1x increments
            double delay = 0.0;
            float* outL = left;
            float* outR = right;
            if (os > 1) {
                for (auto& c : dec_[si]) {
                    if (!wasOversampled_[si])
                        c.reset(); // coming from a chunk that didn't use it: its history is stale
                    c.setFactor(os);
                }
                delay = dec_[si][0].delay();
                std::fill_n(osBuf_[0].begin(), n * os, 0.0f);
                std::fill_n(osBuf_[1].begin(), n * os, 0.0f);
                outL = osBuf_[0].data();
                outR = osBuf_[1].data();
            }
            wasOversampled_[si] = os > 1;
            const bool pulse = s.widthStart > 0.0f || s.widthEnd > 0.0f;

            // Slot pan: equal-power balance (centre = unity on both sides), on top of the unison spread
            const float dPan = (s.panEnd - s.panStart) * invN;
            for (int i = 0; i < n; ++i) {
                const float pan = std::clamp(s.panStart + dPan * static_cast<float>(i), -1.0f, 1.0f);
                panL_[static_cast<size_t>(i)] = std::sqrt(1.0f - pan);
                panR_[static_cast<size_t>(i)] = std::sqrt(1.0f + pan);
            }

            // Per voice: mip level (and analog bands) for that voice's own pitch, so stacked voices
            // don't band-limit the lower ones.
            int levelIndex = 0;
            const BandlimitedTable::Level* bandA = nullptr;
            const BandlimitedTable::Level* bandB = nullptr;
            float bandFrac = 0.0f;
            auto readAt = [&](double ph, float idx) {
                if (bandA != nullptr) {
                    const float va = bandA->read(ph);
                    return bandFrac > 0.0f ? va + (bandB->read(ph) - va) * bandFrac : va;
                }
                if (frames.size() == 1)
                    return frames.front().level(levelIndex).read(ph);
                const float pos = std::clamp(idx, 0.0f, 1.0f) * lastFrame;
                const int a = static_cast<int>(pos);
                const int b = std::min(a + 1, static_cast<int>(lastFrame));
                const float frac = pos - static_cast<float>(a);
                const float va = frames[static_cast<size_t>(a)].level(levelIndex).read(ph);
                return frac > 0.0f ? va + (frames[static_cast<size_t>(b)].level(levelIndex).read(ph) - va) * frac : va;
            };

            for (int k = 0; k < voices; ++k) {
                const auto ks = static_cast<size_t>(k);
                const auto& voice = layout[ks];

                // A voice whose fundamental can't be played alias-free is muted (its accumulator still runs).
                const double voiceInc = increment_ * octMul * voice.rate;
                const bool audible = voiceInc <= ratio_;
                if (audible) {
                    levelIndex = frames.front().levelFor(voiceInc * warpMul, ratioEff);
                    if (s.analog != nullptr) {
                        const auto pos = AnalogTable::bandFor(voiceInc * sampleRate_);
                        const auto& ta = s.analog->bands[static_cast<size_t>(pos.index)];
                        const auto& tb = s.analog->bands[static_cast<size_t>(std::min(pos.index + 1, AnalogTable::kBands - 1))];
                        bandA = &ta.level(ta.levelFor(voiceInc * warpMul, ratioEff));
                        bandB = &tb.level(tb.levelFor(voiceInc * warpMul, ratioEff));
                        bandFrac = pos.frac;
                    }
                }

                // Accumulated (super-cycle) phase of this voice for each sample
                if (voice.centre) {
                    std::copy_n(base_.begin(), n, voicePhase_.begin());
                } else {
                    double q = state.phase[ks];
                    const double inc = increment_ * voice.rate;
                    for (int i = 0; i < n; ++i) {
                        voicePhase_[static_cast<size_t>(i)] = q;
                        q += inc;
                        if (q >= kSuperCycle)
                            q -= kSuperCycle;
                    }
                    state.phase[ks] = q;
                }

                if (!audible)
                    continue;
                const float gl = voice.gainL, gr = voice.gainR;
                const double vinc = increment_ * voice.rate; // super-cycle phase per (1x) sample
                const float monoGain = 0.5f * (gl + gr);
                auto& adaa = adaaPrev_[si][ks];
                for (int i = 0; i < n; ++i) {
                    const float fi = static_cast<float>(i);
                    const float idx = s.indexStart + dIndex * fi;
                    const double phaseOff = static_cast<double>(s.phaseStart + dPhase * fi);
                    const double width = static_cast<double>(s.widthStart + dWidth * fi);
                    if (warped) {
                        for (size_t w = 0; w < dWarp.size(); ++w)
                            stageAmt[w] = s.warpStart[w] + dWarp[w] * fi;
                        set.prepare(modes, stageAmt, s.warpSecond, s.warpSrc); // once per output sample
                    }
                    const float gain = s.levelStart + dLevel * fi;
                    const float mixL = gain * gl * panL_[static_cast<size_t>(i)];
                    const float mixR = gain * gr * panR_[static_cast<size_t>(i)];
                    const double vp = voicePhase_[static_cast<size_t>(i)];
                    float monoAcc = 0.0f;
                    for (int j = 0; j < os; ++j) {
                        // (the decimator's group delay is cancelled by running the phase ahead)
                        const double xu = (vp + vinc * (j * osInv + delay)) * octMul + phaseOff;
                        const double ph = xu - std::floor(xu);
                        float v;
                        if (!warped) {
                            v = readAt(ph, idx);
                            if (pulse) {
                                double ph2 = ph + width;
                                ph2 -= std::floor(ph2);
                                v -= readAt(ph2, idx);
                            }
                        } else {
                            const float noise = set.needNoise ? static_cast<float>(2.0 * nextRandom() - 1.0) : 0.0f;
                            const float jFrac = static_cast<float>(j * osInv);
                            auto readQ = [&](double pq) { return readAt(pq, idx); };
                            auto modAt = [&](int src) { // another slot's output, interpolated up to this rate
                                const auto& m = mono_[static_cast<size_t>(src)];
                                const float a0 = m[static_cast<size_t>(i)], a1 = m[static_cast<size_t>(std::min(i + 1, n - 1))];
                                return a0 + (a1 - a0) * jFrac;
                            };
                            auto phaseChain = [&](double p0) {
                                double q = p0;
                                for (int st_i = 0; st_i < set.nPhase; ++st_i) {
                                    const auto& st = set.phase[static_cast<size_t>(st_i)];
                                    q = st.apply(q, readQ, static_cast<double>(noise), warpUsesSource(st.mode) ? static_cast<double>(modAt(st.src)) : 0.0);
                                }
                                return q;
                            };
                            v = readAt(phaseChain(ph), idx);
                            if (pulse) {
                                double ph2 = ph + width;
                                ph2 -= std::floor(ph2);
                                v -= readAt(phaseChain(ph2), idx);
                            }
                            if (set.nAmp > 0) {
                                AmpCoeffs::Ctx ctx;
                                ctx.xu = xu;
                                ctx.ph = ph;
                                ctx.noise = noise;
                                for (int ka = 0; ka < set.nAmp; ++ka) {
                                    const auto& st = set.amp[static_cast<size_t>(ka)];
                                    if (st.isShaper()) {
                                        v = static_cast<float>(st.shape(static_cast<double>(v), adaa[static_cast<size_t>(ka)]));
                                        continue;
                                    }
                                    if (st.mode == WarpMode::Sub) {
                                        const double sp = xu * st.k2;
                                        ctx.sub = readAt(sp - std::floor(sp), idx);
                                    } else if (warpUsesSource(st.mode)) {
                                        ctx.mod = modAt(st.src);
                                        ctx.shape = slots[static_cast<size_t>(st.src)].table;
                                    }
                                    v = st.apply(v, ctx);
                                }
                            }
                        }
                        outL[i * os + j] += v * mixL;
                        outR[i * os + j] += v * mixR;
                        monoAcc += v;
                    }
                    if (isSource[si])
                        mono_[si][static_cast<size_t>(i)] += monoAcc * static_cast<float>(osInv) * monoGain;
                }
            }

            if (os > 1) {
                auto& d = dec_[si];
                d[0].process(osBuf_[0].data(), decOut_.data(), n, scratch_);
                for (int i = 0; i < n; ++i)
                    left[i] += decOut_[static_cast<size_t>(i)];
                d[1].process(osBuf_[1].data(), decOut_.data(), n, scratch_);
                for (int i = 0; i < n; ++i)
                    right[i] += decOut_[static_cast<size_t>(i)];
            }
            spread();
        }
        return fed;
    }

private:
    struct UnisonState {
        std::array<double, kMaxUnison> phase{};
        int voices = 0; // 0 = needs seeding
    };

    // An FM slot's per-note state.
    struct FmVoice {                           // one unison / stack copy of the operator set
        std::array<double, kNumFmOps> phase{}; // turns, 0..1
        std::array<float, kNumFmOps> out{};    // the operators' last outputs
        std::array<float, kNumFmOps> prev{};   // and the ones before (self-feedback averages the two)
    };
    struct FmState {
        std::array<FmVoice, kMaxUnison> voice{};
        int voices = 0;                        // 0 = needs seeding (note start)
        std::array<AhdsrEnvelope, kNumFmOps> env{};
        bool primed = false;                   // false: the next chunk starts its ramps at their end
        float amount = 0.0f, feedback = 0.0f;  // last chunk's values (ramp starts)
        std::array<float, kNumFmOps> level{};
        // DX7 mode (FmSettings::dx): the DX7's envelopes, pitch envelope and LFO, set up at the note's first chunk
        std::array<dx7::Envelope, kNumFmOps> dxEnv{};
        dx7::PitchEnvelope dxPitch;
        dx7::Lfo dxLfo;
        bool dxStart = false;    // a note started: (re)initialise at the next chunk
        bool dxReady = false;    // initialised for the current note
        bool dxReleased = false; // the note was released before (or since) the setup
        // Chip models (voice mode, FmChipModel other than Classic6): the chip envelopes and LFO
        std::array<fmchip::Envelope, kNumFmOps> chipEnv{};
        fmchip::Lfo chipLfo;
        std::array<int, kNumFmOps> chipLevel{}; // per operator: total level + key scaling attenuation
        std::array<double, kNumFmOps> chipDtHz{}; // DT1 offsets
        int chipMidi = 60;
        std::uint32_t chipRnd = 0x1234567u;
    };

public:
    static constexpr int kMaxSampleLayers = 16; // regions one multisample slot plays at once
private:
    // A multisample slot's playing regions.
    struct SamplePlayer {
        size_t index = 0; // of its region in the Multisample
        std::array<double, kMaxUnison> pos{}; // frames into the sample, per unison / stack voice
        std::array<bool, kMaxUnison> done{};
        float gainL = 1.0f, gainR = 1.0f;
    };
    struct SampleState {
        std::array<SamplePlayer, kMaxSampleLayers> player{};
        int count = 0;
        const Multisample* set = nullptr; // what the players point into (a new set restarts them, unless it has as many regions)
        size_t regionCount = 0;
        bool start = true;                // a note started: pick the regions at the next chunk
        bool released = false;
        int voices = 0;                   // unison / stack voices the playheads are set up for
    };

    void setSampleGains(SamplePlayer& p, const SampleRegion& r) const noexcept {
        const float v = static_cast<float>(std::clamp(static_cast<int>(std::lround(velocity_ * 127.0f)), 1, 127)) / 127.0f;
        const float g = r.gain * (1.0f - r.velTrack + r.velTrack * v * v);
        p.gainL = g * std::sqrt(1.0f - r.pan);
        p.gainR = g * std::sqrt(1.0f + r.pan);
    }

    // Adds a multisample slot's output (see GeneratorSlot::multisample) to left / right; with `source`, its unpanned output to mono_.
    void renderMultisample(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        auto& st = samples_[si];
        const auto& ms = *s.multisample;
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double octMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        const double hz = std::max(increment_ * sampleRate_ * octMul, 1.0e-3);
        const double played = 69.0 + 12.0 * std::log2(hz / 440.0); // fractional MIDI note

        std::array<UnisonVoice, kMaxUnison> layout;
        const int voices = layoutUnison(s.unisonSettings(), layout);
        if (!st.start && st.set != &ms && st.set != nullptr && st.regionCount == ms.regions.size()) {
            // The same map edited (a zone editor change): keep the notes playing, re-read their regions
            st.set = &ms;
            st.regionCount = ms.regions.size();
            int kept = 0;
            for (int k = 0; k < st.count; ++k) {
                auto p = st.player[static_cast<size_t>(k)];
                const auto& r = ms.regions[p.index];
                if (r.sample < 0)
                    continue;
                for (auto& x : p.pos)
                    x = std::clamp(x, static_cast<double>(r.start), static_cast<double>(r.end) + 1.0);
                setSampleGains(p, r);
                st.player[static_cast<size_t>(kept++)] = p;
            }
            st.count = kept;
        }
        if (st.start || st.set != &ms) {
            st.start = false;
            st.regionCount = ms.regions.size();
            st.voices = voices;
            st.set = &ms;
            st.count = 0;
            const int key = std::clamp(static_cast<int>(std::lround(played)), 0, 127);
            const int vel = std::clamp(static_cast<int>(std::lround(velocity_ * 127.0f)), 1, 127);
            for (size_t ri = 0; ri < ms.regions.size(); ++ri) {
                const auto& r = ms.regions[ri];
                if (r.sample < 0 || !r.matches(key, vel) || st.count >= kMaxSampleLayers)
                    continue;
                auto& p = st.player[static_cast<size_t>(st.count++)];
                p.index = ri;
                p.pos.fill(static_cast<double>(r.start));
                p.done.fill(false);
                setSampleGains(p, r);
            }
        }

        const float invN = 1.0f / static_cast<float>(n);
        const float dLevel = (s.levelEnd - s.levelStart) * invN;
        const float dPan = (s.panEnd - s.panStart) * invN;
        for (int i = 0; i < n; ++i) {
            const float pan = std::clamp(s.panStart + dPan * static_cast<float>(i), -1.0f, 1.0f);
            const float gain = s.levelStart + dLevel * static_cast<float>(i);
            panL_[static_cast<size_t>(i)] = gain * std::sqrt(1.0f - pan);
            panR_[static_cast<size_t>(i)] = gain * std::sqrt(1.0f + pan);
        }

        if (voices != st.voices) { // unison changed mid-note: new voices start where the first one is
            for (int k = 0; k < st.count; ++k) {
                auto& p = st.player[static_cast<size_t>(k)];
                for (int v = st.voices; v < voices; ++v) {
                    p.pos[static_cast<size_t>(v)] = p.pos[0];
                    p.done[static_cast<size_t>(v)] = p.done[0];
                }
            }
            st.voices = voices;
        }

        for (int kv = 0; kv < st.count * voices; ++kv) { // every region, in every unison / stack voice
            const int vi = kv % voices;
            auto& p = st.player[static_cast<size_t>(kv / voices)];
            const auto& voice = layout[static_cast<size_t>(vi)];
            auto& pos = p.pos[static_cast<size_t>(vi)];
            if (p.done[static_cast<size_t>(vi)])
                continue;
            if (p.index >= ms.regions.size() || ms.regions[p.index].sample < 0)
                continue;
            const auto& r = ms.regions[p.index]; // by index: never a region of a freed set
            const auto& b = *ms.samples[static_cast<size_t>(r.sample)];
            const double semis = (played - static_cast<double>(r.keyCenter)) * static_cast<double>(r.keyTrack) + static_cast<double>(r.tuneCents) / 100.0;
            const double rate = std::exp2(semis / 12.0) * voice.rate * b.sampleRate / sampleRate_;
            const bool looping = r.loops() && !(r.loop == SampleLoop::Sustain && st.released);
            const double loopLen = static_cast<double>(r.loopEnd - r.loopStart + 1);
            const double xfLen = static_cast<double>(r.crossfade);
            const double xfStart = r.crossfade > 0 ? static_cast<double>(r.loopEnd) + 1.0 - xfLen : 1.0e300;
            const float* dl = b.left.data();
            const float* dr = b.stereo() ? b.right.data() : dl;
            // A frame of the sample; past the loop end it wraps into the loop while looping, else it holds the ends
            auto at = [&](const float* d, int idx) {
                if (looping && idx > r.loopEnd)
                    idx -= r.loopEnd - r.loopStart + 1;
                return d[std::clamp(idx, r.start, r.end)];
            };
            auto hermite = [&](const float* d, int i0, float t) {
                const float xm = at(d, i0 - 1), x0 = at(d, i0), x1 = at(d, i0 + 1), x2 = at(d, i0 + 2);
                const float c1 = 0.5f * (x1 - xm);
                const float c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                const float c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
                return ((c3 * t + c2) * t + c1) * t + x0;
            };
            for (int i = 0; i < n; ++i) {
                if (looping) {
                    while (pos >= static_cast<double>(r.loopEnd) + 1.0)
                        pos -= loopLen;
                } else if (pos > static_cast<double>(r.end)) {
                    p.done[static_cast<size_t>(vi)] = true;
                    break;
                }
                const int i0 = static_cast<int>(pos);
                const float t = static_cast<float>(pos - static_cast<double>(i0));
                float vl = hermite(dl, i0, t);
                float vr = dr != dl ? hermite(dr, i0, t) : vl;
                if (looping && pos >= xfStart) {
                    // Loop crossfade: fade (equal power) into the audio one loop length back, which runs on into loopStart
                    const double back = pos - loopLen;
                    const int j0 = static_cast<int>(back);
                    const float u = static_cast<float>(back - static_cast<double>(j0));
                    const float x = static_cast<float>((pos - xfStart) / xfLen);
                    const float out = std::cos(x * 1.5707963f), in = std::sin(x * 1.5707963f);
                    const float bl = hermite(dl, j0, u);
                    vl = vl * out + bl * in;
                    vr = dr != dl ? vr * out + hermite(dr, j0, u) * in : vl;
                }
                const float l = vl * p.gainL * voice.gainL;
                const float rr = vr * p.gainR * voice.gainR;
                left[i] += l * panL_[static_cast<size_t>(i)];
                right[i] += rr * panR_[static_cast<size_t>(i)];
                if (source)
                    mono_[si][static_cast<size_t>(i)] += 0.5f * (l + rr);
                pos += rate;
            }
            if (s.playheads != nullptr && vi == 0 && !p.done[0]) {
                double shown = pos; // wrapped the way the next chunk will play it
                if (looping)
                    while (shown >= static_cast<double>(r.loopEnd) + 1.0)
                        shown -= loopLen;
                s.playheads->report(r.sample, shown, rate * sampleRate_);
            }
        }
    }

    // Adds a WaveChain slot's output (see GeneratorSlot::waveChain) to left / right; with `source`, its unpanned output to mono_.
    void renderWaveChain(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double octMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        const double hz = std::max(increment_ * sampleRate_ * octMul, 1.0e-3);
        std::array<UnisonVoice, kMaxUnison> layout;
        WaveChainChunk c;
        c.voices = layoutUnison(s.unisonSettings(), layout);
        c.layout = layout.data();
        c.playedNote = 69.0 + 12.0 * std::log2(hz / 440.0);
        c.sampleRate = sampleRate_;
        c.velocity = velocity_;
        c.levelStart = s.levelStart;
        c.levelEnd = s.levelEnd;
        c.panStart = s.panStart;
        c.panEnd = s.panEnd;
        c.position = s.indexStart;
        for (size_t m = 0; m < c.macros.size(); ++m)
            c.macros[m] = s.warpEnd[m]; // the warp amounts are the chain's macros (Rate, Wave, Start, X-Fade)
        auto*& v = chain_[si];
        if (v == nullptr && (chainPool_ == nullptr || (v = chainPool_->claim()) == nullptr))
            return; // no state free: this voice can't play another WaveChain slot
        v->render(*s.waveChain, *s.waveChainSettings, c, left, right, source ? mono_[si].data() : nullptr, n);
        if (s.playheads != nullptr && v->step() >= 0)
            s.playheads->report(v->step(), v->stepPosition(), 1.0 / std::max(v->stepLength(), 1.0e-3));
    }

    // Adds a granular slot's output (see GeneratorSlot::granular) to left / right; with `source`, its unpanned output to mono_.
    void renderGranular(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double octMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        const double hz = std::max(increment_ * sampleRate_ * octMul, 1.0e-3);
        std::array<UnisonVoice, kMaxUnison> layout;
        GranularChunk c;
        c.voices = layoutUnison(s.unisonSettings(), layout);
        c.layout = layout.data();
        c.playedNote = 69.0 + 12.0 * std::log2(hz / 440.0);
        c.sampleRate = sampleRate_;
        c.velocity = velocity_;
        c.posStart = s.indexStart;
        c.posEnd = s.indexEnd;
        c.levelStart = s.levelStart;
        c.levelEnd = s.levelEnd;
        c.panStart = s.panStart;
        c.panEnd = s.panEnd;
        for (size_t m = 0; m < c.macros.size(); ++m)
            c.macros[m] = s.warpEnd[m];
        auto*& v = grain_[si];
        if (v == nullptr && (grainPool_ == nullptr || (v = grainPool_->claim()) == nullptr))
            return; // no state free: this voice can't play another granular slot
        v->render(*s.granular, *s.granularSettings, c, left, right, source ? mono_[si].data() : nullptr, n);
        if (s.playheads != nullptr && v->region() >= 0) {
            s.playheads->report(v->region(), v->position(), v->positionSpeed());
            std::array<GranularVoice::GrainView, 24> gv;
            const int count = v->grains(gv.data(), static_cast<int>(gv.size()));
            for (int k = 0; k < count; ++k)
                s.playheads->report(kGrainHeadTag + v->region(), gv[static_cast<size_t>(k)].position, gv[static_cast<size_t>(k)].phase);
        }
    }

    void renderPhysical(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double hz = increment_ * sampleRate_ * std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        auto*& v = phys_[si];
        if (v == nullptr) {
            if (physPool_ == nullptr || (v = physPool_->claim()) == nullptr)
                return; // no state free: this voice can't play another physical slot
            physRestart_[si] = 0; // (claimed fresh: already restarted)
        }
        if (physRestart_[si] != 0) {
            v->restart(physRestart_[si] == 1);
            physRestart_[si] = 0;
        }
        v->render(*s.physical, s.phys, hz, sampleRate_, velocity_, s.levelStart, s.levelEnd, s.panStart, s.panEnd, left, right,
                  source ? mono_[si].data() : nullptr, n);
    }

    void releasePhysical() noexcept {
        for (auto*& v : phys_) {
            if (v != nullptr && physPool_ != nullptr)
                physPool_->release(v);
            v = nullptr;
        }
    }

    void releaseGranular() noexcept {
        for (auto*& v : grain_) {
            if (v != nullptr && grainPool_ != nullptr)
                grainPool_->release(v);
            v = nullptr;
        }
    }

    void releaseWaveChains() noexcept {
        for (auto*& v : chain_) {
            if (v != nullptr && chainPool_ != nullptr)
                chainPool_->release(v);
            v = nullptr;
        }
    }

    void releaseSpectral() noexcept {
        for (auto*& v : spectral_) {
            if (v != nullptr && spectralPool_ != nullptr)
                spectralPool_->release(v);
            v = nullptr;
        }
    }

    // Adds a spectral slot's output (see GeneratorSlot::spectral) to left / right; with `source`, its unpanned output to mono_.
    void renderSpectral(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        auto*& v = spectral_[si];
        if (v == nullptr) {
            if (spectralPool_ == nullptr || (v = spectralPool_->claim()) == nullptr)
                return; // no state free: this voice can't play another spectral slot
        }
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double octMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        std::array<UnisonVoice, kMaxUnison> layout;
        SpectralChunk c;
        c.voices = layoutUnison(s.unisonSettings(), layout);
        c.layout = layout.data();
        c.playedHz = std::max(increment_ * sampleRate_ * octMul, 1.0e-3);
        c.sampleRate = sampleRate_;
        c.velocity = velocity_;
        c.posStart = s.indexStart;
        c.posEnd = s.indexEnd;
        c.levelStart = s.levelStart;
        c.levelEnd = s.levelEnd;
        c.panStart = s.panStart;
        c.panEnd = s.panEnd;
        for (size_t m = 0; m < c.macros.size(); ++m)
            c.macros[m] = s.warpEnd[m];
        static const SpectralSettings kDefaults{};
        v->render(*s.spectral, s.spectralSettings != nullptr ? *s.spectralSettings : kDefaults, c, *spectralPool_, left, right,
                  source ? mono_[si].data() : nullptr, n);
        if (s.playheads != nullptr && v->region() >= 0)
            s.playheads->report(v->region(), v->position(), v->positionSpeed());
    }

    // DX7 mode note setup: key and velocity scaling, envelopes, LFO. `baseHz`: the transposed slot pitch.
    // A retrigger (the note restarts while the voice still sounds) keeps the envelopes' current levels.
    void dxNoteStart(FmState& st, const FmSettings& fs, double baseHz) noexcept {
        const bool retrigger = st.dxReady;
        const int midinote = std::clamp(static_cast<int>(std::lround(69.0 + 12.0 * std::log2(std::max(baseHz, 1.0) / 440.0))), 0, 127);
        const int vel = std::clamp(static_cast<int>(std::lround(velocity_ * 127.0f)), 0, 127);
        for (size_t k = 0; k < static_cast<size_t>(kNumFmOps); ++k) {
            const auto& d = fs.ops[k].dx;
            const int ol = dx7::operatorOutLevel(d.outputLevel, midinote, vel, d.breakPoint, d.leftDepth, d.rightDepth,
                                                 d.leftCurve, d.rightCurve, d.velSens);
            st.dxEnv[k].init(d.rate, d.level, ol, dx7::scaleRate(midinote, d.rateScale), sampleRate_, retrigger);
        }
        const auto& x = fs.dx;
        if (x.model != FmChipModel::Classic6) {
            const int kc = fmchip::keyCode(midinote);
            st.chipMidi = midinote;
            for (size_t k = 0; k < static_cast<size_t>(kNumFmOps); ++k) {
                const auto& c = fs.ops[k].chip;
                st.chipEnv[k].init(c, x.model, kc, sampleRate_, retrigger);
                st.chipLevel[k] = fmchip::levelAttenuation(c, x.model, midinote);
                st.chipDtHz[k] = fmchip::dt1Hz(x.model, c.dt1, kc);
            }
            st.chipLfo.set(x.chip, x.model, sampleRate_);
            if (st.dxReleased)
                for (auto& e : st.chipEnv)
                    e.keyOff();
        }
        st.dxPitch.init(x.pitchRate, x.pitchLevel, sampleRate_, retrigger);
        st.dxLfo.set(x.lfoSpeed, x.lfoDelay, x.lfoWave, x.lfoSync, sampleRate_);
        st.dxLfo.keyDown(nextRandom());
        if (st.dxReleased) {
            for (auto& e : st.dxEnv)
                e.keyUp();
            st.dxPitch.keyUp();
        }
        st.dxStart = false;
        st.dxReady = true;
    }

    // Adds an FM slot's output (see GeneratorSlot::fm) to left / right; with `source`, its unpanned output to mono_.
    void renderFm(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const FmSettings& fs = *s.fm;
        auto& st = fm_[si];
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double slotInc = increment_ * std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        const double octFromC4 = std::log2(std::max(slotInc * sampleRate_, 1.0e-3) / 261.6255653005986);
        constexpr auto kOps = static_cast<size_t>(kNumFmOps);
        const bool dx = fs.dx.on;
        const FmChipModel model = dx ? fs.dx.model : FmChipModel::Classic6;
        const bool chip = model != FmChipModel::Classic6 && model < FmChipModel::kCount;
        const bool pcWaves = model == FmChipModel::Pc;
        const double dxInc = slotInc * std::exp2(static_cast<double>(fs.dx.transpose) / 12.0); // the DX7's transposed note
        // A DX7 note restarting on a voice that still sounds keeps its phases and last outputs too (no step)
        const bool dxRetrigger = dx && st.dxStart && st.dxReady;
        if (dx && (st.dxStart || !st.dxReady))
            dxNoteStart(st, fs, dxInc * sampleRate_);

        // Unison / stack: every voice is a whole copy of the operators at its own rate
        std::array<UnisonVoice, kMaxUnison> layout;
        const int voices = layoutUnison(s.unisonSettings(), layout);
        double maxRate = 1.0;
        for (int v = 0; v < voices; ++v)
            maxRate = std::max(maxRate, layout[static_cast<size_t>(v)].rate);
        if (st.voices != voices) {
            // (Re)seed the voices that are new (all of them at a note start): phaseRand * random start phases
            const float rnd = std::clamp(s.phaseRand, 0.0f, 1.0f);
            for (int v = st.voices; v < kMaxUnison; ++v) {
                auto& fv = st.voice[static_cast<size_t>(v)];
                const bool centre = v < voices && layout[static_cast<size_t>(v)].centre;
                if (dxRetrigger && v < voices) // (voices beyond those that played are seeded as usual)
                    continue;
                const bool keep = dx && !fs.dx.oscSync && centre; // DX7 key sync off: the operators run freely
                for (size_t k = 0; k < kOps; ++k)
                    fv.phase[k] = keep ? fv.phase[k] : centre ? 0.0 : static_cast<double>(rnd) * nextRandom();
                fv.out.fill(0.0f);
                fv.prev.fill(0.0f);
            }
            st.voices = voices;
        }

        // Per operator: frequency (cycles per 1x sample, before the voice rate) and the gain that doesn't move within the note
        std::array<double, kNumFmOps> inc{};
        std::array<float, kNumFmOps> gain{};
        std::array<bool, kNumFmOps> on{};
        for (size_t k = 0; k < kOps; ++k) {
            const auto& op = fs.ops[k];
            if (chip) {
                const auto& c = op.chip;
                const double ratio = fmchip::mulRatio(model, c.mul) * (model == FmChipModel::Arcade4 ? fmchip::dt2Ratio(c.dt2) : 1.0);
                inc[k] = op.fixed ? static_cast<double>(std::max(op.fixedHz, 0.0f)) / sampleRate_
                                  : std::max(0.0, dxInc * ratio + st.chipDtHz[k] / sampleRate_);
                gain[k] = 1.0f;
            } else if (dx) {
                const double det = std::exp2(dx7::detuneOctaves(op.dx.detune + 7, dxInc * sampleRate_, op.fixed));
                inc[k] = (op.fixed ? static_cast<double>(std::max(op.fixedHz, 0.0f)) / sampleRate_
                                   : dxInc * static_cast<double>(std::clamp(op.ratio, 0.0f, 64.0f))) * det;
                gain[k] = 1.0f; // velocity and key scaling are in the DX7 envelope's level
            } else {
                const double detune = std::exp2(static_cast<double>(op.detuneCents) / 1200.0);
                inc[k] = (op.fixed ? static_cast<double>(std::max(op.fixedHz, 0.0f)) / sampleRate_
                                   : slotInc * static_cast<double>(std::clamp(op.ratio, 0.0f, 64.0f))) * detune;
                const float vel = std::clamp(op.velocity, 0.0f, 1.0f);
                const float key = std::clamp(static_cast<float>(std::exp2(-static_cast<double>(op.keyScale) * octFromC4)), 0.0f, 4.0f);
                gain[k] = (1.0f - vel + vel * velocity_) * key;
            }
            st.env[k].setParameters(op.env);
            on[k] = s.fmLevel[k] > 0.0f || st.level[k] > 0.0f;
        }
        // Which operators are needed: heard, or (transitively) modulating one that is
        std::array<bool, kNumFmOps> need{};
        for (size_t k = 0; k < kOps; ++k)
            need[k] = on[k] && fs.out[k] > 0.0f;
        for (size_t pass = 0; pass < kOps; ++pass)
            for (size_t k = 0; k < kOps; ++k)
                if (on[k] && !need[k])
                    for (size_t j = 0; j < kOps; ++j)
                        if (j != k && need[j] && fs.mod[j][k] > 0.0f)
                            need[k] = true;
        // Per needed operator: its modulators (other operators) as a short list, and its self-feedback
        std::array<std::array<std::uint8_t, kNumFmOps>, kNumFmOps> srcIdx{};
        std::array<std::array<float, kNumFmOps>, kNumFmOps> srcAmt{};
        std::array<int, kNumFmOps> nSrc{};
        std::array<float, kNumFmOps> self{};
        // DX7 mode: modulation from an operator numbered at or below the target is feedback (its last two outputs, averaged)
        std::array<std::array<std::uint8_t, kNumFmOps>, kNumFmOps> fbIdx{};
        std::array<std::array<float, kNumFmOps>, kNumFmOps> fbAmt{};
        std::array<int, kNumFmOps> nFb{};
        double maxInc = 0.0;
        bool modulates = false;
        for (size_t k = 0; k < kOps; ++k) {
            if (!need[k])
                continue;
            maxInc = std::max(maxInc, inc[k]);
            for (size_t j = 0; j < kOps; ++j) {
                const float a = std::clamp(fs.mod[k][j], 0.0f, 1.0f);
                if (a <= 0.0f || !need[j])
                    continue;
                if (j == k) {
                    self[k] = a;
                    modulates = modulates || s.fmFeedback > 0.0f || st.feedback > 0.0f;
                } else if (dx && j < k) {
                    fbIdx[k][static_cast<size_t>(nFb[k])] = static_cast<std::uint8_t>(j);
                    fbAmt[k][static_cast<size_t>(nFb[k]++)] = a;
                    modulates = modulates || s.fmFeedback > 0.0f || st.feedback > 0.0f;
                } else {
                    srcIdx[k][static_cast<size_t>(nSrc[k])] = static_cast<std::uint8_t>(j);
                    srcAmt[k][static_cast<size_t>(nSrc[k]++)] = a;
                    modulates = modulates || s.fmAmount > 0.0f || st.amount > 0.0f;
                }
            }
        }

        // Oversampling: sidebands reach far above the operators' own frequencies, so auto picks it from the
        // highest operator times a typical sideband spread, while anything modulates (locked for the note, as for warps).
        int os = 1;
        if (s.oversample > 0) {
            os = std::clamp(s.oversample, 1, kMaxOversample);
        } else if (modulates) {
            autoOs_[si] = std::max(autoOs_[si], std::min(4, autoOversample(maxInc * maxRate * sampleRate_ * 4.0, 1)));
            os = autoOs_[si];
        }
        const double osInv = 1.0 / os;
        float* outL = left;
        float* outR = right;
        if (os > 1) {
            for (auto& c : dec_[si]) {
                if (!wasOversampled_[si])
                    c.reset();
                c.setFactor(os);
            }
            std::fill_n(osBuf_[0].begin(), n * os, 0.0f);
            std::fill_n(osBuf_[1].begin(), n * os, 0.0f);
            outL = osBuf_[0].data();
            outR = osBuf_[1].data();
        }
        wasOversampled_[si] = os > 1;

        // Per voice and operator: phase step at the rendering rate; an operator above the (oversampled) Nyquist
        // can't be played: muted (gain 0), its phase still runs
        std::array<std::array<double, kNumFmOps>, kMaxUnison> vinc{};
        std::array<std::array<float, kNumFmOps>, kMaxUnison> audible{};
        for (int v = 0; v < voices; ++v)
            for (size_t k = 0; k < kOps; ++k) {
                const double d = inc[k] * layout[static_cast<size_t>(v)].rate * osInv;
                vinc[static_cast<size_t>(v)][k] = d;
                audible[static_cast<size_t>(v)][k] = need[k] && d < 0.5 ? 1.0f : 0.0f;
            }

        // Ramps from last chunk's values (no zipper when the matrix moves them)
        const float invN = 1.0f / static_cast<float>(n);
        const float amt1 = std::clamp(s.fmAmount, 0.0f, 1.0f), fb1 = std::clamp(s.fmFeedback, 0.0f, 1.0f);
        std::array<float, kNumFmOps> lvl1{};
        for (size_t k = 0; k < lvl1.size(); ++k)
            lvl1[k] = std::clamp(s.fmLevel[k], 0.0f, 1.0f);
        if (!st.primed) {
            st.amount = amt1;
            st.feedback = fb1;
            st.level = lvl1;
            st.primed = true;
        }
        const float amt0 = st.amount, fbk0 = st.feedback;
        const float dAmt = (amt1 - amt0) * invN, dFb = (fb1 - fbk0) * invN;
        std::array<float, kNumFmOps> lvl0 = st.level, dLvl{};
        for (size_t k = 0; k < dLvl.size(); ++k)
            dLvl[k] = (lvl1[k] - lvl0[k]) * invN;
        st.amount = amt1;
        st.feedback = fb1;
        st.level = lvl1;
        std::array<float, kNumFmOps> heard{};
        for (size_t k = 0; k < kOps; ++k)
            heard[k] = std::clamp(fs.out[k], 0.0f, 1.0f);

        const float dLevel = (s.levelEnd - s.levelStart) * invN;
        const float dPan = (s.panEnd - s.panStart) * invN;
        const auto kIndex = chip ? fmchip::kIndexTurns : static_cast<float>(kFmIndexTurns);
        // (times the sum of two outputs). DX7: a cell of 1 is its feedback 7, half the averaged output in turns;
        // the chips: a cell of 1 (feedback 7) is the sum of the last two outputs in turns
        const auto kFeedback = chip ? fmchip::kFeedbackTurns : static_cast<float>(dx ? 0.5 : kFmFeedbackTurns * 0.5);
        const float chipAm = chip ? fmchip::amDepth(fs.dx.chip, model) : 0.0f;
        const float chipPm = chip ? fmchip::pmCents(fs.dx.chip, model) / 1200.0f : 0.0f;
        const bool character = chip && fs.dx.chip.character;
        std::array<int, kNumFmOps> waves{};
        for (size_t k = 0; k < kOps; ++k)
            waves[k] = pcWaves ? fs.ops[k].chip.wave & 7 : 0;
        std::array<float, kNumFmOps> opGain{}, selfGain{};
        std::array<double, kNumFmOps> opRate{};
        opRate.fill(1.0);
        double chipVib = 1.0, chipPlain = 1.0;
        for (int i = 0; i < n; ++i) {
            const float fi = static_cast<float>(i);
            if (chip) {
                float am = 0.0f, pm = 0.0f;
                st.chipLfo.process(am, pm, st.chipRnd);
                const double envPitch = st.dxPitch.process();
                if ((i & 7) == 0) { // (pitch at control rate: every 8 samples)
                    chipVib = std::exp2(envPitch + static_cast<double>(chipPm * pm));
                    chipPlain = std::exp2(envPitch);
                }
                const double vib = chipVib, plain = chipPlain;
                for (size_t k = 0; k < kOps; ++k) {
                    const auto& c = fs.ops[k].chip;
                    const int att = st.chipEnv[k].process() + st.chipLevel[k] + (c.am ? static_cast<int>(chipAm * am) : 0);
                    opGain[k] = need[k] ? (lvl0[k] + dLvl[k] * fi) * fmchip::gain(att) : 0.0f;
                    const bool vibOn = model != FmChipModel::Pc || c.vib;
                    opRate[k] = fs.ops[k].fixed ? 1.0 : (vibOn ? vib : plain);
                }
            } else if (dx) {
                // (envelopes and LFO run at 1x, shared by the voices)
                double lfo = 0.5, delay = 0.0;
                st.dxLfo.process(lfo, delay);
                const auto& x = fs.dx;
                const double pitch = std::exp2(st.dxPitch.process() + dx7::lfoPitch(x.lfoPmd, x.pitchModSens, lfo, delay));
                for (size_t k = 0; k < kOps; ++k) {
                    const auto& d = fs.ops[k].dx;
                    const double l = dx7::lfoAmp(st.dxEnv[k].process(), x.lfoAmd, d.ampModSens, lfo, delay);
                    opGain[k] = need[k] ? (lvl0[k] + dLvl[k] * fi) * static_cast<float>(0.5 * dx7::levelGain(l)) : 0.0f;
                    opRate[k] = fs.ops[k].fixed ? 1.0 : pitch;
                }
            } else {
                for (size_t k = 0; k < kOps; ++k) {
                    const float e = st.env[k].process(); // (envelopes run at 1x, shared by the voices)
                    opGain[k] = need[k] ? (lvl0[k] + dLvl[k] * fi) * gain[k] * e : 0.0f;
                }
            }
            const float index = (amt0 + dAmt * fi) * kIndex;
            const float feedback = (fbk0 + dFb * fi) * kFeedback;
            for (size_t k = 0; k < kOps; ++k)
                selfGain[k] = self[k] * feedback;
            const float level = s.levelStart + dLevel * fi;
            const float pan = std::clamp(s.panStart + dPan * fi, -1.0f, 1.0f);
            const float panL = level * std::sqrt(1.0f - pan), panR = level * std::sqrt(1.0f + pan);
            float monoAcc = 0.0f;
            for (int v = 0; v < voices; ++v) {
                const auto vs = static_cast<size_t>(v);
                auto& fv = st.voice[vs];
                const float mixL = panL * layout[vs].gainL, mixR = panR * layout[vs].gainR;
                const float monoGain = 0.5f * (layout[vs].gainL + layout[vs].gainR);
                for (int j = 0; j < os; ++j) {
                    float y = 0.0f;
                    for (int kk = kNumFmOps - 1; kk >= 0; --kk) { // higher operators first: their output is this sample's for lower ones
                        const auto k = static_cast<size_t>(kk);
                        double ph = fv.phase[k] + vinc[vs][k] * opRate[k];
                        ph -= std::floor(ph);
                        fv.phase[k] = ph;
                        const float g = opGain[k] * audible[vs][k];
                        if (g == 0.0f) {
                            fv.prev[k] = fv.out[k] = 0.0f;
                            continue;
                        }
                        float m = 0.0f;
                        for (int q = 0; q < nSrc[k]; ++q)
                            m += fv.out[srcIdx[k][static_cast<size_t>(q)]] * srcAmt[k][static_cast<size_t>(q)];
                        float fb = 0.0f;
                        for (int q = 0; q < nFb[k]; ++q) {
                            const auto fj = fbIdx[k][static_cast<size_t>(q)];
                            fb += (fv.out[fj] + fv.prev[fj]) * fbAmt[k][static_cast<size_t>(q)];
                        }
                        const double pm = static_cast<double>(m * index + (fv.out[k] + fv.prev[k]) * selfGain[k] + fb * feedback);
                        fv.prev[k] = fv.out[k];
                        fv.out[k] = (pcWaves ? fmchip::wave(ph + pm, waves[k]) : sinTurns(ph + pm)) * g;
                        y += fv.out[k] * heard[k];
                    }
                    if (chip) // (the chips' full-scale carrier, at the classic mode's loudness)
                        y = (character ? fmchip::output(y, model) : y) * 0.5f;
                    outL[i * os + j] += y * mixL;
                    outR[i * os + j] += y * mixR;
                    monoAcc += y * monoGain;
                }
            }
            if (source)
                mono_[si][static_cast<size_t>(i)] += monoAcc * static_cast<float>(osInv);
        }

        if (os > 1) {
            auto& d = dec_[si];
            d[0].process(osBuf_[0].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                left[i] += decOut_[static_cast<size_t>(i)];
            d[1].process(osBuf_[1].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                right[i] += decOut_[static_cast<size_t>(i)];
        }
    }

    // A VCO64 slot's voices: phase and ring phase (0..1) and the DC blocker after the DAC (x, y) per unison voice.
    struct Vco64State {
        int voices = 0;
        std::array<double, kMaxVco64Voices> phase{}, ring{};
        std::array<float, kMaxVco64Voices> dcX{}, dcY{};
        std::array<std::uint32_t, kMaxVco64Voices> lfsr{vco64::kNoiseSeed, vco64::kNoiseSeed, vco64::kNoiseSeed}; // noise rows
        std::array<bool, kMaxVco64Voices> lfsrFresh{true, true, true};
        // arp: step clock (0..1), the chord note playing, ping-pong direction; the slot's gain (fades when this
        // voice starts / stops being the arp's voice)
        double arpPhase = 0.0;
        int arpIndex = 0, arpDir = 1;
        float arpGain = 1.0f;
        bool arpPrimed = false; // false: the gain starts at its target (a note start)
        // table: row clock (0..1), row playing, ping-pong direction, one-shot finished
        double tablePhase = 0.0;
        int tableIndex = 0, tableDir = 1;
        bool tableDone = false;
    };

    // Adds a VCO64 slot's output (see GeneratorSlot::vco64) to left / right; with `source`, its unpanned output to mono_.
    void renderVco64(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const Vco64Settings& vs = *s.vco64;
        const auto& tables = vco64::tables();
        auto& st = vco_[si];
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double slotInc = increment_ * std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        // Ring accumulator: Track = an interval above each voice, Fixed = one rate for every voice (cycles per 1x sample)
        const double ringMul = std::exp2(static_cast<double>(std::clamp(s.vcoRingSemis, -24.0f, 24.0f)) / 12.0);
        const double ringFixedInc = static_cast<double>(std::clamp(s.vcoRingHz, 1.0f, 5000.0f)) / sampleRate_;

        // VCO64's unison: the voice, then a copy detuneSemis above, then one as far below; summed as they are
        const int voices = std::clamp(vs.voices, 1, kMaxVco64Voices);
        const double det = std::exp2(static_cast<double>(std::clamp(vs.detuneSemis, 0.0f, 1.0f)) / 12.0);
        const std::array<double, kMaxVco64Voices> rate{1.0, det, 1.0 / det};
        if (st.voices != voices) {
            // Voices that are new (all of them at a note start) start at the slot's place in the shared phase (where
            // the locked main voice is), so they detune away from it; ring accumulators at 0
            double startPh = base_[0] * std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
            startPh -= std::floor(startPh);
            for (int v = st.voices; v < kMaxVco64Voices; ++v) {
                const auto k = static_cast<size_t>(v);
                st.phase[k] = startPh;
                st.ring[k] = 0.0;
                st.dcX[k] = st.dcY[k] = 0.0f;
                st.lfsr[k] = vco64::kNoiseSeed;
                st.lfsrFresh[k] = true;
            }
            st.voices = voices;
        }

        // Arp: one voice cycles the held chord (setArpChord); in the others this slot fades out over the chunk
        const bool arp = vs.arp != kVco64ArpOff && chordCount_ > 0;
        const float gainTo = !arp || arpOwner_ ? 1.0f : 0.0f;
        const float gainFrom = st.arpPrimed ? st.arpGain : gainTo;
        st.arpGain = gainTo;
        st.arpPrimed = true;
        if (gainFrom <= 0.0f && gainTo <= 0.0f) {
            wasOversampled_[si] = false;
            return;
        }
        if (arp)
            st.arpIndex = std::clamp(st.arpIndex, 0, chordCount_ - 1); // (the chord may have shrunk)
        const double arpInc = arp ? vco64::arpRateHz(vs.arpSpeed) / sampleRate_ : 0.0;
        // Table: its own row clock from the note start; the row's offset adds to the (chord) note
        const bool table = vs.tableOn;
        const int tableLen = std::clamp(vs.tableLength, 2, kVco64TableRows);
        const int tableMode = std::clamp(vs.tableMode, kVco64TableOneShot, kVco64TablePingPong);
        const double tableInc = table ? vco64::arpRateHz(vs.tableSpeed) / sampleRate_ : 0.0;
        if (table)
            st.tableIndex = std::clamp(st.tableIndex, 0, tableLen - 1);
        auto row = [&]() -> const Vco64Settings::Row& { return vs.rows[static_cast<size_t>(st.tableIndex)]; };
        int tableTop = 0;
        if (table)
            for (int r = 0; r < tableLen; ++r)
                tableTop = std::max(tableTop, vs.rows[static_cast<size_t>(r)].semis);
        auto noteMul = [&] {
            const float semis = (arp ? chord_[static_cast<size_t>(st.arpIndex)] : 0.0f)
                                + (table ? static_cast<float>(std::clamp(row().semis, -24, 24)) : 0.0f);
            return semis != 0.0f ? std::exp2(static_cast<double>(semis) / 12.0) : 1.0;
        };
        // Phase lock: with no arp and no table semitone steps, voice 1 plays an exact slot ratio of the shared
        // accumulator, so it reads its phase from it (as every other slot) and stays sample-locked to them.
        // Detuned voices, the arp and table steps run free (their ratios aren't just); so does the ring accumulator.
        bool tableSemis = false;
        if (table)
            for (int r = 0; r < tableLen; ++r)
                tableSemis = tableSemis || vs.rows[static_cast<size_t>(r)].semis != 0;
        const bool locked = !arp && !tableSemis;
        const double lockMul = std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
        const double chordTop = (arp ? std::exp2(static_cast<double>(std::max(0.0f, chord_[static_cast<size_t>(chordCount_ - 1)])) / 12.0) : 1.0)
                                * std::exp2(static_cast<double>(tableTop) / 12.0);

        // Oversampling. Auto: from the highest rate this slot runs (a voice, or its ring accumulator while the ring is on),
        // with the warp model's curve plus 6 dB for the chip's hard, unfiltered steps: about 4x at A2, 8x at C4,
        // 16x from C5. Locked for the note and only ever raised (as for warps: a glide must not flip it).
        int os = 1;
        if (s.oversample > 0) {
            os = std::clamp(s.oversample, 1, kMaxOversample);
        } else {
            const double maxRate = (voices > 1 ? det : 1.0) * chordTop; // (the arp's highest note)
            const double voiceHz = slotInc * sampleRate_ * maxRate;
            const double topHz = !vs.ring        ? voiceHz
                                 : vs.ringFixed ? std::max(voiceHz, ringFixedInc * sampleRate_)
                                                : voiceHz * std::max(1.0, ringMul);
            autoOs_[si] = std::max({autoOs_[si], 2, autoOversample(topHz, 3)});
            os = autoOs_[si];
        }
        const double osInv = 1.0 / os;
        float* outL = left;
        float* outR = right;
        if (os > 1) {
            for (auto& c : dec_[si]) {
                if (!wasOversampled_[si])
                    c.reset();
                c.setFactor(os);
            }
            std::fill_n(osBuf_[0].begin(), n * os, 0.0f);
            std::fill_n(osBuf_[1].begin(), n * os, 0.0f);
            outL = osBuf_[0].data();
            outR = osBuf_[1].data();
        }
        wasOversampled_[si] = os > 1;

        std::array<double, kMaxVco64Voices> inc{}, ringInc{};
        auto setIncrements = [&] {
            const double mul = noteMul();
            for (int v = 0; v < voices; ++v) {
                const auto k = static_cast<size_t>(v);
                inc[k] = std::min(slotInc * mul * rate[k] * osInv, 0.5);
                ringInc[k] = std::min(vs.ringFixed ? ringFixedInc * osInv : inc[k] * ringMul, 0.5);
            }
        };
        setIncrements();
        // DC blocker (one pole at ~8 Hz, at the rendering rate): the DAC is unipolar and pulse widths move its mean
        const float dcR = static_cast<float>(std::exp(-2.0 * 3.14159265358979 * 8.0 / (sampleRate_ * os)));

        const float invN = 1.0f / static_cast<float>(n);
        const float dLevel = (s.levelEnd - s.levelStart) * invN;
        const float dPan = (s.panEnd - s.panStart) * invN;
        const float w0 = s.widthStart > 0.0f ? s.widthStart : 0.5f, w1 = s.widthEnd > 0.0f ? s.widthEnd : 0.5f;
        const float dWidth = (w1 - w0) * invN;
        const int slotWave = std::clamp(vs.wave, 1, 7);
        const float dGain = (gainTo - gainFrom) * invN;
        for (int i = 0; i < n; ++i) {
            const float fi = static_cast<float>(i);
            bool stepped = false;
            if (table) { // the table clock: the next row
                st.tablePhase += tableInc;
                if (st.tablePhase >= 1.0) {
                    st.tablePhase -= std::floor(st.tablePhase);
                    vco64::tableStep(tableMode, tableLen, st.tableIndex, st.tableDir, st.tableDone);
                    stepped = true;
                }
            }
            if (arp) { // the arp clock: the next chord note (VCO64Arp keeps the oscillator's phase running across steps)
                st.arpPhase += arpInc;
                if (st.arpPhase >= 1.0) {
                    st.arpPhase -= std::floor(st.arpPhase);
                    vco64::arpStep(vs.arp, chordCount_, st.arpIndex, st.arpDir);
                    stepped = true;
                }
            }
            if (stepped)
                setIncrements();
            const int rowWave = table ? std::clamp(row().wave, 0, kVco64Noise) : 0;
            const int rowPw = table ? std::clamp(row().pw, -7, 7) : 0;
            const int wave = rowWave != 0 ? rowWave : slotWave;
            const bool noisy = wave == kVco64Noise;
            const float level = (s.levelStart + dLevel * fi) * (gainFrom + dGain * fi);
            const float pan = std::clamp(s.panStart + dPan * fi, -1.0f, 1.0f);
            const float panL = level * std::sqrt(1.0f - pan), panR = level * std::sqrt(1.0f + pan);
            const std::uint32_t pw = vco64::pulseWidth(rowPw != 0 ? vco64::tablePulseWidth(rowPw) : w0 + dWidth * fi);
            float monoAcc = 0.0f;
            for (int v = 0; v < voices; ++v) {
                const auto k = static_cast<size_t>(v);
                const float mixL = panL, mixR = panR, monoGain = 1.0f;
                double ph = st.phase[k], rp = st.ring[k];
                float x1 = st.dcX[k], y1 = st.dcY[k];
                for (int j = 0; j < os; ++j) {
                    if (locked && (v == 0 || rate[k] == 1.0)) { // the main voice (and its copies at Detune 0, which are the same voice)
                        ph = (base_[static_cast<size_t>(i)] + increment_ * osInv * j) * lockMul;
                        ph -= std::floor(ph);
                    }
                    const std::uint32_t acc = vco64::accumulator(ph);
                    const float x = vco64::toAudio(noisy ? vco64::noise(tables, st.lfsr[k])
                                                         : vco64::sample(tables, wave, acc, vco64::accumulator(rp), vs.ring, pw));
                    const float y = x - x1 + dcR * y1;
                    x1 = x;
                    y1 = y;
                    outL[i * os + j] += y * mixL;
                    outR[i * os + j] += y * mixR;
                    monoAcc += y * monoGain;
                    ph += inc[k];
                    ph -= std::floor(ph);
                    if (noisy) // the LFSR clocks on each rise of accumulator bit 19 (the 5 bits above it count, mod 32)
                        for (std::uint32_t t = ((vco64::accumulator(ph) >> 19) - (acc >> 19)) & 31u; t > 0; --t)
                            vco64::clockNoise(st.lfsr[k], st.lfsrFresh[k]);
                    rp += ringInc[k];
                    rp -= std::floor(rp);
                }
                st.phase[k] = ph;
                st.ring[k] = rp;
                st.dcX[k] = x1;
                st.dcY[k] = y1;
            }
            if (source)
                mono_[si][static_cast<size_t>(i)] += monoAcc * static_cast<float>(osInv);
        }
        // The table's step for the editor's indicator (sample = row, position = clock 0..1), from the sounding voice
        if (table && gainTo > 0.0f && s.playheads != nullptr)
            s.playheads->report(st.tableIndex, st.tablePhase, tableInc * sampleRate_);

        if (os > 1) {
            auto& d = dec_[si];
            d[0].process(osBuf_[0].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                left[i] += decOut_[static_cast<size_t>(i)];
            d[1].process(osBuf_[1].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                right[i] += decOut_[static_cast<size_t>(i)];
        }
    }

    // Adds a phase distortion slot's output (see GeneratorSlot::pd) to left / right; with `source`, its unpanned output to mono_.
    void renderPd(size_t si, const SlotRamp& s, float* left, float* right, int n, bool source) noexcept {
        const PdSettings& ps = *s.pd;
        auto& st = pd_[si];
        const int octave = std::clamp(s.octave, kMinSlotOctave, kMaxSlotOctave);
        const int semitone = std::clamp(s.semitones, 0, kNumSlotSemitones - 1);
        const double slotInc = increment_ * std::exp2(static_cast<double>(octave + std::clamp(ps.octave, -1, 1)))
                               * kJustRatios[static_cast<size_t>(semitone)];
        const int mode = std::clamp(ps.lineMode, 0, kNumPdLineModes - 1);
        const bool two = mode >= kPdLine11;
        // The sounding lines: what settings each plays (1+1': line 1 twice), and whose envelopes it follows
        const std::array<int, 2> lineOf{mode == kPdLine2 ? 1 : 0, mode == kPdLine11 ? 0 : 1};
        const int sounds = two ? 2 : 1;

        if (!st.started) {
            const bool fresh = st.fresh;
            st.note = 69.0 + 12.0 * std::log2(std::max(slotInc * sampleRate_, 1.0) / 440.0);
            for (auto& line : st.env)
                for (auto& e : line)
                    e.start(!fresh);
            if (fresh) { // the lines start at the slot's place in the shared phase
                double startPh = base_[0] * std::exp2(static_cast<double>(octave)) * kJustRatios[static_cast<size_t>(semitone)];
                startPh -= std::floor(startPh);
                st.phase = {startPh, startPh};
                st.cycle = {0, 0};
                st.dcX = st.dcY = 0.0f;
                st.lastWarp = s.pdWarp;
            }
            st.vibTime = 0.0;
            st.started = true;
            st.fresh = false;
        }
        if (st.keyUp && !st.released) {
            for (int l = 0; l < 2; ++l) {
                const auto& line = ps.lines[static_cast<size_t>(l)];
                st.env[static_cast<size_t>(l)][0].release(line.dco);
                st.env[static_cast<size_t>(l)][1].release(line.dcw);
                st.env[static_cast<size_t>(l)][2].release(line.dca);
            }
            st.released = true;
        }

        // Key follow: DCW less warp up the keyboard, DCA faster up the keyboard
        const double above = st.note - 60.0;
        std::array<double, 2> dcwScale{}, dcaRate{};
        for (int l = 0; l < 2; ++l) {
            const auto& line = ps.lines[static_cast<size_t>(l)];
            dcwScale[static_cast<size_t>(l)] = 1.0 - std::clamp(line.dcwKeyFollow, 0, 9) / 9.0 * 0.85 * std::clamp((st.note - 36.0) / 60.0, 0.0, 1.0);
            dcaRate[static_cast<size_t>(l)] = std::exp2(std::clamp(line.dcaKeyFollow, 0, 9) / 9.0 * above / 24.0);
        }

        // Oversampling: from the top pitch the lines can reach (the DCO envelope's highest level, the detune, the
        // vibrato), with more for the resonant waves (their cosine runs at up to 16x the pitch). Locked for the note.
        int os = 1;
        bool reso = false;
        double topSemis = 0.0;
        for (int k = 0; k < sounds; ++k) {
            const auto& line = ps.lines[static_cast<size_t>(lineOf[static_cast<size_t>(k)])];
            reso = reso || pd::resonant(line.wave1) || (line.wave2 >= 0 && pd::resonant(line.wave2));
            int top = 0;
            for (int i = 0; i < kPdSteps; ++i)
                top = std::max(top, static_cast<int>(line.dco.level[static_cast<size_t>(i)]));
            topSemis = std::max(topSemis, pd::dcoSemis(static_cast<float>(top)) + (k == 1 ? std::max(0.0, pd::detuneSemis(ps)) : 0.0));
        }
        topSemis += pd::vibratoSemis(ps.vibDepth);
        if (s.oversample > 0) {
            os = std::clamp(s.oversample, 1, kMaxOversample);
        } else {
            const double topHz = slotInc * sampleRate_ * std::exp2(topSemis / 12.0) * (reso ? 6.0 : 2.0);
            autoOs_[si] = std::max({autoOs_[si], 2, autoOversample(topHz, 2)});
            os = autoOs_[si];
        }
        const double osInv = 1.0 / os;
        float* outL = left;
        float* outR = right;
        if (os > 1) {
            for (auto& c : dec_[si]) {
                if (!wasOversampled_[si])
                    c.reset();
                c.setFactor(os);
            }
            std::fill_n(osBuf_[0].begin(), n * os, 0.0f);
            std::fill_n(osBuf_[1].begin(), n * os, 0.0f);
            outL = osBuf_[0].data();
            outR = osBuf_[1].data();
        }
        wasOversampled_[si] = os > 1;

        const double dt = 1.0 / sampleRate_;
        const double detune = pd::detuneSemis(ps);
        const double vibHz = pd::vibratoHz(ps.vibRate), vibDelay = pd::vibratoDelay(ps.vibDelay), vibDepth = pd::vibratoSemis(ps.vibDepth);
        const float dcR = static_cast<float>(std::exp(-2.0 * 3.14159265358979 * 8.0 / (sampleRate_ * os)));
        const float invN = 1.0f / static_cast<float>(n);
        const float dLevel = (s.levelEnd - s.levelStart) * invN;
        const float dPan = (s.panEnd - s.panStart) * invN;
        const float warp0 = st.lastWarp, dWarp = (s.pdWarp - st.lastWarp) * invN;
        st.lastWarp = s.pdWarp;
        const float mix = two ? 0.6f : 1.0f;
        const bool ring = two && ps.ring, noisy = two && ps.noise;

        for (int i = 0; i < n; ++i) {
            const float fi = static_cast<float>(i);
            // Envelopes (at the 1x rate): each line's own; 1+1' runs line 1's for both
            std::array<double, 2> dco{}, dcw{};
            std::array<float, 2> gain{};
            for (int l = 0; l < 2; ++l) {
                const auto& line = ps.lines[static_cast<size_t>(l)];
                auto& e = st.env[static_cast<size_t>(l)];
                const bool used = lineOf[0] == l || (two && lineOf[1] == l);
                if (!used)
                    continue;
                dco[static_cast<size_t>(l)] = pd::dcoSemis(static_cast<float>(e[0].advance(line.dco, dt, 1.0)));
                dcw[static_cast<size_t>(l)] = std::clamp(e[1].advance(line.dcw, dt, 1.0) / 99.0 * dcwScale[static_cast<size_t>(l)]
                                                             + static_cast<double>(warp0 + dWarp * fi), 0.0, 1.0);
                gain[static_cast<size_t>(l)] = pd::dcaGain(static_cast<float>(e[2].advance(line.dca, dt, dcaRate[static_cast<size_t>(l)])));
            }
            // Vibrato (after its delay, faded in over 0.3 s)
            double vib = 0.0;
            if (vibDepth > 0.0) {
                st.vibTime += dt;
                if (st.vibTime > vibDelay) {
                    st.vibPhase += vibHz * dt;
                    st.vibPhase -= std::floor(st.vibPhase);
                    const double p = st.vibPhase;
                    double w;
                    switch (std::clamp(ps.vibWave, 0, kNumPdVibWaves - 1)) {
                    case 1: w = 2.0 * p - 1.0; break;          // saw up
                    case 2: w = 1.0 - 2.0 * p; break;          // saw down
                    case 3: w = p < 0.5 ? 1.0 : -1.0; break;   // square
                    default: w = 1.0 - 4.0 * std::abs(p - 0.5); break; // triangle
                    }
                    vib = w * vibDepth * std::min(1.0, (st.vibTime - vibDelay) / 0.3);
                }
            }
            std::array<double, 2> inc{};
            for (int k = 0; k < sounds; ++k) {
                const int l = lineOf[static_cast<size_t>(k)];
                const double semis = dco[static_cast<size_t>(l)] + vib + (k == 1 ? detune : 0.0);
                inc[static_cast<size_t>(k)] = std::min(slotInc * std::exp2(semis / 12.0) * osInv, 0.45);
            }
            const float level = s.levelStart + dLevel * fi;
            const float pan = std::clamp(s.panStart + dPan * fi, -1.0f, 1.0f);
            const float panL = level * std::sqrt(1.0f - pan), panR = level * std::sqrt(1.0f + pan);
            float monoAcc = 0.0f;
            float x1 = st.dcX, y1 = st.dcY;
            for (int j = 0; j < os; ++j) {
                double out = 0.0, first = 1.0;
                for (int k = 0; k < sounds; ++k) {
                    const auto ku = static_cast<size_t>(k);
                    const int l = lineOf[ku];
                    const auto& line = ps.lines[static_cast<size_t>(l)];
                    double x = st.phase[ku];
                    if (k == 1 && noisy) { // noise modulation: the phase shaken by a held random value, renewed 8x per cycle
                        st.noisePhase += inc[ku] * 8.0;
                        if (st.noisePhase >= 1.0) {
                            st.noisePhase -= std::floor(st.noisePhase);
                            st.noise ^= st.noise << 13;
                            st.noise ^= st.noise >> 17;
                            st.noise ^= st.noise << 5;
                            st.noiseValue = static_cast<double>(st.noise >> 8) / 16777216.0 - 0.5;
                        }
                        x += st.noiseValue * 0.5;
                        x -= std::floor(x);
                    }
                    const int wave = line.wave2 >= 0 && (st.cycle[ku] & 1) != 0 ? line.wave2 : line.wave1;
                    double y = pd::sample(std::clamp(wave, 0, kNumPdWaves - 1), x, dcw[static_cast<size_t>(l)]) * gain[static_cast<size_t>(l)];
                    if (k == 0)
                        first = y;
                    else if (ring)
                        y *= first * 2.0;
                    out += y;
                    st.phase[ku] += inc[ku];
                    if (st.phase[ku] >= 1.0) {
                        st.phase[ku] -= std::floor(st.phase[ku]);
                        ++st.cycle[ku];
                    }
                }
                const float xs = static_cast<float>(out) * mix;
                const float y = xs - x1 + dcR * y1;
                x1 = xs;
                y1 = y;
                outL[i * os + j] += y * panL;
                outR[i * os + j] += y * panR;
                monoAcc += y;
            }
            st.dcX = x1;
            st.dcY = y1;
            if (source)
                mono_[si][static_cast<size_t>(i)] += monoAcc * static_cast<float>(osInv);
        }

        if (os > 1) {
            auto& d = dec_[si];
            d[0].process(osBuf_[0].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                left[i] += decOut_[static_cast<size_t>(i)];
            d[1].process(osBuf_[1].data(), decOut_.data(), n, scratch_);
            for (int i = 0; i < n; ++i)
                right[i] += decOut_[static_cast<size_t>(i)];
        }
    }

    std::vector<double> base_, voicePhase_;
    std::vector<float> panL_, panR_, decOut_, noiseBuf_;
    std::vector<float> slotL_, slotR_; // a slot feeding several lanes (or none) renders here first
    std::array<NoiseGen, kNumGeneratorSlots> noise_{};
    std::uint32_t noiseSeed_ = 0;
    std::array<std::vector<float>, 2> osBuf_;                         // oversampled L / R of the slot being rendered
    std::array<std::array<Decimator, 2>, kNumGeneratorSlots> dec_{};   // per slot: L, R
    DecimatorScratch scratch_;
    std::array<int, kNumGeneratorSlots> autoOs_{};          // auto oversampling factor locked for the current note (0/1 = none yet)
    std::array<bool, kNumGeneratorSlots> wasOversampled_{};
    std::array<std::vector<float>, kNumGeneratorSlots> mono_;   // slot outputs for cross-slot modulation
    std::array<std::array<std::array<double, kNumWarpStages>, kMaxUnison>, kNumGeneratorSlots> adaaPrev_{}; // [slot][voice][stage]
    std::array<UnisonState, kNumGeneratorSlots> unison_{};
    std::array<FmState, kNumGeneratorSlots> fm_{};
    std::array<Vco64State, kNumGeneratorSlots> vco_{};
    std::array<PdVoiceState, kNumGeneratorSlots> pd_{};
    std::array<float, kMaxArpNotes> chord_{}; // see setArpChord
    int chordCount_ = 0;
    bool arpOwner_ = true;
    std::array<SampleState, kNumGeneratorSlots> samples_{};
    SpectralPool* spectralPool_ = nullptr;
    std::array<SpectralVoice*, kNumGeneratorSlots> spectral_{};
    WaveChainPool* chainPool_ = nullptr;
    std::array<WaveChainVoice*, kNumGeneratorSlots> chain_{};
    GranularPool* grainPool_ = nullptr;
    PhysicalPool* physPool_ = nullptr;
    std::array<PhysicalVoice*, kNumGeneratorSlots> phys_{};
    std::array<int, kNumGeneratorSlots> physRestart_{}; // 0 none, 1 excite again (retrigger), 2 silence and excite (note start)
    std::array<GranularVoice*, kNumGeneratorSlots> grain_{};
    float velocity_ = 1.0f;
    double sampleRate_ = 48000.0;
    double ratio_ = 0.5;
    double nextRandom() noexcept { // 0..1, xorshift
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<double>(rng_ >> 11) * (1.0 / 9007199254740992.0);
    }

    std::uint64_t rng_ = 0x9E3779B97F4A7C15ULL;
    double phase_ = 0.0;     // shared, in base cycles, wraps at kSuperCycle
    double increment_ = 0.0; // base cycles per sample
};

} // namespace moder
