#pragma once

#include <cstdint>

#include "moder/Distortion.h"
#include "moder/Filter.h"
#include "moder/Oscillator.h" // kNumLanes
#include "moder/Resonance.h"
#include "moder/RingMod.h"
#include "moder/Shaper.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace moder {

// The signal path: the voice has one, fed by the slots of every oscillator (after their oscillator's amp
// envelope). A path is kNumLanes lanes over a pool of kInsertsPerPath inserts; an insert is off, a filter, a
// waveshaper, a distortion, a ring modulator, a resonator, a flanger or a formant filter, and has its own dry / wet mix. Each slot picks the
// lanes it feeds (any number of them, see GeneratorSlot::lanes). A lane runs its inserts on the sum of its sources, then its volume and pan,
// and goes to the path's output, a bus or a later lane. So:
//   serial      slots -> lane 1 -> lane 2 (lane 1's output)
//   parallel    slot -> lanes 1 and 2, both to the output (their volumes mix them)
//   separate    slot 1 -> lane 1, slot 2 -> lane 2: each its own chain
// An empty lane passes its input through.

// A path owns a pool of inserts; each lane lists the ones it runs, in order. An insert keeps its pool
// slot (and its processor's state) while it is moved within or between lanes.
constexpr int kInsertsPerPath = 32;

// Global buses after the voices: a voice lane goes to main or to one of these (their effects run on the
// sum of all voices, in the plugin, then join main).
constexpr int kNumBuses = 3;

enum class InsertKind : int { Off = 0, Filter, Shaper, Distortion, Ring, Resonator, Flanger, Formant, Count }; // parameter order: append only

struct InsertParameters {
    InsertKind kind = InsertKind::Off;
    FilterSettings filter;
    ShaperSettings shaper;
    ShaperCurve curve; // the shaper's drawn curve (the synth builds its table)
    DistortionSettings dist;
    RingSettings ring;
    ResonatorSettings resonator;
    FlangerSettings flanger;
    FormantSettings formant;
    float mix = 1.0f;  // 0..1 dry / wet
};

struct LaneParameters {
    std::array<std::uint8_t, kInsertsPerPath> order{}; // pool slots, in processing order
    int count = 0;
    float volume = 1.0f; // linear, 0..1
    float pan = 0.0f;    // -1 (left) .. 1 (right), equal-power balance (centre = unity)
    int output = -1;     // -1 = the path's output, else a later lane (an earlier one, or itself, counts as the output);
                         // -2 - b = bus b (0-based)

    // The lane this one feeds (-1 = the path's output).
    int target(int self) const noexcept { return output > self && output < kNumLanes ? output : -1; }
    // The bus the lane goes to when it goes to the path's output: 0 = main, 1..kNumBuses = bus 1..
    int bus() const noexcept { return output <= -2 && output >= -1 - kNumBuses ? -1 - output : 0; }
};

struct PathParameters {
    std::array<InsertParameters, kInsertsPerPath> inserts{}; // the pool
    std::array<LaneParameters, kNumLanes> lanes{};
    std::uint32_t used = 0; // bit per pool slot that some lane lists

    // The k-th insert of a lane, appending fresh pool slots to the lane as needed (for building patches).
    InsertParameters& at(int lane, int k) noexcept {
        auto& lp = lanes[static_cast<size_t>(lane)];
        while (lp.count <= k && lp.count < kInsertsPerPath) {
            int slot = 0;
            while (slot < kInsertsPerPath && (used >> slot & 1u) != 0)
                ++slot;
            if (slot == kInsertsPerPath)
                break;
            used |= 1u << slot;
            inserts[static_cast<size_t>(slot)] = {};
            lp.order[static_cast<size_t>(lp.count++)] = static_cast<std::uint8_t>(slot);
        }
        return inserts[lp.order[static_cast<size_t>(std::min(k, lp.count - 1))]];
    }
};

