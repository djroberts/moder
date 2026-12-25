#pragma once

// The 4-op / 2-op FM chip models of voice mode (FmChipModel): their envelope generator, key codes, detune and
// multiplier tables, LFOs, waveforms and output stage, after the documented behaviour of the chips (the same
// structure as the open emulators: a 10-bit attenuation envelope clocked at the chip's own rate, increments
// from the rate's shift / pattern tables, exponential attack, linear-in-dB decays).
//
// Attenuation units: 1024 = 96 dB (0.09375 dB each, 64 = 6 dB = half amplitude).

#include "moder/Fm.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace moder::fmchip {

// The chips' own sample rates (their usual clocks), Hz.
inline double chipRate(FmChipModel m) noexcept {
    switch (m) {
    case FmChipModel::Arcade4: return 3579545.0 / 64.0;   // ~55.9 kHz
    case FmChipModel::Console4: return 7670453.0 / 144.0; // ~53.3 kHz
    case FmChipModel::Pc: return 14318180.0 / 288.0;      // ~49.7 kHz
    default: return 48000.0;
    }
}
// Envelope clock: every 3rd chip sample on the 4-op chips, every sample on the PC chip.
inline double egClock(FmChipModel m) noexcept { return m == FmChipModel::Pc ? chipRate(m) : chipRate(m) / 3.0; }

// Key code 0..31 (block * 4 + position in the octave), from a MIDI note.
inline int keyCode(int midinote) noexcept {
    const int block = std::clamp(midinote / 12 - 1, 0, 7);
    return std::clamp(block * 4 + (midinote % 12) / 3, 0, 31);
}

// Frequency multiple of an operator.
inline double mulRatio(FmChipModel m, int mul) noexcept {
    mul = std::clamp(mul, 0, 15);
    if (m == FmChipModel::Pc) {
        static constexpr std::array<double, 16> t = {0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15};
        return t[static_cast<size_t>(mul)];
    }
    return mul == 0 ? 0.5 : static_cast<double>(mul);
}
inline double dt2Ratio(int dt2) noexcept {
    static constexpr std::array<double, 4> t = {1.0, 1.41, 1.57, 1.73};
    return t[static_cast<size_t>(std::clamp(dt2, 0, 3))];
}
// DT1: a small fixed offset in Hz that grows with the key code (the chips' detune table, in 2^-20 of a cycle per chip sample).
inline double dt1Hz(FmChipModel m, int dt1, int kc) noexcept {
    static constexpr std::array<std::array<std::uint8_t, 4>, 32> t = {{
        {0, 0, 1, 2}, {0, 0, 1, 2}, {0, 0, 1, 2}, {0, 0, 1, 2}, {0, 1, 2, 2}, {0, 1, 2, 3}, {0, 1, 2, 3}, {0, 1, 2, 3},
        {0, 1, 2, 4}, {0, 1, 3, 4}, {0, 1, 3, 4}, {0, 1, 3, 5}, {0, 2, 4, 5}, {0, 2, 4, 6}, {0, 2, 4, 6}, {0, 2, 5, 7},
        {0, 2, 5, 8}, {0, 3, 6, 8}, {0, 3, 6, 9}, {0, 3, 7, 10}, {0, 4, 8, 11}, {0, 4, 8, 12}, {0, 4, 9, 13}, {0, 5, 10, 14},
        {0, 5, 11, 16}, {0, 6, 12, 17}, {0, 6, 13, 19}, {0, 7, 14, 20}, {0, 8, 16, 22}, {0, 8, 16, 22}, {0, 8, 16, 22}, {0, 8, 16, 22},
    }};
    if (m == FmChipModel::Pc || dt1 == 0)
        return 0.0;
    const int a = std::min(std::abs(dt1), 3);
    const double hz = t[static_cast<size_t>(std::clamp(kc, 0, 31))][static_cast<size_t>(a)] * chipRate(m) / 1048576.0;
    return dt1 < 0 ? -hz : hz;
}

// ---------------------------------------------------------------------------------------------
// Envelope generator

class Envelope {
public:
    enum State : std::uint8_t { Attack, Decay, Sustain, Release };

