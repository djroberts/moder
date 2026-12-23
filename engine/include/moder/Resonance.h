#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace moder {

// Three insert effects built on tuned band-passes and a short delay:
//   Resonator  eight resonant band-passes at the note's partials (harmonic, odd, a bar's or a bell's
//              modes): plucked / struck / metallic bodies that ring at the note
//   Formant    five band-passes at a vowel's formants, morphing A > E > I > O > U
//   Flanger    a short delay swept by an LFO, with feedback: jet sweeps and metallic combs
// The band-passes are Andrew Simper's trapezoidal SVF (stable under fast coefficient changes); their
// coefficients ramp across each block, so modulation does not zipper.

// A bank of up to N stereo band-passes (unity peak gain), each with its own gain.
template <int N>
class BandBank {
public:
    struct Band {
        float hz = 1000.0f, q = 1.0f, gain = 0.0f; // gain 0 = off
    };

    void reset() noexcept {
        for (auto& s : state_)
            s = {};
        primed_ = false;
    }

    // Adds the bank's output (sum of gain * band-pass) of x to out; in == out is fine (the input is read first).
    void process(const std::array<Band, N>& bands, double sampleRate, float* l, float* r, int n) noexcept {
        std::array<Coeff, N> target{};
        for (int b = 0; b < N; ++b) {
            const auto& band = bands[static_cast<size_t>(b)];
            auto& c = target[static_cast<size_t>(b)];
            const double hz = std::clamp(static_cast<double>(band.hz), 10.0, 0.49 * sampleRate);
            c.g = static_cast<float>(std::tan(3.141592653589793 * hz / sampleRate));
            c.k = 1.0f / std::clamp(band.q, 0.3f, 30000.0f);
            c.gain = band.hz < 0.47 * sampleRate ? band.gain : 0.0f; // above Nyquist: silent
        }
        if (!primed_) {
            coeff_ = target;
            primed_ = true;
        }
        const float invN = n > 0 ? 1.0f / static_cast<float>(n) : 0.0f;
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i + 1) * invN;
            const float xl = l[i], xr = r != nullptr ? r[i] : 0.0f;
            float yl = 0.0f, yr = 0.0f;
            for (int b = 0; b < N; ++b) {
                const auto bs = static_cast<size_t>(b);
                const auto& c0 = coeff_[bs];
                const auto& c1 = target[bs];
                const float gain = c0.gain + (c1.gain - c0.gain) * t;
                if (gain == 0.0f && c1.gain == 0.0f)
                    continue;
                const float g = c0.g + (c1.g - c0.g) * t, k = c0.k + (c1.k - c0.k) * t;
                const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
                auto& s = state_[bs];
                yl += gain * k * tick(s.l, xl, a1, a2, a3);
                if (r != nullptr)
                    yr += gain * k * tick(s.r, xr, a1, a2, a3);
            }
            l[i] = yl;
            if (r != nullptr)
                r[i] = yr;
        }
        coeff_ = target;
    }

    // The analog band-pass's magnitude at hz (for displays).
    static float magnitude(const Band& band, float hz) noexcept {
        if (band.gain == 0.0f || band.hz <= 0.0f)
            return 0.0f;
        const float x = hz / band.hz, q = std::max(band.q, 0.3f);
        const float a = 1.0f - x * x, b = x / q;
        return band.gain * b / std::sqrt(a * a + b * b);
    }

private:
    struct Ic {
        float ic1 = 0.0f, ic2 = 0.0f;
    };
    struct Chan2 {
        Ic l, r;
    };
    struct Coeff {
        float g = 0.0f, k = 1.0f, gain = 0.0f;
    };
    static float tick(Ic& s, float x, float a1, float a2, float a3) noexcept {
        const float v3 = x - s.ic2;
        const float v1 = a1 * s.ic1 + a2 * v3;
        const float v2 = s.ic2 + a2 * s.ic1 + a3 * v3;
        s.ic1 = 2.0f * v1 - s.ic1;
        s.ic2 = 2.0f * v2 - s.ic2;
        if (!std::isfinite(s.ic1) || !std::isfinite(s.ic2))
            s = {};
        return v1;
    }

    std::array<Chan2, N> state_{};
    std::array<Coeff, N> coeff_{};
    bool primed_ = false;
};

//==============================================================================
enum class ResonatorMode : int { Harmonic = 0, Odd, Bar, Bell, Count }; // append only

struct ResonatorSettings {
    ResonatorMode mode = ResonatorMode::Harmonic;
    float tune = 0.0f;      // semitones from the note, -24..24
    float decayMs = 400.0f; // ring time (to -60 dB) of the lowest partial, 10..5000 ms
    float bright = 0.5f;    // 0..1: how loud (and how long) the upper partials ring
};