// Shaper tables of one path, by pool slot.
using PathCurveTables = std::array<CurveTable, kInsertsPerPath>;

// Delay lines of one voice. They are large, so a voice has a few, lent to whichever comb filter and
// flanger inserts are playing (one that finds none free passes its input through).
class CombPool {
public:
    static constexpr int kLines = 6;

    void prepare(double sampleRate) {
        // the comb runs at up to 2x; 20 Hz is the lowest comb pitch
        int size = 1024;
        while (size < static_cast<int>(2.0 * sampleRate / 20.0) + 8)
            size *= 2;
        size_ = size;
        storage_.assign(static_cast<size_t>(size) * 2 * kLines, 0.0f);
        used_.fill(false);
    }
    int mask() const noexcept { return size_ - 1; }

    // A zeroed stereo line (left, then right: 2 * (mask() + 1) floats), or nullptr if all are taken.
    float* claim() noexcept {
        for (int k = 0; k < kLines; ++k)
            if (!used_[static_cast<size_t>(k)]) {
                used_[static_cast<size_t>(k)] = true;
                float* line = storage_.data() + static_cast<size_t>(k) * 2 * static_cast<size_t>(size_);
                std::fill_n(line, 2 * size_, 0.0f);
                return line;
            }
        return nullptr;
    }
    void release(float* line) noexcept {
        if (line == nullptr || storage_.empty())
            return;
        const auto k = static_cast<size_t>((line - storage_.data()) / (2 * size_));
        if (k < used_.size())
            used_[k] = false;
    }

private:
    std::vector<float> storage_;
    std::array<bool, kLines> used_{};
    int size_ = 0;
};

class InsertProcessor {
public:
    void prepare(double sampleRate, int maxBlock) {
        filter_.setCombLines(nullptr, nullptr, 0); // the pool was (re)allocated: forget any old line first
        filter_.prepare(sampleRate);
        shaper_.prepare(sampleRate);
        dist_.prepare(sampleRate);
        ring_.prepare(sampleRate);
        resonator_.prepare(sampleRate);
        flanger_.prepare(sampleRate);
        formant_.prepare(sampleRate);
        dryL_.assign(static_cast<size_t>(std::max(1, maxBlock)), 0.0f);
        dryR_.assign(dryL_.size(), 0.0f);
        kind_ = InsertKind::Off;
        combLine_ = nullptr;
    }

    void reset(CombPool& pool) noexcept {
        releaseComb(pool);
        resetKinds();
        kind_ = InsertKind::Off;
    }