    // Set up for a note (keeps the current attenuation on a retrigger, as the chips do).
    void init(const FmOperator::Chip& c, FmChipModel m, int kc, double sampleRate, bool retrigger) noexcept {
        const bool pc = m == FmChipModel::Pc;
        // rate key scaling
        int ksr;
        if (pc)
            ksr = c.ks > 0 ? kc / 2 : kc / 8;
        else
            ksr = kc >> (3 - std::clamp(static_cast<int>(c.ks), 0, 3));
        auto eff = [&](int r, int mult) { return r <= 0 ? 0 : std::min(63, r * mult + ksr); };
        if (pc) {
            rates_ = {eff(c.ar & 15, 4), eff(c.d1r & 15, 4), c.sustain ? 0 : eff(c.rr & 15, 4), eff(c.rr & 15, 4)};
        } else {
            rates_ = {eff(c.ar & 31, 2), eff(c.d1r & 31, 2), eff(c.d2r & 31, 2), std::min(63, (c.rr & 15) * 4 + 2 + ksr)};
        }
        const int sl = c.sl & 15;
        sustainLevel_ = sl == 15 ? 0x3e0 : sl << 5;
        ssg_ = m == FmChipModel::Console4 ? (c.ssg & 15) : 0;
        step_ = egClock(m) / std::max(sampleRate, 1.0);
        if (!retrigger) {
            att_ = 0x3ff;
            counter_ = 0;
            phase_ = 0.0;
        }
        keyOn();
    }
    void keyOn() noexcept {
        state_ = Attack;
        invert_ = false;
        if (rates_[0] >= 62)
            att_ = 0;
    }
    void keyOff() noexcept {
        if (state_ == Release)
            return;
        if ((ssg_ & 8) && invert_ != ((ssg_ & 4) != 0))
            att_ = (0x200 - att_) & 0x3ff; // bake the inverted output in, as the chip does
        invert_ = false;
        state_ = Release;
    }
    // Attenuation 0..1023 for this host sample.
    int process() noexcept {
        phase_ += step_;
        while (phase_ >= 1.0) {
            phase_ -= 1.0;
            tick();
        }
        if ((ssg_ & 8) && state_ != Release && invert_ != ((ssg_ & 4) != 0))
            return (0x200 - att_) & 0x3ff;
        return att_;
    }
    State state() const noexcept { return state_; }
    int attenuation() const noexcept { return att_; }

    // The increment of rate `r` (0..63) at EG counter value `counter` (0 = no step this tick).
    static int increment(int r, std::uint32_t counter) noexcept {
        if (r <= 0)
            return 0;
        static constexpr std::array<std::array<std::uint8_t, 8>, 4> low = {{
            {0, 1, 0, 1, 0, 1, 0, 1}, {0, 1, 0, 1, 1, 1, 0, 1}, {0, 1, 1, 1, 0, 1, 1, 1}, {0, 1, 1, 1, 1, 1, 1, 1}}};
        static constexpr std::array<std::array<std::uint8_t, 8>, 4> high = {{
            {1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 2, 1, 1, 1, 2}, {1, 2, 1, 2, 1, 2, 1, 2}, {1, 2, 2, 2, 1, 2, 2, 2}}};
        if (r < 48) {
            const int shift = 11 - (r >> 2);
            if (counter & ((1u << shift) - 1))
                return 0;
            return low[static_cast<size_t>(r & 3)][(counter >> shift) & 7];
        }
        if (r >= 60)
            return 8;
        return high[static_cast<size_t>(r & 3)][counter & 7] << ((r - 48) >> 2);
    }

private:
    void tick() noexcept {
        ++counter_;
        const int r = rates_[state_];
        int inc = increment(r, counter_);
        if (state_ == Attack) {
            if (r >= 62) {
                att_ = 0;
            } else if (inc > 0 && att_ > 0) {
                att_ += ((~att_) * inc) >> 4;
            }
            if (att_ <= 0) {
                att_ = 0;
                state_ = Decay;
            }
            return;
        }
        if (ssg_ & 8) {
            // looping envelopes: 4x the decay steps below half, then hold / repeat / alternate at the bottom
            if (state_ != Release) {
                inc = att_ < 0x200 ? inc * 4 : 0;
                if (att_ >= 0x200) {
                    if (ssg_ & 2)
                        invert_ = (ssg_ & 1) ? true : !invert_;
                    if (!(ssg_ & 1)) {
                        att_ = 0x3ff;
                        state_ = Attack;
                        if (rates_[0] >= 62)
                            att_ = 0;
                    } else {
                        att_ = 0x3ff;
                    }
                    return;
                }
            } else if (att_ >= 0x200) {
                att_ = 0x3ff;
                return;
            }
        }
        att_ = std::min(0x3ff, att_ + inc);
        if (state_ == Decay && att_ >= sustainLevel_)
            state_ = Sustain;
    }

    std::array<int, 4> rates_{};
    int att_ = 0x3ff, sustainLevel_ = 0;
    std::uint32_t counter_ = 0;
    double phase_ = 0.0, step_ = 1.0;
    State state_ = Release;
    std::uint8_t ssg_ = 0;
    bool invert_ = false;
};