class Resonator {
public:
    static constexpr int kPartials = 8;
    using Bank = BandBank<kPartials>;

    static float ratio(ResonatorMode mode, int k) noexcept {
        static constexpr float bar[kPartials] = {1.0f, 2.756f, 5.404f, 8.933f, 13.345f, 18.638f, 24.81f, 31.86f};
        static constexpr float bell[kPartials] = {1.0f, 1.2f, 1.5f, 2.0f, 2.5f, 2.67f, 3.0f, 4.0f};
        switch (mode) {
        case ResonatorMode::Odd: return static_cast<float>(2 * k + 1);
        case ResonatorMode::Bar: return bar[k];
        case ResonatorMode::Bell: return bell[k];
        case ResonatorMode::Harmonic:
        case ResonatorMode::Count: break;
        }
        return static_cast<float>(k + 1);
    }

    // The partials' bands for a note (MIDI, fractional).
    static std::array<Bank::Band, kPartials> bands(const ResonatorSettings& s, float note) noexcept {
        const float mode = std::clamp(static_cast<float>(s.mode), 0.0f, static_cast<float>(ResonatorMode::Count) - 1.0f);
        const auto m = static_cast<ResonatorMode>(static_cast<int>(mode));
        const float f0 = 440.0f * std::exp2((note + std::clamp(s.tune, -48.0f, 48.0f) - 69.0f) / 12.0f);
        const float bright = std::clamp(s.bright, 0.0f, 1.0f);
        const float tilt = 2.0f * (1.0f - bright);          // gain ~ ratio^-tilt
        const float damp = 0.8f * (1.0f - bright) + 0.1f;   // decay ~ ratio^-damp
        const float t60 = std::clamp(s.decayMs, 1.0f, 20000.0f) * 0.001f;
        std::array<Bank::Band, kPartials> out{};
        for (int k = 0; k < kPartials; ++k) {
            const float rt = ratio(m, k);
            auto& b = out[static_cast<size_t>(k)];
            b.hz = f0 * rt;
            const float t = t60 * std::pow(rt, -damp);
            b.q = 3.14159265f * b.hz * t / 6.9078f; // bandwidth = ln(1000) / (pi * T60)
            b.gain = std::pow(rt, -tilt);
        }
        return out;
    }

    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        reset();
    }
    void reset() noexcept { bank_.reset(); }

    void process(const ResonatorSettings& s, float* l, float* r, int n, float note) noexcept {
        bank_.process(bands(s, note), sampleRate_, l, r, n);
    }

private:
    Bank bank_;
    double sampleRate_ = 48000.0;
};

//==============================================================================
struct FormantSettings {
    float vowel = 0.0f;  // 0..4: A, E, I, O, U (morphing between neighbours)
    float shift = 0.0f;  // semitones, -12..12: all formants up or down (smaller / larger throat)
    float sharp = 0.35f; // 0..1: narrower formants (more resonant)
};

class Formant {
public:
    static constexpr int kBands = 5;
    static constexpr float kMakeup = 2.5f;
    using Bank = BandBank<kBands>;

    static std::array<Bank::Band, kBands> bands(const FormantSettings& s) noexcept {
        // A tenor's formants: frequency (Hz), level (dB), bandwidth (Hz)
        struct Vowel {
            float hz[kBands], db[kBands], bw[kBands];
        };
        static constexpr Vowel vowels[5] = {
            {{650, 1080, 2650, 2900, 3250}, {0, -6, -7, -8, -22}, {80, 90, 120, 130, 140}},   // A
            {{400, 1700, 2600, 3200, 3580}, {0, -14, -12, -14, -20}, {70, 80, 100, 120, 120}}, // E
            {{290, 1870, 2800, 3250, 3540}, {0, -15, -18, -20, -30}, {40, 90, 100, 120, 120}}, // I
            {{400, 800, 2600, 2800, 3000}, {0, -10, -12, -12, -26}, {40, 80, 100, 120, 120}},  // O
            {{350, 600, 2700, 2900, 3300}, {0, -20, -17, -14, -26}, {40, 60, 100, 120, 120}},  // U
        };
        const float v = std::clamp(s.vowel, 0.0f, 4.0f);
        const int i = std::min(3, static_cast<int>(v));
        const float t = v - static_cast<float>(i);
        const auto& a = vowels[i];
        const auto& b = vowels[i + 1];
        const float shift = std::exp2(std::clamp(s.shift, -24.0f, 24.0f) / 12.0f);
        const float width = std::exp2(1.0f - 3.0f * std::clamp(s.sharp, 0.0f, 1.0f));
        std::array<Bank::Band, kBands> out{};
        for (int k = 0; k < kBands; ++k) {
            auto& band = out[static_cast<size_t>(k)];
            band.hz = std::exp(std::log(a.hz[k]) + (std::log(b.hz[k]) - std::log(a.hz[k])) * t) * shift;
            const float bw = (a.bw[k] + (b.bw[k] - a.bw[k]) * t) * width * std::sqrt(shift);
            band.q = band.hz / bw;
            band.gain = kMakeup * std::pow(10.0f, (a.db[k] + (b.db[k] - a.db[k]) * t) / 20.0f);
        }
        return out;
    }

    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        reset();
    }
    void reset() noexcept { bank_.reset(); }

    void process(const FormantSettings& s, float* l, float* r, int n) noexcept { bank_.process(bands(s), sampleRate_, l, r, n); }