    // In place on l / r (r may be nullptr); n <= the prepared block size.
    void process(const InsertParameters& p, const CurveTable& table, CombPool& pool, float* l, float* r, int n, float note) noexcept {
        if (p.kind != kind_) { // switched: start the new kind from rest (and with a fresh line)
            releaseComb(pool);
            kind_ = p.kind;
            resetKinds();
            mix_ = p.mix;
        }
        const bool comb = kind_ == InsertKind::Filter && isCombFilter(p.filter.type);
        const bool needsLine = comb || kind_ == InsertKind::Flanger;
        if (needsLine && combLine_ == nullptr) {
            if ((combLine_ = pool.claim()) != nullptr && comb)
                filter_.setCombLines(combLine_, combLine_ + pool.mask() + 1, pool.mask());
        } else if (!needsLine && combLine_ != nullptr) {
            releaseComb(pool);
        }
        if (kind_ == InsertKind::Off)
            return;

        const float mixStart = mix_, mixEnd = std::clamp(p.mix, 0.0f, 1.0f);
        mix_ = mixEnd;
        const bool dry = mixStart < 1.0f || mixEnd < 1.0f;
        if (dry) {
            std::copy_n(l, n, dryL_.begin());
            if (r != nullptr)
                std::copy_n(r, n, dryR_.begin());
        }

        switch (kind_) {
        case InsertKind::Filter: filter_.process(p.filter, l, r, n, note); break;
        case InsertKind::Shaper: shaper_.process(p.shaper, table, l, r, n); break;
        case InsertKind::Distortion: dist_.process(p.dist, l, r, n); break;
        case InsertKind::Ring: ring_.process(p.ring, l, r, n, note); break;
        case InsertKind::Resonator: resonator_.process(p.resonator, l, r, n, note); break;
        case InsertKind::Flanger: flanger_.process(p.flanger, combLine_, pool.mask(), l, r, n); break;
        case InsertKind::Formant: formant_.process(p.formant, l, r, n); break;
        case InsertKind::Off:
        case InsertKind::Count: break;
        }

        if (dry) {
            const float dm = n > 0 ? (mixEnd - mixStart) / static_cast<float>(n) : 0.0f;
            for (int i = 0; i < n; ++i) {
                const float m = mixStart + dm * static_cast<float>(i);
                const auto is = static_cast<size_t>(i);
                l[i] = dryL_[is] + (l[i] - dryL_[is]) * m;
                if (r != nullptr)
                    r[i] = dryR_[is] + (r[i] - dryR_[is]) * m;
            }
        }
    }

private:
    void resetKinds() noexcept {
        filter_.reset();
        shaper_.reset();
        dist_.reset();
        ring_.reset();
        resonator_.reset();
        flanger_.reset();
        formant_.reset();
    }

    void releaseComb(CombPool& pool) noexcept {
        if (combLine_ == nullptr)
            return;
        pool.release(combLine_);
        combLine_ = nullptr;
        filter_.setCombLines(nullptr, nullptr, 0);
    }

    FilterSlot filter_;
    Shaper shaper_;
    Distortion dist_;
    RingMod ring_;
    Resonator resonator_;
    Flanger flanger_;
    Formant formant_;
    InsertKind kind_ = InsertKind::Off;
    float mix_ = 1.0f;
    float* combLine_ = nullptr;
    std::vector<float> dryL_, dryR_;
};


// A voice's modulated values for one path: inserts with modulated settings point at the voice's copy;
// lane volume / pan are overridden for the lanes whose bit is set.
struct PathOverrides {
    std::array<const InsertParameters*, kInsertsPerPath> inserts{};
    std::array<float, kNumLanes> volume{}, pan{};
    unsigned volumeSet = 0, panSet = 0; // bit per lane
};

class PathProcessor {
public:
    void prepare(double sampleRate, int maxBlock, CombPool& pool) {
        pool_ = &pool;
        for (auto& ins : inserts_)
            ins.prepare(sampleRate, maxBlock);
        reset();
    }

    void reset() noexcept {
        for (auto& ins : inserts_)
            ins.reset(*pool_);
        primed_ = 0;
        wasFed_ = 0;
        peakL_.fill(0.0f);
        peakR_.fill(0.0f);
    }

    // For meters: a lane's peak output (after its volume and pan) over the last block, 0 when it was not
    // fed; ch 0 = left, 1 = right.
    float lanePeak(int lane, int ch) const noexcept {
        return (ch == 0 ? peakL_ : peakR_)[static_cast<size_t>(lane)];
    }

