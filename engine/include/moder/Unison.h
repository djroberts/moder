#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace moder {

constexpr int kMaxUnison = 16;
constexpr int kMaxStack = 4; // extra stack pitches (per side for Centered)

// Pitches a unison stack adds on top of the root (semitones). Order is saved in state: append only.
enum class StackInterval : int { Octaves = 0, OctFifth, Major, Minor, Sus4, Seventh, Count };
// Which way the stack goes from the played note.
enum class StackDirection : int { Up = 0, Down, Centered, Count };
// How the stack pitches are dealt out to the voices.
//   Outward:   rings of voices (same distance from the centre) go root -> last stack pitch from the
//              centre out; symmetric in stereo
//   Alternate: walking from left to right, voices cycle root, 1st, 2nd, ... (pitches interleaved in stereo)
//   LowToHigh: pitch rises from left to right across the stereo field
//   Scatter:   a fixed pseudo-random deal (root in the centre)
// Every stack pitch always gets at least one voice: the voice count is raised to the number of pitches.
enum class StackAssign : int { Outward = 0, Alternate, LowToHigh, Scatter, Count };
// How detune is distributed over the voice positions (-1..1).
//   Linear: evenly spaced; Super: inner voices close, outer far (super-saw);
//   Inverse: inner voices spread, outer close; Random: fixed pseudo-random amounts
enum class DetuneCurve : int { Linear = 0, Super, Inverse, Random, Count };

inline constexpr std::array<std::array<int, kMaxStack + 1>, static_cast<size_t>(StackInterval::Count)> kStackLadders{{
    {0, 12, 24, 36, 48}, // Octaves
    {0, 7, 12, 19, 24},  // Oct + 5th
    {0, 4, 7, 12, 16},   // Major
    {0, 3, 7, 12, 15},   // Minor
    {0, 5, 7, 12, 17},   // Sus 4
    {0, 4, 7, 10, 12},   // 7th
}};

struct UnisonSettings {
    int voices = 1;           // 1..kMaxUnison
    float detuneCents = 0.0f; // outermost voices (curve value +-1)
    float blend = 1.0f;       // level of the non-centre voices
    float spread = 0.0f;      // stereo spread 0..1
    int stack = 0;            // 0..kMaxStack extra stack pitches
    StackInterval interval = StackInterval::Octaves;
    StackDirection direction = StackDirection::Up;
    StackAssign assign = StackAssign::Outward;
    DetuneCurve curve = DetuneCurve::Linear;
};

struct UnisonVoice {
    float pos = 0.0f;           // -1 .. 1 (left .. right in the layout)
    float gainL = 0.0f, gainR = 0.0f; // blend, equal-power pan and power normalisation included
    int semitones = 0;          // stack offset
    float detuneCents = 0.0f;
    double rate = 1.0;          // frequency ratio to the slot pitch
    bool centre = false;        // rate == 1 exactly: plays on the shared phase
};

namespace unison_detail {
inline float hash01(std::uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return static_cast<float>(x & 0xffffff) / 16777216.0f;
}
} // namespace unison_detail

// The stack pitches in deal order (root first). Returns how many.
inline int stackDegrees(const UnisonSettings& u, std::array<int, 2 * kMaxStack + 1>& out) noexcept {
    const auto& ladder = kStackLadders[static_cast<size_t>(std::clamp(static_cast<int>(u.interval), 0, static_cast<int>(StackInterval::Count) - 1))];
    const int n = std::clamp(u.stack, 0, kMaxStack);
    int m = 0;
    out[static_cast<size_t>(m++)] = 0;
    for (int d = 1; d <= n; ++d) {
        switch (u.direction) {
        case StackDirection::Down: out[static_cast<size_t>(m++)] = -ladder[static_cast<size_t>(d)]; break;
        case StackDirection::Centered:
            out[static_cast<size_t>(m++)] = ladder[static_cast<size_t>(d)];
            out[static_cast<size_t>(m++)] = -ladder[static_cast<size_t>(d)];
            break;
        case StackDirection::Up:
        case StackDirection::Count: out[static_cast<size_t>(m++)] = ladder[static_cast<size_t>(d)]; break;
        }
    }
    return m;
}

