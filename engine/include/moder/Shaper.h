#pragma once

#include "moder/Halfband.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace moder {

// Level-domain waveshaper (aptum's Waveshaper effect): |x| in dB (floor..0) is mapped through a drawn
// transfer curve, the sign is kept. Below the floor the curve's first gain continues linearly; above
// 0 dB it continues at unity slope. Runs at 2x through a halfband so the corners don't alias.

// Curve breakpoints in normalised level space (x = input, y = output, both 0..1 spanning floor..0 dB).
struct CurvePoint {
    float x = 0.0f, y = 0.0f;
    bool operator==(const CurvePoint&) const = default;
};
constexpr int kMaxCurvePoints = 12;
constexpr int kCurveTableSize = 512;
using CurveTable = std::array<float, kCurveTableSize>;

// A drawn curve: count == 0 (or fewer than two points) is the identity.
struct ShaperCurve {
    std::array<CurvePoint, kMaxCurvePoints> points{};
    int count = 0;
    float smooth = 0.0f; // 0..1 rounds the corners
    bool operator==(const ShaperCurve&) const = default;
};

// Clamp, sort and pin the end points (x = 0 and x = 1). Fewer than two points -> the identity.
inline ShaperCurve sanitiseCurve(ShaperCurve c) noexcept {
    c.count = std::clamp(c.count, 0, kMaxCurvePoints);
    auto* p = c.points.data();
    for (int i = 0; i < c.count; ++i)
        p[i] = {std::clamp(p[i].x, 0.0f, 1.0f), std::clamp(p[i].y, 0.0f, 1.0f)};
    std::stable_sort(p, p + c.count, [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });
    if (c.count < 2) {
        c.count = 2;
        p[0] = {0.0f, 0.0f};
        p[1] = {1.0f, 1.0f};
    }
    p[0].x = 0.0f;
    p[c.count - 1].x = 1.0f;
    c.smooth = std::clamp(c.smooth, 0.0f, 1.0f);
    return c;
}

// Normalised output for kCurveTableSize evenly spaced inputs, with the curve's smoothing applied. No allocation.
inline void buildCurveTable(const ShaperCurve& curve, CurveTable& table) noexcept {
    const ShaperCurve c = sanitiseCurve(curve);
    CurveTable raw{};
    int seg = 0;
    for (int i = 0; i < kCurveTableSize; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(kCurveTableSize - 1);
        while (seg + 2 < c.count && x > c.points[static_cast<size_t>(seg) + 1].x)
            ++seg;
        const auto a = c.points[static_cast<size_t>(seg)], b = c.points[static_cast<size_t>(seg) + 1];
        const float f = b.x > a.x ? std::clamp((x - a.x) / (b.x - a.x), 0.0f, 1.0f) : 1.0f;
        raw[static_cast<size_t>(i)] = a.y + f * (b.y - a.y);
    }
    // Box blur; the ends are mirrored about their end points so the curve keeps its end values
    const int w = static_cast<int>(std::lround(c.smooth * static_cast<float>(kCurveTableSize) * 0.1f));
    if (w < 1) {
        table = raw;
        return;
    }
    constexpr int last = kCurveTableSize - 1;
    auto at = [&raw](int i) {
        if (i < 0)
            return 2.0f * raw[0] - raw[static_cast<size_t>(-i)];
        if (i > last)
            return 2.0f * raw[static_cast<size_t>(last)] - raw[static_cast<size_t>(2 * last - i)];
        return raw[static_cast<size_t>(i)];
    };
    for (int i = 0; i < kCurveTableSize; ++i) {
        float sum = 0.0f;
        for (int k = -w; k <= w; ++k)
            sum += at(std::clamp(i + k, -last, 2 * last));
        table[static_cast<size_t>(i)] = std::clamp(sum / static_cast<float>(2 * w + 1), 0.0f, 1.0f);
    }
}

struct ShaperSettings {
    float floorDb = -54.0f; // lowest level of the curve (-96..-12)
    float preDb = 0.0f;     // input gain
    float postDb = 0.0f;    // output gain
    bool dcBlock = false;   // removes the offset of asymmetric curves
};

class Shaper {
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

    // In place on l / r (r may be nullptr).
    void process(const ShaperSettings& s, const CurveTable& table, float* l, float* r, int n) noexcept {
        const float floorDb = std::clamp(s.floorDb, -120.0f, -1.0f);
        const float pre = dbToGain(s.preDb), post = dbToGain(s.postDb);
        if (!primed_) {
            pre_ = pre;
            post_ = post;
            primed_ = true;
        }
        const float range = -floorDb;
        const float floorLin = dbToGain(floorDb);
        const float floorGain = dbToGain(floorDb + table[0] * range) / floorLin;
        const float topDb = floorDb + table[kCurveTableSize - 1] * range;
        const float dcR = 1.0f - 6.2831853f * 10.0f / static_cast<float>(2.0 * sampleRate_);
        const float invN = n > 0 ? 1.0f / static_cast<float>(n) : 0.0f;
        const float dPre = (pre - pre_) * invN, dPost = (post - post_) * invN;

        auto shape = [&](float d) {
            const float a = std::abs(d);
            if (a <= floorLin)
                return d * floorGain;
            const float db = 20.0f * std::log10(a);
            float outDb;
            if (db >= 0.0f) {
                outDb = topDb + db;
            } else {
                const float u = (db - floorDb) / range * static_cast<float>(kCurveTableSize - 1);
                const int k = std::clamp(static_cast<int>(u), 0, kCurveTableSize - 2);
                const float f = u - static_cast<float>(k);
                const auto ks = static_cast<size_t>(k);
                outDb = floorDb + (table[ks] + f * (table[ks + 1] - table[ks])) * range;
            }
            return std::copysign(std::pow(10.0f, outDb * 0.05f), d);
        };

        float* io[2] = {l, r};
        for (int ch = 0; ch < 2; ++ch) {
            float* x = io[ch];
            if (x == nullptr)
                continue;
            auto& c = chans_[static_cast<size_t>(ch)];
            for (int i = 0; i < n; ++i) {
                const float fi = static_cast<float>(i);
                const float g = pre_ + dPre * fi;
                double a, b;
                c.hb.up(static_cast<double>(x[i] * g), a, b);
                float ya = shape(static_cast<float>(a)), yb = shape(static_cast<float>(b));
                if (s.dcBlock) {
                    ya = dc(c, ya, dcR);
                    yb = dc(c, yb, dcR);
                }
                x[i] = static_cast<float>(c.hb.down(ya, yb)) * (post_ + dPost * fi);
            }
        }
        pre_ = pre;
        post_ = post;
    }

private:
    struct Chan {
        Halfband2x hb;
        float dcIn = 0.0f, dcOut = 0.0f;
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
    float pre_ = 1.0f, post_ = 1.0f;
    bool primed_ = false;
};

} // namespace moder
