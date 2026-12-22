#pragma once

#include "moder/Wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

namespace moder {

// ---------------------------------------------------------------------------------------------
// Slot modifiers ("warps"). Each slot has kNumWarpStages stages; a stage is a mode plus two 0..1
// parameters (amount `a`, second parameter `b`) and, for the cross-slot modes, a source slot.
//
// Stages act in fixed kinds of order, each kind in the order the stages are listed:
//   Spectral  - rebuilds the table's spectrum (baked off the audio thread, so alias-free)
//   Phase     - bends the phase before the table is read (per voice, at the oversampled rate)
//   Amp       - shapes / modulates the value that was read (per voice, ADAA where it helps)
//
// Order is saved in state (plugin choice parameter): append only.
enum class WarpMode : int {
    Off = 0,
    // phase
    Sync, BendUp, BendDown, Mirror, Skew,
    Slice, Flip, Quantize, Wobble, Pinch, SoftSync, FM, SelfPM, Jitter,
    // amplitude
    Fold, Clip, Rectify, Drive, Bias, Crush, Chebyshev, AM, RM, Noise, Sub, Window,
    // spectral
    Hollow, Tilt, Formant, Scramble, Comb,
    // cross-slot (the source slot must come before this one)
    SlotFM, SlotAM, SlotRM, SlotShape,
    Count
};

constexpr int kNumWarpModes = static_cast<int>(WarpMode::Count);
constexpr int kNumWarpStages = 4;

enum class WarpKind { None, Phase, Amp, Spectral };

constexpr WarpKind warpKind(WarpMode m) noexcept {
    if (m == WarpMode::Off)
        return WarpKind::None;
    if (m <= WarpMode::Jitter || m == WarpMode::SlotFM)
        return WarpKind::Phase;
    if (m <= WarpMode::Window)
        return WarpKind::Amp;
    if (m <= WarpMode::Comb)
        return WarpKind::Spectral;
    return WarpKind::Amp; // SlotAM, SlotRM, SlotShape
}
// Stages a noise slot can run: the amplitude ones, which only need the value (AM / RM / Window ride on the note's phase,
// so RM rings the noise at the note pitch). Phase and spectral stages bend / rebuild a table, and Sub reads one.
constexpr bool warpWorksOnNoise(WarpMode m) noexcept { return warpKind(m) == WarpKind::Amp && m != WarpMode::Sub; }
constexpr bool warpUsesSource(WarpMode m) noexcept { return m >= WarpMode::SlotFM && m < WarpMode::Count; }

// Modes that read the stage's second parameter.
constexpr bool warpUsesSecond(WarpMode m) noexcept
{
    switch (m) {
        case WarpMode::Wobble: case WarpMode::Pinch: case WarpMode::FM: case WarpMode::Fold: case WarpMode::Clip:
        case WarpMode::Rectify: case WarpMode::Drive: case WarpMode::Chebyshev: case WarpMode::AM: case WarpMode::RM:
        case WarpMode::Sub: case WarpMode::Window: case WarpMode::Hollow: case WarpMode::Formant: case WarpMode::Comb:
            return true;
        default: return false;
    }
}

// Strength of a bend at amount 1: the table is only 4 % of the way through its cycle at the midpoint,
// and sweeps 25x faster than the note at the far end.
constexpr double kBendMax = 24.0;

// ---------------------------------------------------------------------------------------------
// Sine lookup (turns in, -1..1 out): 4096 points, linear interpolation (error < 1e-6).
inline const float* sineTable() {
    static const std::vector<float> table = [] {
        std::vector<float> t(4098);
        for (size_t i = 0; i < t.size(); ++i)
            t[i] = static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(i) / 4096.0));
        return t;
    }();
    return table.data();
}
inline float sinTurns(double x) noexcept {
    x -= std::floor(x);
    const double pos = x * 4096.0;
    const int i = static_cast<int>(pos);
    const float f = static_cast<float>(pos - i);
    const float* t = sineTable();
    return t[i] + (t[i + 1] - t[i]) * f;
}

