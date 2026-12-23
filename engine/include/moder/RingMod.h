#pragma once

#include "moder/Halfband.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace moder {

// Ring modulator / frequency shifter against an internal sine carrier.
//   Ring        x * carrier: sum and difference frequencies, no dry
//   AM          x * (1 + carrier) / 2: the dry plus sidebands
//   Shift Up    single-sideband: every partial moves up by the carrier frequency (inharmonic)
//   Shift Down  ... moves down
// The carrier follows the note (ratio x the note's frequency: harmonic at integer ratios) or is fixed in
// Hz. Runs 2x oversampled (the sum frequencies stay clear of the base rate's Nyquist longer).
// Frequency shifting splits the signal into an analytic pair with Olli Niemitalo's allpass Hilbert
// transformer (two chains of four 2nd-order allpasses, ~90 degrees across nearly the whole band).
enum class RingMode : int { Ring = 0, Am, ShiftUp, ShiftDown, Count }; // append only

struct RingSettings {
    RingMode mode = RingMode::Ring;
    bool keyTrack = true; // carrier = ratio * note frequency, else hz
    float ratio = 1.0f;   // 0.125..16
    float hz = 100.0f;    // 1..5000
};

class RingMod {
public:
    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        reset();
    }

    void reset() noexcept {
        for (auto& c : chans_)
            c = {};
        cos_ = 1.0;
        sin_ = 0.0;
    }

    static double carrierHz(const RingSettings& s, float note) noexcept {
        if (!s.keyTrack)
            return std::clamp(static_cast<double>(s.hz), 0.0, 20000.0);
        const double noteHz = 440.0 * std::exp2((static_cast<double>(note) - 69.0) / 12.0);
        return std::clamp(static_cast<double>(s.ratio), 0.0, 64.0) * noteHz;
    }

    // In place on l / r (r may be nullptr). `note`: the MIDI note played (fractional), for key tracking.
    void process(const RingSettings& s, float* l, float* r, int n, float note) noexcept {
        const double highRate = 2.0 * sampleRate_;
        const double f = std::min(carrierHz(s, note), 0.45 * highRate);
        const double w = 6.283185307179586 * f / highRate;
        const double cw = std::cos(w), sw = std::sin(w);
        const RingMode mode = s.mode;

        for (int i = 0; i < n; ++i) {
            double out[2][2]; // [channel][high-rate sample]
            double carrier[2][2];
            for (int k = 0; k < 2; ++k) {
                carrier[k][0] = cos_;
                carrier[k][1] = sin_;
                const double c = cos_ * cw - sin_ * sw;
                sin_ = sin_ * cw + cos_ * sw;
                cos_ = c;
            }
            for (int ch = 0; ch < 2; ++ch) {
                float* x = ch == 0 ? l : r;
                if (x == nullptr)
                    continue;
                auto& c = chans_[static_cast<size_t>(ch)];
                double up[2];
                c.hb.up(static_cast<double>(x[i]), up[0], up[1]);
                for (int k = 0; k < 2; ++k) {
                    const double v = up[k], co = carrier[k][0], si = carrier[k][1];
                    switch (mode) {
                    case RingMode::Am:
                        out[ch][k] = v * 0.5 * (1.0 + co);
                        break;
                    case RingMode::ShiftUp:
                    case RingMode::ShiftDown: {
                        double re, im;
                        c.hilbert.process(v, re, im);
                        // (re, im) is analytic with im leading: re*cos + im*sin moves every partial up
                        out[ch][k] = mode == RingMode::ShiftUp ? re * co + im * si : re * co - im * si;
                        break;
                    }
                    case RingMode::Ring:
                    case RingMode::Count:
                    default:
                        out[ch][k] = v * co;
                        break;
                    }
                }
                x[i] = static_cast<float>(c.hb.down(out[ch][0], out[ch][1]));
            }
        }
        // keep the rotator on the unit circle
        const double norm = 1.0 / std::sqrt(cos_ * cos_ + sin_ * sin_);
        cos_ *= norm;
        sin_ *= norm;
    }

private:
    // Two allpass chains whose outputs are ~90 degrees apart (the first one delayed by a sample).
    class Hilbert {
    public:
        void process(double x, double& re, double& im) noexcept {
            re = delayed_;
            delayed_ = run(a_, kA, x);
            im = run(b_, kB, x);
        }

    private:
        struct Stage {
            double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        };
        using Chain = std::array<Stage, 4>;
        static double run(Chain& chain, const std::array<double, 4>& coeffs, double x) noexcept {
            for (size_t i = 0; i < chain.size(); ++i) {
                auto& s = chain[i];
                const double a2 = coeffs[i] * coeffs[i];
                const double y = a2 * (x + s.y2) - s.x2;
                s.x2 = s.x1;
                s.x1 = x;
                s.y2 = s.y1;
                s.y1 = y;
                x = y;
            }
            return x;
        }
        static constexpr std::array<double, 4> kA{0.6923878, 0.9360654322959, 0.9882295226860, 0.9987488452737};
        static constexpr std::array<double, 4> kB{0.4021921162426, 0.8561710882420, 0.9722909545651, 0.9952884791278};
        Chain a_{}, b_{};
        double delayed_ = 0.0;
    };

    struct Chan {
        Halfband2x hb;
        Hilbert hilbert;
    };

    std::array<Chan, 2> chans_{};
    double sampleRate_ = 48000.0;
    double cos_ = 1.0, sin_ = 0.0;
};

} // namespace moder
