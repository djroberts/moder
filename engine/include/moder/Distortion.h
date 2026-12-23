#pragma once

#include "moder/Halfband.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace moder {

// Classic fixed-curve distortion (the Shaper is the drawn-curve one). Drive into a curve, then the
// output gain. Shape is the second control; what it does depends on the mode:
//   Soft     tanh                          Shape: bias (asymmetry -> even harmonics)
//   Hard     clip at +-1                   Shape: bias
//   Fold     triangle wavefolder           Shape: bias (moves the fold points)
//   Sine     sine fold (smooth wrap)       Shape: bias
//   Rectify  rectifier, then soft clip     Shape: half wave (-1) .. full wave (+1)
//   Asym     diode-like: the negative half clips harder   Shape: how much harder
//   Crush    bit depth and sample rate     Drive: bits (16 -> 2), Shape: rate (full -> 1/64)
// Everything but Crush runs 2x oversampled; Crush aliases on purpose. A 10 Hz DC blocker follows.
enum class DistortionMode : int { Soft = 0, Hard, Fold, Sine, Rectify, Asym, Crush, Count }; // append only

struct DistortionSettings {
    DistortionMode mode = DistortionMode::Soft;
    float driveDb = 12.0f; // 0..48
    float shape = 0.0f;    // -1..1
    float outDb = 0.0f;    // -24..12
};

class Distortion {
public:
    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        reset();
    }

    void reset() noexcept {
        for (auto& c : chans_)
            c = {};
        primed_ = false;
    }

    // In place on l / r (r may be nullptr). Drive, shape and output ramp across the call.
    void process(const DistortionSettings& s, float* l, float* r, int n) noexcept {
        const float drive = dbToGain(std::clamp(s.driveDb, 0.0f, 60.0f));
        const float out = dbToGain(std::clamp(s.outDb, -60.0f, 24.0f));
        const float shape = std::clamp(s.shape, -1.0f, 1.0f);
        if (!primed_ || s.mode != mode_) {
            drive_ = drive;
            out_ = out;
            shape_ = shape;
            mode_ = s.mode;
            primed_ = true;
        }
        const float invN = n > 0 ? 1.0f / static_cast<float>(n) : 0.0f;
        const float dDrive = (drive - drive_) * invN, dOut = (out - out_) * invN, dShape = (shape - shape_) * invN;

        float* io[2] = {l, r};
        if (mode_ == DistortionMode::Crush) {
            const float dcR = 1.0f - 6.2831853f * 10.0f / static_cast<float>(sampleRate_);
            // quantisation steps (2^(bits - 1)) and hold length, each ramped across the call
            auto steps = [](float g) {
                const float bits = 16.0f - 14.0f * std::clamp(20.0f * std::log10(g) / 48.0f, 0.0f, 1.0f);
                return std::exp2(bits - 1.0f);
            };
            auto holdLength = [](float sh) {
                const float u = 0.5f * (sh + 1.0f);
                return 1.0f + 63.0f * u * u; // samples per step
            };
            const float steps0 = steps(drive_), dSteps = (steps(drive) - steps0) * invN;
            const float hold0 = holdLength(shape_), dHold = (holdLength(shape) - hold0) * invN;
            for (int ch = 0; ch < 2; ++ch) {
                if (io[ch] == nullptr)
                    continue;
                auto& c = chans_[static_cast<size_t>(ch)];
                float* x = io[ch];
                for (int i = 0; i < n; ++i) {
                    const float fi = static_cast<float>(i);
                    const float hold = hold0 + dHold * fi;
                    c.phase += 1.0f;
                    if (c.phase >= hold) {
                        c.phase = std::fmod(c.phase - hold, hold);
                        const float st = steps0 + dSteps * fi;
                        c.held = std::round(std::clamp(x[i], -1.0f, 1.0f) * st) / st;
                    }
                    x[i] = dc(c, c.held, dcR) * (out_ + dOut * fi);
                }
            }
        } else {
            const float dcR = 1.0f - 6.2831853f * 10.0f / static_cast<float>(2.0 * sampleRate_);
            for (int ch = 0; ch < 2; ++ch) {
                if (io[ch] == nullptr)
                    continue;
                auto& c = chans_[static_cast<size_t>(ch)];
                float* x = io[ch];
                for (int i = 0; i < n; ++i) {
                    const float fi = static_cast<float>(i);
                    const float g = drive_ + dDrive * fi, sh = shape_ + dShape * fi;
                    double a, b;
                    c.hb.up(static_cast<double>(x[i] * g), a, b);
                    const float ya = dc(c, curve(mode_, static_cast<float>(a), sh), dcR);
                    const float yb = dc(c, curve(mode_, static_cast<float>(b), sh), dcR);
                    x[i] = static_cast<float>(c.hb.down(ya, yb)) * (out_ + dOut * fi);
                }
            }
        }
        drive_ = drive;
        out_ = out;
        shape_ = shape;
    }

    // The transfer curve (no drive / output gain), exposed for the UI and tests.
    static float curve(DistortionMode mode, float x, float shape) noexcept {
        constexpr float kPi = 3.14159265358979f;
        const float bias = 0.5f * shape;
        switch (mode) {
        case DistortionMode::Soft:
            return std::tanh(x + bias) - std::tanh(bias);
        case DistortionMode::Hard:
            return std::clamp(x + bias, -1.0f, 1.0f) - std::clamp(bias, -1.0f, 1.0f);
        case DistortionMode::Fold: {
            float t = (x + bias + 1.0f) * 0.25f;
            t -= std::floor(t);
            return 1.0f - 4.0f * std::abs(t - 0.5f);
        }
        case DistortionMode::Sine:
            return std::sin((x + bias) * 0.5f * kPi);
        case DistortionMode::Rectify: {
            const float full = 0.5f * (shape + 1.0f);
            const float y = full * std::abs(x) + (1.0f - full) * std::max(x, 0.0f);
            return std::tanh(2.0f * y);
        }
        case DistortionMode::Asym: {
            const float k = 1.0f + 4.0f * 0.5f * (shape + 1.0f);
            return x >= 0.0f ? std::tanh(x) : std::tanh(x * k) / k;
        }
        case DistortionMode::Crush:
        case DistortionMode::Count:
            break;
        }
        return x;
    }

private:
    struct Chan {
        Halfband2x hb;
        float dcIn = 0.0f, dcOut = 0.0f;
        float phase = 1.0e9f, held = 0.0f; // crush: sample and hold
    };
    static float dbToGain(float db) noexcept { return std::pow(10.0f, db * 0.05f); }
    static float dc(Chan& c, float y, float r) noexcept {
        const float o = y - c.dcIn + r * c.dcOut;
        c.dcIn = y;
        c.dcOut = o;
        return o;
    }

    std::array<Chan, 2> chans_{};
    double sampleRate_ = 48000.0;
    DistortionMode mode_ = DistortionMode::Soft;
    float drive_ = 1.0f, out_ = 1.0f, shape_ = 0.0f;
    bool primed_ = false;
};

} // namespace moder