// ---------------------------------------------------------------------------------------------
// Phase stages. The constants are worked out once per amount, so applying one is a few multiplies.
//   Sync        k1 = ratio
//   Bend +/-    k1 = c (rational bend: q = p / (1 + c (1 - p)), mirrored for Bend -)
//   Mirror      k1 = mix
//   Skew        k1 = breakpoint, k2 / k3 = slopes before / after it
//   Slice       k1 = how much of the cycle is played
//   Flip        k1 = mix
//   Quantize    k1 = steps, k2 = 1 / steps
//   Wobble      k1 = depth / 2pi h, k2 = h (harmonic of the wobble)
//   Pinch       k1 = c, k2 = 0 (dwell in the middle) / 1 (dwell at the ends)
//   SoftSync    k1 = ratio / 2 (reflects the phase instead of jumping back: no step)
//   FM          k1 = deviation / 2pi, k2 = modulator ratio (an integer, so the cycle stays periodic)
//   SelfPM      k1 = depth (the table modulates its own phase)
//   Jitter      k1 = size (random phase noise)
//   SlotFM      k1 = deviation / 2pi (another slot's output is the modulator)
struct PhaseCoeffs {
    WarpMode mode = WarpMode::Off;
    int src = 0;
    double k1 = 0.0, k2 = 0.0, k3 = 0.0;

    static PhaseCoeffs make(WarpMode m, float amount, float second, int source = 0) noexcept {
        const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
        const double b = std::clamp(static_cast<double>(second), 0.0, 1.0);
        PhaseCoeffs c;
        c.mode = m;
        c.src = source;
        constexpr double twoPi = 2.0 * std::numbers::pi;
        switch (m) {
        case WarpMode::Sync: c.k1 = 1.0 + 7.0 * a; break;
        case WarpMode::BendUp:
        case WarpMode::BendDown: c.k1 = kBendMax * a * a; break; // squared: gentle at first, extreme at the top
        case WarpMode::Mirror: c.k1 = a; break;
        case WarpMode::Skew:
            c.k1 = 0.5 - 0.48 * a;
            c.k2 = 0.5 / c.k1;
            c.k3 = 0.5 / (1.0 - c.k1);
            break;
        case WarpMode::Slice: c.k1 = 1.0 - 0.9 * a; break;
        case WarpMode::Flip: c.k1 = a; break;
        case WarpMode::Quantize:
            c.k1 = std::exp2(7.0 - 6.0 * a);
            c.k2 = 1.0 / c.k1;
            break;
        case WarpMode::Wobble:
            c.k2 = 1.0 + std::floor(b * 7.999);
            c.k1 = a / (twoPi * c.k2);
            break;
        case WarpMode::Pinch:
            c.k1 = kBendMax * a * a;
            c.k2 = b < 0.5 ? 0.0 : 1.0;
            break;
        case WarpMode::SoftSync: c.k1 = 0.5 * (1.0 + 7.0 * a); break;
        case WarpMode::FM:
            c.k2 = 1.0 + std::floor(b * 7.999);
            c.k1 = 16.0 * a * a / twoPi;
            break;
        case WarpMode::SelfPM: c.k1 = a; break;
        case WarpMode::Jitter: c.k1 = 0.02 * a * a; break;
        case WarpMode::SlotFM: c.k1 = 16.0 * a * a / twoPi; break;
        default: c.mode = WarpMode::Off; break; // not a phase stage
        }
        return c;
    }