namespace detail {
// Lookup tables for the audio path (built once at load): attenuation -> gain, and one sine cycle.
struct GainTable {
    std::array<float, 1024> t{};
    GainTable() noexcept {
        for (size_t i = 0; i < t.size(); ++i)
            t[i] = i >= 1023 ? 0.0f : static_cast<float>(std::exp2(-static_cast<double>(i) / 64.0));
    }
};
inline const GainTable kGain{};
struct SineTable {
    static constexpr int kSize = 4096;
    std::array<float, kSize + 1> t{};
    SineTable() noexcept {
        for (int i = 0; i <= kSize; ++i)
            t[static_cast<size_t>(i)] = static_cast<float>(std::sin(6.283185307179586 * i / kSize));
    }
};
inline const SineTable kSine{};
} // namespace detail

// Linear gain of an attenuation (0..1023 and beyond).
inline float gain(int att) noexcept {
    return att >= 1023 ? 0.0f : att <= 0 ? 1.0f : detail::kGain.t[static_cast<size_t>(att)];
}

// sin(2 pi ph) for ph in [0, 1), from the table.
inline float sineTurns(double ph) noexcept {
    const double x = ph * detail::SineTable::kSize;
    const int i = std::clamp(static_cast<int>(x), 0, detail::SineTable::kSize - 1);
    const float f = static_cast<float>(x - i);
    const auto a = detail::kSine.t[static_cast<size_t>(i)], b = detail::kSine.t[static_cast<size_t>(i) + 1];
    return a + (b - a) * f;
}

// Extra attenuation from total level and (PC) level key scaling.
inline int levelAttenuation(const FmOperator::Chip& c, FmChipModel m, int midinote) noexcept {
    int a = (c.tl & 127) << 3;
    if (m == FmChipModel::Pc) {
        a = (c.tl & 63) << 3;
        static constexpr std::array<double, 4> dbPerOct = {0.0, 1.5, 3.0, 6.0}; // (register order: 0, 3, 1.5, 6 dB in hardware bits)
        const double oct = std::max(0.0, (midinote - 48) / 12.0);
        a += static_cast<int>(dbPerOct[static_cast<size_t>(c.ksl & 3)] * oct / 0.09375);
    }
    return a;
}

// ---------------------------------------------------------------------------------------------
// Waveforms (the PC model's 8; the others are sine)

inline float wave(double turns, int w) noexcept {
    const double ph = turns - std::floor(turns);
    const auto s = [ph] { return sineTurns(ph); };
    const auto s2 = [ph] { const double d = ph * 2.0; return sineTurns(d - std::floor(d)); };
    switch (w & 7) {
    default: return s();
    case 1: return ph < 0.5 ? s() : 0.0f;                                         // half sine
    case 2: return std::abs(s());                                                  // abs sine
    case 3: return (ph < 0.25 || (ph >= 0.5 && ph < 0.75)) ? std::abs(s()) : 0.0f; // quarter pulses
    case 4: return ph < 0.5 ? s2() : 0.0f;                                         // double-speed sine, half
    case 5: return ph < 0.5 ? std::abs(s2()) : 0.0f;
    case 6: return ph < 0.5 ? 1.0f : -1.0f;                                        // square
    case 7: {                                                                      // derived square (exponential ramps)
        const double x = ph < 0.5 ? ph : ph - 0.5;
        const float e = gain(static_cast<int>(x * 1024.0));                        // (2^-(16x) = the gain of 1024x)
        return ph < 0.5 ? e : -e;
    }
    }
}

// ---------------------------------------------------------------------------------------------
// LFO: am 0..1 (unsigned) and pm -1..1, per host sample