    // laneL / laneR: kNumLanes stereo buffers [0..n) holding each lane's input (summed by the caller), used
    // in place. fed: bit per lane that has input (silent lanes are skipped). Adds the path's output to
    // outL / outR. `note` (MIDI, fractional) drives the filters' key tracking.
    void process(const PathParameters& p, const PathCurveTables& tables, float* const* laneL, float* const* laneR, unsigned fed,
                 float* outL, float* outR, int n, float note, const PathOverrides* ov = nullptr,
                 float* const* busL = nullptr, float* const* busR = nullptr) noexcept {
        const float invN = n > 0 ? 1.0f / static_cast<float>(n) : 0.0f;
        for (int lane = 0; lane < kNumLanes; ++lane) {
            const unsigned bit = 1u << lane;
            const auto ls = static_cast<size_t>(lane);
            const auto& lp = p.lanes[ls];
            if ((fed & bit) == 0) {
                peakL_[ls] = peakR_[ls] = 0.0f;
                if ((wasFed_ & bit) != 0)
                    resetLane(lp, lane); // hand back the comb lines; the next input starts from rest
                continue;
            }
            float* l = laneL[lane];
            float* r = laneR[lane];
            for (int k = 0; k < std::min(lp.count, kInsertsPerPath); ++k) {
                const auto idx = static_cast<size_t>(lp.order[static_cast<size_t>(k)] % kInsertsPerPath);
                const InsertParameters* ip = ov != nullptr ? ov->inserts[idx] : nullptr;
                if (ip == nullptr)
                    ip = &p.inserts[idx];
                inserts_[idx].process(*ip, tables[idx], *pool_, l, r, n, note);
            }

            // Volume and pan, ramped from the last block's gains
            const float vol = std::clamp(ov != nullptr && (ov->volumeSet & bit) != 0 ? ov->volume[ls] : lp.volume, 0.0f, 1.0f);
            const float pan = std::clamp(ov != nullptr && (ov->panSet & bit) != 0 ? ov->pan[ls] : lp.pan, -1.0f, 1.0f);
            const float gl = vol * std::sqrt(1.0f - pan), gr = vol * std::sqrt(1.0f + pan);
            if ((primed_ & bit) == 0) {
                gainL_[ls] = gl;
                gainR_[ls] = gr;
                primed_ |= bit;
            }
            const float l0 = gainL_[ls], r0 = gainR_[ls], dl = (gl - l0) * invN, dr = (gr - r0) * invN;
            gainL_[ls] = gl;
            gainR_[ls] = gr;

            const int to = lp.target(lane);
            const int bus = to < 0 && busL != nullptr ? lp.bus() : 0; // busL / busR: kNumBuses buffers
            float* dstL = to >= 0 ? laneL[to] : bus > 0 ? busL[bus - 1] : outL;
            float* dstR = to >= 0 ? laneR[to] : bus > 0 ? busR[bus - 1] : outR;
            if (to >= 0)
                fed |= 1u << to;
            float peakL = 0.0f, peakR = 0.0f;
            for (int i = 0; i < n; ++i) {
                const float fi = static_cast<float>(i);
                const float ol = l[i] * (l0 + dl * fi), orr = r[i] * (r0 + dr * fi);
                dstL[i] += ol;
                dstR[i] += orr;
                peakL = std::max(peakL, std::abs(ol));
                peakR = std::max(peakR, std::abs(orr));
            }
            peakL_[ls] = peakL;
            peakR_[ls] = peakR;
        }
        wasFed_ = fed;
        // Pool slots no lane runs any more: hand back their state
        const std::uint32_t dropped = ran_ & ~p.used;
        if (dropped != 0)
            for (int s = 0; s < kInsertsPerPath; ++s)
                if ((dropped >> s & 1u) != 0)
                    inserts_[static_cast<size_t>(s)].reset(*pool_);
        ran_ = p.used;
    }

private:
    void resetLane(const LaneParameters& lp, int lane) noexcept {
        for (int k = 0; k < std::min(lp.count, kInsertsPerPath); ++k)
            inserts_[static_cast<size_t>(lp.order[static_cast<size_t>(k)] % kInsertsPerPath)].reset(*pool_);
        primed_ &= ~(1u << lane);
    }

    std::array<InsertProcessor, kInsertsPerPath> inserts_{};
    std::uint32_t ran_ = 0;
    std::array<float, kNumLanes> gainL_{}, gainR_{}, peakL_{}, peakR_{};
    CombPool* pool_ = nullptr;
    unsigned wasFed_ = 0, primed_ = 0;
};

} // namespace moder