    // p in [0, 1] -> [0, 1). `read` returns the table value at a phase (SelfPM); `noise` is a random
    // value in -1..1 (Jitter); `mod` is the source slot's output (SlotFM).
    template <class Read>
    double apply(double p, Read&& read, double noise, double mod) const noexcept {
        double q = p;
        switch (mode) {
        case WarpMode::Off: return p;
        case WarpMode::Sync:
            q = p * k1;
            return q - std::floor(q);
        case WarpMode::BendUp: q = p / (1.0 + k1 * (1.0 - p)); break;
        case WarpMode::BendDown: q = 1.0 - (1.0 - p) / (1.0 + k1 * p); break;
        case WarpMode::Mirror: {
            const double tri = p < 0.5 ? 2.0 * p : 2.0 - 2.0 * p;
            q = p + (tri - p) * k1;
            break;
        }
        case WarpMode::Skew: q = p < k1 ? p * k2 : 0.5 + (p - k1) * k3; break;
        case WarpMode::Slice: q = p * k1; break;
        case WarpMode::Flip: q = p + (1.0 - 2.0 * p) * k1; break;
        case WarpMode::Quantize: q = std::floor(p * k1) * k2; break;
        case WarpMode::Wobble: q = p + k1 * sinTurns(p * k2); break;
        case WarpMode::Pinch: {
            const double x = 2.0 * p - 1.0, ax = std::abs(x);
            q = 0.5 + 0.5 * (k2 < 0.5 ? x / (1.0 + k1 * (1.0 - ax)) : x * (1.0 + k1) / (1.0 + k1 * ax));
            break;
        }
        case WarpMode::SoftSync: {
            double u = p * k1;
            u -= std::floor(u);
            const double t = 2.0 * u;
            q = t < 1.0 ? t : 2.0 - t;
            break;
        }
        case WarpMode::FM:
            q = p + k1 * sinTurns(p * k2);
            return q - std::floor(q);
        case WarpMode::SelfPM:
            q = p + k1 * static_cast<double>(read(p));
            return q - std::floor(q);
        case WarpMode::Jitter:
            q = p + k1 * noise;
            return q - std::floor(q);
        case WarpMode::SlotFM:
            q = p + k1 * mod;
            return q - std::floor(q);
        default: return p;
        }
        return q < 1.0 ? (q > 0.0 ? q : 0.0) : 1.0 - 1e-12;
    }
};

// ---------------------------------------------------------------------------------------------
// Amplitude stages: act on the value that was read from the table.
// The shapers (Fold, Clip, Drive, Rectify) work on u = k1 * v + k2 and are anti-aliased with
// first-order ADAA (antiderivative anti-aliasing) on top of the oversampling.
struct AmpCoeffs {
    WarpMode mode = WarpMode::Off;
    int src = 0;
    double k1 = 0.0, k2 = 0.0, k3 = 0.0, k4 = 0.0;

    static AmpCoeffs make(WarpMode m, float amount, float second, int source = 0) noexcept {
        const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
        const double b = std::clamp(static_cast<double>(second), 0.0, 1.0);
        AmpCoeffs c;
        c.mode = m;
        c.src = source;
        switch (m) {
        case WarpMode::Fold: // sine fold: gain, offset (asymmetry), wet mix
            c.k1 = 1.0 + 7.0 * a;
            c.k2 = b - 0.5;
            c.k3 = std::min(1.0, 8.0 * a);
            break;
        case WarpMode::Clip:
            c.k1 = 1.0 + 15.0 * a;
            c.k2 = b - 0.5;
            c.k3 = 1.0;
            break;
        case WarpMode::Drive: // tanh
            c.k1 = 1.0 + 9.0 * a;
            c.k2 = b - 0.5;
            c.k3 = std::min(1.0, 8.0 * a);
            c.k4 = 1.0 / std::tanh(c.k1);
            break;
        case WarpMode::Rectify: // k1 = how much, k2 = half (0) .. full (1) wave
            c.k1 = 1.0;
            c.k2 = 0.0;
            c.k3 = a;
            c.k4 = b;
            break;
        case WarpMode::Bias: c.k1 = (2.0 * a - 1.0) * 0.5; break;
        case WarpMode::Crush:
            c.k1 = std::exp2(8.0 - 7.0 * a);
            c.k2 = 1.0 / c.k1;
            break;
        case WarpMode::Chebyshev:
            c.k1 = 2.0 + std::floor(b * 6.999);
            c.k2 = a;
            break;
        case WarpMode::AM:
        case WarpMode::RM:
            c.k1 = 1.0 + std::floor(b * 7.999);
            c.k2 = a;
            break;
        case WarpMode::Noise: c.k1 = a; break;
        case WarpMode::Sub:
            c.k1 = a;
            c.k2 = b < 0.5 ? 0.5 : 0.25;
            break;
        case WarpMode::Window:
            c.k1 = a;
            c.k2 = 12.0 * b;
            break;
        case WarpMode::SlotAM:
        case WarpMode::SlotRM:
        case WarpMode::SlotShape: c.k1 = a; break;
        default: c.mode = WarpMode::Off; break; // not an amplitude stage
        }
        return c;
    }