class Lfo {
public:
    void set(const FmChipVoice& v, FmChipModel m, double sampleRate) noexcept {
        model_ = m;
        wave_ = v.lfoWave & 3;
        double hz = 0.0;
        if (m == FmChipModel::Arcade4)
            hz = 0.0081 * std::exp2(v.lfoFreq * 12.67 / 255.0);
        else if (m == FmChipModel::Console4) {
            static constexpr std::array<double, 8> t = {3.98, 5.56, 6.02, 6.37, 6.88, 9.63, 48.1, 72.2};
            hz = v.lfoOn ? t[static_cast<size_t>(std::min<int>(v.lfoFreq, 7))] : 0.0;
        } else if (m == FmChipModel::Pc)
            hz = 3.7; // tremolo; vibrato runs at 6.1 Hz
        inc_ = hz / std::max(sampleRate, 1.0);
        vibInc_ = 6.1 / std::max(sampleRate, 1.0);
    }
    void process(float& am, float& pm, std::uint32_t& rnd) noexcept {
        const double prev = phase_;
        phase_ += inc_;
        if (phase_ >= 1.0)
            phase_ -= 1.0;
        vib_ += vibInc_;
        if (vib_ >= 1.0)
            vib_ -= 1.0;
        const double tri = phase_ < 0.5 ? phase_ * 2.0 : 2.0 - phase_ * 2.0; // 0..1..0
        if (model_ == FmChipModel::Arcade4) {
            switch (wave_) {
            case 0: am = static_cast<float>(1.0 - phase_); pm = static_cast<float>(phase_ < 0.5 ? phase_ * 2.0 : phase_ * 2.0 - 2.0); break;
            case 1: am = phase_ < 0.5 ? 1.0f : 0.0f; pm = phase_ < 0.5 ? 1.0f : -1.0f; break;
            case 2: am = static_cast<float>(1.0 - tri); pm = static_cast<float>(phase_ < 0.25 ? phase_ * 4.0 : phase_ < 0.75 ? 2.0 - phase_ * 4.0 : phase_ * 4.0 - 4.0); break;
            default:
                if (phase_ < prev) { // a new random value per cycle
                    rnd = rnd * 1664525u + 1013904223u;
                    noise_ = static_cast<float>((rnd >> 8) & 0xffff) / 65535.0f;
                }
                am = noise_;
                pm = noise_ * 2.0f - 1.0f;
            }
        } else if (model_ == FmChipModel::Pc) {
            am = static_cast<float>(tri);
            pm = static_cast<float>(std::sin(vib_ * 6.283185307179586));
        } else {
            am = static_cast<float>(tri);
            pm = static_cast<float>(phase_ < 0.25 ? phase_ * 4.0 : phase_ < 0.75 ? 2.0 - phase_ * 4.0 : phase_ * 4.0 - 4.0);
        }
    }
    void reset() noexcept { phase_ = vib_ = 0.0; }

private:
    FmChipModel model_ = FmChipModel::Arcade4;
    double phase_ = 0.0, inc_ = 0.0, vib_ = 0.0, vibInc_ = 0.0;
    int wave_ = 2;
    float noise_ = 0.0f;
};

// Tremolo depth in attenuation units at am = 1, for an operator with its AM switch on.
inline float amDepth(const FmChipVoice& v, FmChipModel m) noexcept {
    double db = 0.0;
    switch (m) {
    case FmChipModel::Arcade4: { static constexpr std::array<double, 4> t = {0.0, 5.9, 11.8, 23.9}; db = t[v.ams & 3] * (v.amd & 127) / 127.0; break; }
    case FmChipModel::Console4: { static constexpr std::array<double, 4> t = {0.0, 1.4, 5.9, 11.8}; db = t[v.ams & 3]; break; }
    case FmChipModel::Pc: db = v.deepAm ? 4.8 : 1.0; break;
    default: break;
    }
    return static_cast<float>(db / 0.09375);
}
// Vibrato depth in cents at pm = 1 (PC: for operators with their VIB switch on).
inline float pmCents(const FmChipVoice& v, FmChipModel m) noexcept {
    switch (m) {
    case FmChipModel::Arcade4: { static constexpr std::array<double, 8> t = {0, 5, 10, 20, 50, 100, 400, 700}; return static_cast<float>(t[v.pms & 7] * (v.pmd & 127) / 127.0); }
    case FmChipModel::Console4: { static constexpr std::array<double, 8> t = {0, 3.4, 6.7, 10, 14, 20, 40, 80}; return static_cast<float>(t[v.pms & 7]); }
    case FmChipModel::Pc: return v.deepVib ? 14.0f : 7.0f;
    default: return 0.0f;
    }
}

// Phase deviation, in turns, of a modulator at full output; and of self-feedback per (sum of last two outputs) at cell 1.
constexpr float kIndexTurns = 4.0f;
constexpr float kFeedbackTurns = 1.0f;

// The output stage (character on): the operators' sum clipped as the chip does and quantised to its DAC.
inline float output(float y, FmChipModel m) noexcept {
    y = std::clamp(y, -1.0f, 1.0f);
    if (m == FmChipModel::Console4) {
        // 9-bit DAC with the ladder effect: a fixed step pushes every non-negative / negative level apart
        float q = std::round(y * 255.0f);
        q += q >= 0.0f ? 0.5f : -0.5f;
        return q / 256.0f;
    }
    const float steps = m == FmChipModel::Pc ? 4096.0f : 8192.0f;
    return std::round(y * steps) / steps;
}

} // namespace moder::fmchip
