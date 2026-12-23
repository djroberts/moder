#pragma once

#include "moder/Modulation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

namespace moder {

// ---------------------------------------------------------------------------------------------
// Envelope sequencer: a drawn breakpoint curve (up to kEnvSeqMaxPoints points, each segment bent by its own
// curve) over a timeline of up to kEnvSeqMaxLength units. A unit is a tempo division (synced) or 1 / rate
// seconds. One shot plays once and holds the last point; Loop repeats. Free runs on one shared clock (locked
// to the host beat when synced), Retrigger restarts per note. Output 0..1 (unipolar) or -1..1 (bipolar: the
// bottom of the drawing is -1, the middle 0). Stateless: the value is a function of the position, so voices
// and displays agree.

constexpr int kNumEnvSeqs = 3;
constexpr int kEnvSeqMaxPoints = 128;
constexpr float kEnvSeqMaxLength = 256.0f; // units
constexpr float kEnvSeqMinGap = 1.0f / 512.0f; // units between neighbouring points

struct EnvSeqPoint {
    float x = 0.0f;     // units from the start; points[0].x = 0, ascending
    float y = 0.0f;     // 0..1
    float curve = 0.0f; // -1..1, the segment to the next point: 0 straight, > 0 bends toward its start's level late
    bool operator==(const EnvSeqPoint& o) const noexcept {
        const std::equal_to<float> eq;
        return eq(x, o.x) && eq(y, o.y) && eq(curve, o.curve);
    }
    bool operator!=(const EnvSeqPoint& o) const noexcept { return !(*this == o); }
};

struct EnvSeqShape {
    std::array<EnvSeqPoint, kEnvSeqMaxPoints> points{};
    int count = 0;
    bool operator==(const EnvSeqShape& o) const noexcept {
        if (count != o.count)
            return false;
        for (int i = 0; i < count; ++i)
            if (points[static_cast<size_t>(i)] != o.points[static_cast<size_t>(i)])
                return false;
        return true;
    }
    bool operator!=(const EnvSeqShape& o) const noexcept { return !(*this == o); }
};

enum class EnvSeqMode : int { OneShot = 0, Loop, Count };
inline constexpr int kEnvSeqDefaultDivision = 9; // 1/1: a unit is a bar

struct EnvSeqSettings {
    EnvSeqShape shape;
    EnvSeqMode mode = EnvSeqMode::Loop;
    float rateHz = 1.0f; // units per second (not synced)
    bool sync = true;
    int division = kEnvSeqDefaultDivision; // one unit
    ModSeqTrigger trigger = ModSeqTrigger::Retrigger;
    float amount = 1.0f;
    bool bipolar = false;
};

// The shape of a segment: 0..1 over t 0..1. curve 0 is a line; the bend is exponential, as a synth envelope's.
inline float envSeqCurve(float t, float curve) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float a = std::clamp(curve, -1.0f, 1.0f) * 12.0f;
    if (std::abs(a) < 1.0e-3f)
        return t;
    return (std::exp(a * t) - 1.0f) / (std::exp(a) - 1.0f);
}

// Length in units: the last point's x (at least kEnvSeqMinGap).
inline double envSeqLength(const EnvSeqShape& s) noexcept {
    const int n = std::clamp(s.count, 0, kEnvSeqMaxPoints);
    return n < 2 ? 1.0 : std::clamp(static_cast<double>(s.points[static_cast<size_t>(n - 1)].x), static_cast<double>(kEnvSeqMinGap),
                                    static_cast<double>(kEnvSeqMaxLength));
}

// The drawing (0..1) at x units. Robust against unsorted points (a pattern being edited from another thread).
inline float envSeqShapeAt(const EnvSeqShape& s, double x) noexcept {
    const int n = std::clamp(s.count, 0, kEnvSeqMaxPoints);
    if (n == 0)
        return 0.0f;
    const auto& first = s.points[0];
    if (n == 1 || x <= static_cast<double>(first.x))
        return std::clamp(first.y, 0.0f, 1.0f);
    for (int i = 1; i < n; ++i) {
        const auto& b = s.points[static_cast<size_t>(i)];
        if (x < static_cast<double>(b.x)) {
            const auto& a = s.points[static_cast<size_t>(i - 1)];
            const double w = static_cast<double>(b.x - a.x);
            if (w <= 0.0)
                return std::clamp(b.y, 0.0f, 1.0f);
            const float k = envSeqCurve(static_cast<float>((x - static_cast<double>(a.x)) / w), a.curve);
            return std::clamp(a.y + (b.y - a.y) * k, 0.0f, 1.0f);
        }
    }
    return std::clamp(s.points[static_cast<size_t>(n - 1)].y, 0.0f, 1.0f);
}

inline double envSeqUnitsPerSecond(const EnvSeqSettings& s, double bpm) noexcept {
    if (s.sync)
        return (std::max(1.0, bpm) / 60.0) / lfoBeatsPerCycle(s.division);
    return std::max(0.0, static_cast<double>(s.rateHz));
}

// A running position (units since the start) -> the position in the drawing.
inline double envSeqWrap(const EnvSeqSettings& s, double pos) noexcept {
    const double len = envSeqLength(s.shape);
    if (s.mode == EnvSeqMode::Loop || s.trigger == ModSeqTrigger::Free)
        return pos - len * std::floor(pos / len);
    return std::clamp(pos, 0.0, len);
}

// The output at a drawing position: 0..1 (unipolar) or -1..1 (bipolar), times the amount.
inline float envSeqValueAt(const EnvSeqSettings& s, double x) noexcept {
    const float y = envSeqShapeAt(s.shape, x);
    return (s.bipolar ? 2.0f * y - 1.0f : y) * std::clamp(s.amount, 0.0f, 1.0f);
}

} // namespace moder