// Lays out the voices of one slot's unison. Returns the voice count, which is at least the number of
// stack pitches: every stack pitch always sounds (Unison 1 + Stack 1 = the note plus its octave).
// With Unison 1 the stack voices are not detuned.
inline int layoutUnison(const UnisonSettings& u, std::array<UnisonVoice, kMaxUnison>& out) noexcept {
    std::array<int, 2 * kMaxStack + 1> degrees{};
    const int m = stackDegrees(u, degrees);
    const int requested = std::clamp(u.voices, 1, kMaxUnison);
    const int voices = std::max(requested, m);
    const float detuneCents = requested > 1 ? u.detuneCents : 0.0f;
    out = {};
    if (voices == 1) {
        out[0].gainL = out[0].gainR = 1.0f;
        out[0].centre = true;
        return 1;
    }

    // Rank voices by distance from the centre (ties: left first)
    std::array<int, kMaxUnison> byRank{};
    for (int k = 0; k < voices; ++k)
        byRank[static_cast<size_t>(k)] = k;
    auto posOf = [voices](int k) { return -1.0f + 2.0f * static_cast<float>(k) / static_cast<float>(voices - 1); };
    std::stable_sort(byRank.begin(), byRank.begin() + voices, [&](int a, int b) {
        const float da = std::abs(posOf(a)), db = std::abs(posOf(b));
        return da < db - 1e-6f || (std::abs(da - db) <= 1e-6f && a < b);
    });
    std::array<int, kMaxUnison> rankOf{};
    for (int r = 0; r < voices; ++r)
        rankOf[static_cast<size_t>(byRank[static_cast<size_t>(r)])] = r;

    std::array<int, 2 * kMaxStack + 1> sorted = degrees;
    std::sort(sorted.begin(), sorted.begin() + m);

    // Scatter: a fixed shuffle of the ranks after the centre one (then dealt like Alternate)
    std::array<int, kMaxUnison> scatterRank{};
    for (int r = 0; r < voices; ++r)
        scatterRank[static_cast<size_t>(r)] = r;
    for (int r = voices - 1; r > 1; --r) {
        const int j = 1 + static_cast<int>(unison_detail::hash01(static_cast<std::uint32_t>(r) * 7919U + 17U) * static_cast<float>(r));
        std::swap(scatterRank[static_cast<size_t>(r)], scatterRank[static_cast<size_t>(std::min(j, r))]);
    }

    // Outward: by ring (voices at the same distance from the centre share a pitch: symmetric in stereo)
    // when there are enough rings for every pitch, otherwise by rank (every pitch still sounds).
    const int rings = (voices + 1) / 2;

    float power = 0.0f;
    for (int k = 0; k < voices; ++k) {
        auto& v = out[static_cast<size_t>(k)];
        v.pos = posOf(k);
        const int rank = rankOf[static_cast<size_t>(k)];

        switch (u.assign) {
        case StackAssign::Alternate: v.semitones = degrees[static_cast<size_t>(k % m)]; break;
        case StackAssign::LowToHigh: { // by stereo position, every pitch used when voices >= pitches
            // Ties round away from the centre so the left half mirrors the right
            const double x = static_cast<double>(k) * (m - 1) / (voices - 1), c = 0.5 * (m - 1);
            const int d = static_cast<int>(x < c - 1e-9 ? std::ceil(x - 0.5) : x > c + 1e-9 ? std::floor(x + 0.5) : std::round(x));
            v.semitones = sorted[static_cast<size_t>(std::clamp(d, 0, m - 1))];
            break;
        }
        case StackAssign::Scatter: v.semitones = degrees[static_cast<size_t>(scatterRank[static_cast<size_t>(rank)] % m)]; break;
        case StackAssign::Outward:
        case StackAssign::Count: {
            int d = rank * m / voices;
            if (rings >= m && rings > 1) {
                const int ring = voices % 2 == 1 ? (rank + 1) / 2 : rank / 2;
                d = static_cast<int>(std::lround(static_cast<double>(ring) * (m - 1) / (rings - 1)));
            }
            v.semitones = degrees[static_cast<size_t>(std::clamp(d, 0, m - 1))];
            break;
        }
        }

        float c = v.pos;
        switch (u.curve) {
        case DetuneCurve::Super: c = v.pos * std::abs(v.pos); break;
        case DetuneCurve::Inverse: c = std::copysign(std::sqrt(std::abs(v.pos)), v.pos); break;
        case DetuneCurve::Random:
            c = std::abs(v.pos) < 1e-6f ? 0.0f
                                        : std::copysign(0.15f + 0.85f * unison_detail::hash01(static_cast<std::uint32_t>(k) * 2654435761U + 3U), v.pos);
            break;
        case DetuneCurve::Linear:
        case DetuneCurve::Count: break;
        }
        v.detuneCents = c * detuneCents;
        v.rate = std::exp2((100.0 * v.semitones + static_cast<double>(v.detuneCents)) / 1200.0);
        v.centre = v.semitones == 0 && std::abs(v.detuneCents) < 1e-9f;

    }

    // Blend works per stack pitch: the voice(s) of each pitch nearest the centre play at full level,
    // that pitch's other (more detuned) voices at `blend`. Without this the stack pitches, which never
    // sit in the centre, would all be at `blend` and vanish at blend 0. Unison 1 (no detune): all full.
    // Tied inner voices (a symmetric left/right pair) share that full level, so at blend 0 every pitch
    // has the same power; they never drop below `blend`, so blend 1 stays all full.
    const float blend = requested > 1 ? std::clamp(u.blend, 0.0f, 1.0f) : 1.0f;
    const float step = 1.0f / static_cast<float>(voices - 1);
    const float tol = 0.5f * step * 1e-3f;
    for (int k = 0; k < voices; ++k) {
        auto& v = out[static_cast<size_t>(k)];
        float nearest = 2.0f;
        for (int j = 0; j < voices; ++j)
            if (out[static_cast<size_t>(j)].semitones == v.semitones)
                nearest = std::min(nearest, std::abs(out[static_cast<size_t>(j)].pos));
        int innerCount = 0;
        for (int j = 0; j < voices; ++j)
            if (out[static_cast<size_t>(j)].semitones == v.semitones && std::abs(out[static_cast<size_t>(j)].pos) <= nearest + tol)
                ++innerCount;
        const bool inner = std::abs(v.pos) <= nearest + tol;
        const float w = inner ? std::max(blend, 1.0f / std::sqrt(static_cast<float>(innerCount))) : blend;
        power += w * w;
        const float pan = v.pos * std::clamp(u.spread, 0.0f, 1.0f);
        v.gainL = w * std::sqrt(1.0f - pan);
        v.gainR = w * std::sqrt(1.0f + pan);
    }
    const float norm = power > 0.0f ? 1.0f / std::sqrt(power) : 0.0f;
    for (int k = 0; k < voices; ++k) {
        out[static_cast<size_t>(k)].gainL *= norm;
        out[static_cast<size_t>(k)].gainR *= norm;
    }
    return voices;
}

} // namespace moder