private:
    Bank bank_;
    double sampleRate_ = 48000.0;
};

//==============================================================================
struct FlangerSettings {
    float rateHz = 0.3f;   // LFO, 0.02..10 Hz
    float depth = 0.6f;    // 0..1: how far the delay sweeps
    float delayMs = 2.0f;  // the sweep's centre, 0.1..15 ms
    float feedback = 0.5f; // -1..1 (negative: odd-harmonic, hollow combs)
};

// Needs a stereo delay line (lent by the voice's CombPool, power-of-two sized); without one it passes its
// input through. The right channel's LFO runs a quarter turn ahead.
class Flanger {
public:
    static constexpr float kMaxFeedback = 0.9f;

    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        reset();
    }
    void reset() noexcept {
        write_ = 0;
        phase_ = 0.0;
        delay_ = -1.0f;
    }

    // The swept delay at the centre of its travel, through the feedback (for displays): out / in at hz.
    static float magnitude(const FlangerSettings& s, float hz) noexcept {
        const float fb = std::clamp(s.feedback, -1.0f, 1.0f) * kMaxFeedback;
        const float in = 1.0f - 0.6f * std::abs(fb);
        const double w = 6.283185307179586 * hz * std::clamp(s.delayMs, 0.05f, 50.0f) * 0.001;
        const std::complex<double> z = std::polar(1.0, -w);
        const auto h = 0.5 * (1.0 + static_cast<double>(in) * z / (1.0 - static_cast<double>(fb) * z));
        return static_cast<float>(std::abs(h));
    }

    // line: left then right, each mask + 1 floats (zeroed when lent).
    void process(const FlangerSettings& s, float* line, int mask, float* l, float* r, int n) noexcept {
        if (line == nullptr || mask < 64)
            return;
        float* bufs[2] = {line, line + mask + 1};
        const float fb = std::clamp(s.feedback, -1.0f, 1.0f) * kMaxFeedback;
        const float in = 1.0f - 0.6f * std::abs(fb);
        const float depth = std::clamp(s.depth, 0.0f, 1.0f) * 0.9f;
        const float target = std::clamp(s.delayMs, 0.05f, 50.0f) * 0.001f * static_cast<float>(sampleRate_);
        if (delay_ < 0.0f)
            delay_ = target;
        const float glide = 1.0f - std::exp(-1.0f / (0.02f * static_cast<float>(sampleRate_))); // 20 ms
        const double dphase = 6.283185307179586 * std::clamp(static_cast<double>(s.rateHz), 0.0, 40.0) / sampleRate_;
        const float maxDelay = static_cast<float>(mask) - 4.0f;

        for (int i = 0; i < n; ++i) {
            delay_ += (target - delay_) * glide;
            for (int ch = 0; ch < 2; ++ch) {
                float* x = ch == 0 ? l : r;
                if (x == nullptr)
                    continue;
                const float lfo = static_cast<float>(std::sin(phase_ + (ch == 0 ? 0.0 : 1.5707963267948966)));
                const float d = std::clamp(delay_ * (1.0f + depth * lfo), 2.5f, maxDelay);
                float* buf = bufs[ch];
                const float pos = static_cast<float>(write_) - d;
                const float fl = std::floor(pos);
                const int idx = static_cast<int>(fl);
                const float f = pos - fl;
                const float xm1 = buf[(idx - 1) & mask], x0 = buf[idx & mask], x1 = buf[(idx + 1) & mask], x2 = buf[(idx + 2) & mask];
                // 4-point Hermite
                const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                const float tap = ((c3 * f + c2) * f + c1) * f + x0;
                float w = x[i] * in + fb * tap;
                if (!std::isfinite(w))
                    w = 0.0f;
                buf[write_ & mask] = w;
                x[i] = 0.5f * (x[i] + tap);
            }
            write_ = (write_ + 1) & mask;
            phase_ += dphase;
            if (phase_ > 6.283185307179586)
                phase_ -= 6.283185307179586;
        }
    }

private:
    double sampleRate_ = 48000.0;
    double phase_ = 0.0;
    float delay_ = -1.0f;
    int write_ = 0;
};

} // namespace moder