    bool isShaper() const noexcept {
        return mode == WarpMode::Fold || mode == WarpMode::Clip || mode == WarpMode::Drive || mode == WarpMode::Rectify;
    }

    // Shapers: the input to the nonlinearity, its value f(u) and its antiderivative F(u).
    double shaperInput(double v) const noexcept { return mode == WarpMode::Rectify ? v : k1 * v + k2; }
    double f(double u) const noexcept {
        switch (mode) {
        case WarpMode::Fold: return sinTurns(u * 0.25);
        case WarpMode::Clip: return std::clamp(u, -1.0, 1.0);
        case WarpMode::Drive: return std::tanh(u) * k4;
        case WarpMode::Rectify: return (1.0 - k3) * u + k3 * ((1.0 - k4) * std::max(u, 0.0) + k4 * std::abs(u));
        default: return u;
        }
    }
    double F(double u) const noexcept {
        const double au = std::abs(u);
        switch (mode) {
        case WarpMode::Fold: return -(2.0 / std::numbers::pi) * sinTurns(u * 0.25 + 0.25);
        case WarpMode::Clip: return au <= 1.0 ? 0.5 * u * u : au - 0.5;
        case WarpMode::Drive: return (au + std::log1p(std::exp(-2.0 * au)) - std::numbers::ln2) * k4;
        case WarpMode::Rectify:
            return (1.0 - k3) * 0.5 * u * u + k3 * ((1.0 - k4) * 0.5 * u * std::max(u, 0.0) + k4 * 0.5 * u * au);
        default: return 0.5 * u * u;
        }
    }
    // Mix of dry and shaped (Fold and Drive fade in over the first part of the amount).
    double mix() const noexcept { return mode == WarpMode::Rectify || mode == WarpMode::Clip ? 1.0 : k3; }

    // Shaper with ADAA. `prevU` is this stage's state (the previous input to the nonlinearity).
    double shape(double v, double& prevU) const noexcept {
        const double u = shaperInput(v);
        const double d = u - prevU;
        const double wet = std::abs(d) < 1e-3 ? f(0.5 * (u + prevU)) : (F(u) - F(prevU)) / d;
        prevU = u;
        const double m = mix();
        return (1.0 - m) * v + m * wet;
    }
    // Shaper without state (displays).
    double shapeStateless(double v) const noexcept {
        const double m = mix();
        return (1.0 - m) * v + m * f(shaperInput(v));
    }

