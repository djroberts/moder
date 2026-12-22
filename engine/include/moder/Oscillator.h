#pragma once

#include "moder/AnalogModels.h"
#include "moder/Noise.h"
#include "moder/Oversample.h"
#include "moder/Unison.h"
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
};
using GeneratorSlots = std::array<GeneratorSlot, kNumGeneratorSlots>;

// A slot's values for one render chunk. Continuous values ramp start -> end (no zipper noise).
struct SlotRamp {
    const Wavetable* table = nullptr;
    const AnalogTable* analog = nullptr;
    float indexStart = 0.0f, indexEnd = 0.0f;
    float levelStart = 0.0f, levelEnd = 0.0f;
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
        for (auto& v : osBuf_)
            v.assign(n * kMaxOversample, 0.0f);
        decOut_.assign(n, 0.0f);
        for (auto& m : mono_)
            m.assign(n, 0.0f);
        sineTable(); // build the lookup now, not on the audio thread
        noiseBuf_.assign(n, 0.0f);
        setNoiseSeed(noiseSeed_);
        scratch_.prepare(static_cast<int>(n));
        for (auto& d : dec_)
            for (auto& c : d)
                c.reset();
    }

    void setFrequency(double hz) noexcept { increment_ = hz / sampleRate_; }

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
    }
    double phase() const noexcept { return phase_; }
    int maxBlockSize() const noexcept { return static_cast<int>(base_.size()); }

    // Adds the summed slot output to left/right [0..n). n <= maxBlockSize().
    void render(float* left, float* right, int n, const SlotRamps& slots) noexcept {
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
            if (s.table == nullptr || s.table->frames.empty()
                || ((s.levelStart <= 0.0f && s.levelEnd <= 0.0f) && !isSource[si])) {
                wasOversampled_[si] = false;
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
                            auto readQ = [&](double p) { return readAt(p, idx); };
                            auto modAt = [&](int src) { // another slot's output, interpolated up to this rate
                                const auto& m = mono_[static_cast<size_t>(src)];
                                const float a0 = m[static_cast<size_t>(i)], a1 = m[static_cast<size_t>(std::min(i + 1, n - 1))];
                                return a0 + (a1 - a0) * jFrac;
                            };
                            auto phaseChain = [&](double p0) {
                                double q = p0;
                                for (int k = 0; k < set.nPhase; ++k) {
                                    const auto& st = set.phase[static_cast<size_t>(k)];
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
        }
    }

private:
    struct UnisonState {
        std::array<double, kMaxUnison> phase{};
        int voices = 0; // 0 = needs seeding
    };

    std::vector<double> base_, voicePhase_;
    std::vector<float> panL_, panR_, decOut_, noiseBuf_;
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