    // Everything that isn't a shaper. xu: the slot's (unwrapped) phase; ph: its phase in [0, 1);
    // noise: -1..1; mod: the source slot's output; sub: the table read at the sub-octave phase;
    // shape: a source slot's table (SlotShape).
    struct Ctx {
        double xu = 0.0, ph = 0.0;
        float noise = 0.0f, mod = 0.0f, sub = 0.0f;
        const Wavetable* shape = nullptr;
    };
    float apply(float v, const Ctx& c) const noexcept {
        switch (mode) {
        case WarpMode::Bias: return v + static_cast<float>(k1);
        case WarpMode::Crush: return static_cast<float>(std::round(static_cast<double>(v) * k1) * k2);
        case WarpMode::Chebyshev: {
            const double x = std::clamp(static_cast<double>(v), -1.0, 1.0);
            double t0 = 1.0, t1 = x;
            for (int n = 2; n <= static_cast<int>(k1); ++n) {
                const double t2 = 2.0 * x * t1 - t0;
                t0 = t1;
                t1 = t2;
            }
            return static_cast<float>((1.0 - k2) * x + k2 * t1);
        }
        case WarpMode::AM: return v * static_cast<float>(1.0 - k2 + k2 * (0.5 + 0.5 * sinTurns(c.xu * k1)));
        case WarpMode::RM: return v * static_cast<float>((1.0 - k2) + k2 * sinTurns(c.xu * k1));
        case WarpMode::Noise: return v + static_cast<float>(k1 * 0.5) * c.noise;
        case WarpMode::Sub: return static_cast<float>((v + k1 * c.sub) / (1.0 + k1));
        case WarpMode::Window: {
            const double w = (1.0 - c.ph) / (1.0 + k2 * c.ph);
            return v * static_cast<float>((1.0 - k1) + k1 * w);
        }
        case WarpMode::SlotAM: return v * static_cast<float>(1.0 - k1 + k1 * (0.5 + 0.5 * c.mod));
        case WarpMode::SlotRM: return v * static_cast<float>((1.0 - k1) + k1 * c.mod);
        case WarpMode::SlotShape: {
            if (c.shape == nullptr || c.shape->frames.empty())
                return v;
            const double x = 0.5 + 0.5 * std::clamp(static_cast<double>(v), -1.0, 1.0);
            const float shaped = c.shape->frames.front().level(0).read(std::min(x, 1.0 - 1e-9));
            return static_cast<float>((1.0 - k1) * v + k1 * shaped);
        }
        default: return v;
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Worst-case slope of the warped phase (how much faster than the note it sweeps the table): the mip
// level is chosen for this, so warps that speed the table up don't alias harder than necessary.
inline double warpSlope(WarpMode mode, float amount, float second) noexcept {
    const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
    const double b = std::clamp(static_cast<double>(second), 0.0, 1.0);
    switch (mode) {
    case WarpMode::Sync: return 1.0 + 7.0 * a;
    case WarpMode::BendUp:
    case WarpMode::BendDown:
    case WarpMode::Pinch: return 1.0 + kBendMax * a * a;
    case WarpMode::Mirror: return 1.0 + a;
    case WarpMode::Skew: return std::max(1.0, 0.5 / (0.5 - 0.48 * a));
    case WarpMode::Slice: return 1.0 / (1.0 - 0.9 * a);
    case WarpMode::Wobble: return 1.0 + a;
    case WarpMode::SoftSync: return 1.0 + 7.0 * a;
    case WarpMode::FM: return 1.0 + 16.0 * a * a * (1.0 + std::floor(b * 7.999));
    case WarpMode::SelfPM: return 1.0 + 8.0 * a;
    case WarpMode::SlotFM: return 1.0 + 32.0 * a * a;
    case WarpMode::Chebyshev: return 2.0 + std::floor(b * 6.999); // harmonics multiply, not the phase
    default: return 1.0;
    }
}

struct WarpStack {
    std::array<WarpMode, kNumWarpStages> mode{};
    std::array<float, kNumWarpStages> amount{}, second{};
    std::array<int, kNumWarpStages> src{};

    bool active() const noexcept {
        for (auto m : mode)
            if (warpKind(m) == WarpKind::Phase || warpKind(m) == WarpKind::Amp)
                return true;
        return false;
    }
    bool anySpectral() const noexcept {
        for (auto m : mode)
            if (warpKind(m) == WarpKind::Spectral)
                return true;
        return false;
    }
    // Number of phase / amplitude stages that are on.
    int activeStages() const noexcept {
        int n = 0;
        for (auto m : mode)
            n += warpKind(m) == WarpKind::Phase || warpKind(m) == WarpKind::Amp;
        return n;
    }
    // Product of the stages' worst-case slopes at the larger of `amount` and `other` amounts.
    double slope(const std::array<float, kNumWarpStages>& other) const noexcept {
        double s = 1.0;
        for (size_t i = 0; i < mode.size(); ++i)
            s *= warpSlope(mode[i], std::max(amount[i], other[i]), second[i]);
        return s;
    }
};

// The phase and amplitude stages of a WarpStack, prepared for the current amounts: one value of
// each constant per output sample, then a few multiplies per (oversampled) sample.
struct StageSet {
    std::array<PhaseCoeffs, kNumWarpStages> phase{};
    std::array<AmpCoeffs, kNumWarpStages> amp{};
    int nPhase = 0, nAmp = 0;
    bool needNoise = false;

    void prepare(const std::array<WarpMode, kNumWarpStages>& modes, const std::array<float, kNumWarpStages>& amounts,
                 const std::array<float, kNumWarpStages>& second, const std::array<int, kNumWarpStages>& src) noexcept {
        nPhase = nAmp = 0;
        needNoise = false;
        for (size_t i = 0; i < modes.size(); ++i) {
            switch (warpKind(modes[i])) {
            case WarpKind::Phase: phase[static_cast<size_t>(nPhase++)] = PhaseCoeffs::make(modes[i], amounts[i], second[i], src[i]); break;
            case WarpKind::Amp: amp[static_cast<size_t>(nAmp++)] = AmpCoeffs::make(modes[i], amounts[i], second[i], src[i]); break;
            default: break;
            }
            needNoise = needNoise || modes[i] == WarpMode::Jitter || modes[i] == WarpMode::Noise;
        }
    }
};

// Everything a display needs to draw a warped slot (no per-voice state: no ADAA, noise or other slots).
// `read(phase)` returns the table value at a phase in [0, 1).
template <class Read>
float evalWarped(const WarpStack& ws, double ph, double xu, Read&& read) noexcept {
    StageSet set;
    set.prepare(ws.mode, ws.amount, ws.second, ws.src);
    double q = ph;
    for (int i = 0; i < set.nPhase; ++i)
        q = set.phase[static_cast<size_t>(i)].apply(q, read, 0.0, 0.0);
    float v = read(q);
    AmpCoeffs::Ctx ctx;
    ctx.xu = xu;
    ctx.ph = ph;
    for (int i = 0; i < set.nAmp; ++i) {
        const auto& st = set.amp[static_cast<size_t>(i)];
        if (st.isShaper())
            v = static_cast<float>(st.shapeStateless(v));
        else {
            if (st.mode == WarpMode::Sub)
                ctx.sub = read(xu * st.k2 - std::floor(xu * st.k2));
            v = st.apply(v, ctx);
        }
    }
    return v;
}

// ---------------------------------------------------------------------------------------------
// Oversampling factor (1, 2, 4, 8 or 16) a slot needs so a warp's aliasing stays under about
// kAutoTargetDb, from the highest pitch it plays and how many warp stages are on. Aliasing of a warp
// grows ~7 dB per doubling of pitch and shrinks ~7 dB per doubling of the oversampling (measured on
// hard sync of a saw: -44 dB at 262 Hz without oversampling, -30 dB at 1047 Hz); each extra stage is
// assumed to add ~3 dB. Indicative, not exact: the point is that low notes need far less than high ones.
constexpr double kAutoTargetDb = -55.0;
inline int autoOversample(double hz, int activeStages) noexcept {
    constexpr double kRefHz = 262.0, kRefAliasDb = -44.0, kDbPerDoubling = 7.0, kDbPerStage = 3.0;
    const double alias1x = kRefAliasDb + kDbPerDoubling * std::log2(std::max(hz, 1.0) / kRefHz)
                           + kDbPerStage * std::max(0, activeStages - 1);
    const int doublings = static_cast<int>(std::ceil((alias1x - kAutoTargetDb) / kDbPerDoubling));
    return 1 << std::clamp(doublings, 0, 4);
}

// ---------------------------------------------------------------------------------------------
// Spectral stages: a band-limited copy of `src` (at frame position `index`, optionally as a
// saw-minus-shifted-saw pulse when pulseWidth > 0) with the spectral stages of `ws` applied to its
// partials. Heavy (a few ms): call off the audio thread. nullptr for an empty source.
std::shared_ptr<Wavetable> bakeSpectral(const Wavetable& src, float index, float pulseWidth, const WarpStack& ws);

// One cycle (n samples) of a source at a frame index, optionally as a pulse (saw minus shifted saw).
std::vector<float> sampleCycle(const Wavetable& src, float index, float pulseWidth, int n);

// One spectral stage applied to a partial series in place (the same code the bake uses).
void applySpectralStage(WarpMode mode, float amount, float second, Harmonics& c);

} // namespace moder
