#pragma once

#include "moder/Envelope.h"

#include <array>
#include <cstdint>
#include <initializer_list>

namespace moder {

// FM generator: six sine operators with free routing (any operator modulates any other, itself included),
// each with its own AHDSR envelope. Operators are numbered 1..6 in the UI and 0..5 here.
constexpr int kNumFmOps = 6;
constexpr int kNumFmAlgorithms = 32; // classic six-operator routings, offered as presets for the matrix

// Phase deviation, in turns, of a modulator at full output (level 1, envelope 1, cell 1, amount 1): about 4 pi radians.
constexpr double kFmIndexTurns = 2.0;
// Self-feedback at 1: phase deviation, in turns, from the averaged last two outputs. Past ~0.3 the loop turns to noise.
constexpr double kFmFeedbackTurns = 0.3;

struct FmOperator {
    float ratio = 1.0f;       // frequency multiple of the slot's pitch (0.5 .. 32)
    float detuneCents = 0.0f; // -50 .. 50, on top of the ratio
    bool fixed = false;       // true: plays fixedHz, whatever the note
    float fixedHz = 440.0f;
    float level = 1.0f;       // 0..1 output (with the envelope): scales both what it modulates and what is heard
    float velocity = 0.0f;    // 0..1: how much note velocity scales the level (0 = not at all)
    float keyScale = 0.0f;    // -1..1: level per octave away from C4 (1 = halved per octave up, doubled per octave down)
    // Defaults: instant, full sustain, so a carrier follows the oscillator's amp envelope until it is shaped.
    AhdsrEnvelope::Parameters env{0.0f, 0.0f, 0.0f, 1.0f, 0.28f, 0.0f, 0.0f, 0.0f};

    // DX7 operator (used instead of level / velocity / keyScale / env / detuneCents while FmSettings::dx.on).
    // Raw DX7 values: rates and levels 0..99, curves 0..3 (-LIN -EXP +EXP +LIN), detune -7..7.
    struct Dx {
        std::array<std::uint8_t, 4> rate{99, 99, 99, 99}, level{99, 99, 99, 0};
        std::uint8_t outputLevel = 99, velSens = 0, ampModSens = 0, rateScale = 0;
        std::uint8_t breakPoint = 39, leftDepth = 0, rightDepth = 0, leftCurve = 0, rightCurve = 0;
        std::int8_t detune = 0;
    } dx;

    // Chip operator (used in voice mode with a chip model, see FmChipModel): the 4-op chips' register values.
    //   ar / d1r / d2r 0..31, rr 0..15 (the 2-op/4-op PC model: ar / d1r / rr 0..15, d2r unused), sl 0..15 (3 dB steps),
    //   tl 0..127 (0.75 dB steps; PC 0..63), ks 0..3 (rate key scaling; PC: 0 / 1 = KSR off / on), mul 0..15,
    //   dt1 -3..3, dt2 0..3 (arcade), am (LFO tremolo on), ssg 0..15 (console looping envelope; bit 3 = on),
    //   wave 0..7 (PC), ksl 0..3 (PC level key scaling), sustain (PC: hold at the sustain level), vib (PC vibrato).
    struct Chip {
        std::uint8_t ar = 31, d1r = 0, d2r = 0, rr = 15, sl = 0, tl = 0, ks = 0, mul = 1;
        std::int8_t dt1 = 0;
        std::uint8_t dt2 = 0, ssg = 0, wave = 0, ksl = 0;
        bool am = false, sustain = true, vib = false;
    } chip;
};

// Voice mode's engine model: what the operators' envelopes, levels, tables, LFO and waveforms behave like.
enum class FmChipModel : std::uint8_t {
    Classic6 = 0, // 6-operator classic (the dx fields)
    Arcade4,      // 4-operator arcade chip: DT2, 4-wave LFO with noise, AMD / PMD
    Console4,     // 4-operator console chip: looping (SSG) envelopes, 8-rate LFO, 9-bit ladder DAC
    Pc,           // 2 / 4-operator PC chip: 8 waveforms, fixed tremolo / vibrato, coarse envelopes
    kCount
};

// Chip voice settings (voice mode with a chip model).
struct FmChipVoice {
    std::uint8_t lfoFreq = 0;  // arcade 0..255; console 0..7 (rate index, 8 = off is lfoOn false)
    bool lfoOn = true;
    std::uint8_t amd = 0, pmd = 0; // arcade 0..127
    std::uint8_t lfoWave = 2;  // arcade 0 saw, 1 square, 2 triangle, 3 noise
    std::uint8_t ams = 0, pms = 0; // 0..3, 0..7
    bool deepAm = false, deepVib = false; // PC
    bool character = false;    // the chip's output: sum clipped, quantised (console: 9-bit ladder DAC)
};

// DX7 voice mode: the operators run the DX7's envelopes, level scaling and log levels, with its pitch
// envelope and LFO; feedback cells (any modulation from an operator into itself or one numbered above it)
// use the DX7's feedback scaling (a cell of 1 = DX7 feedback 7, each step down halves it).
struct DxVoiceSettings {
    bool on = false;
    std::array<std::uint8_t, 4> pitchRate{99, 99, 99, 99}, pitchLevel{50, 50, 50, 50};
    std::uint8_t lfoSpeed = 35, lfoDelay = 0, lfoPmd = 0, lfoAmd = 0, lfoWave = 0, pitchModSens = 3;
    bool lfoSync = true, oscSync = true;
    std::int8_t transpose = 0; // semitones (DX7 transpose - 24), equal tempered
    FmChipModel model = FmChipModel::Classic6;
    FmChipVoice chip;
};

using FmMatrix = std::array<std::array<float, kNumFmOps>, kNumFmOps>;

struct FmSettings {
    float amount = 1.0f;   // 0..1: scales every modulation between operators (the "brightness" macro)
    float feedback = 1.0f; // 0..1: scales every self-feedback (the matrix diagonal)
    // mod[to][from], 0..1: how much operator `from` modulates operator `to`. The diagonal is self-feedback.
    // A modulator numbered above its target is heard on the same sample, one at or below it on the previous one.
    FmMatrix mod{};
    std::array<float, kNumFmOps> out{}; // 0..1: how much of each operator is heard
    std::array<FmOperator, kNumFmOps> ops{};
    DxVoiceSettings dx;

    FmSettings() { out[0] = 1.0f; } // a plain sine until operators are routed
};

// A classic routing (a preset for the matrix, see applyFmAlgorithm). Every modulation goes from a higher to a lower
// operator; the feedback runs from fbFrom into fbTo.
struct FmAlgorithm {
    std::array<std::uint8_t, kNumFmOps> mods{}; // mods[i] bit j: operator j modulates operator i
    std::uint8_t carriers = 0;                  // bit i: operator i is heard
    std::uint8_t fbFrom = 5, fbTo = 5;          // feedback: fbFrom's output into fbTo's phase
};

namespace detail {
struct FmEdge {
    int from, to; // 1-based
};
constexpr FmAlgorithm fmAlg(std::initializer_list<FmEdge> edges, std::initializer_list<int> carriers, int fbFrom, int fbTo) {
    FmAlgorithm a;
    for (const auto& e : edges)
        a.mods[static_cast<size_t>(e.to - 1)] = static_cast<std::uint8_t>(a.mods[static_cast<size_t>(e.to - 1)] | (1u << (e.from - 1)));
    for (int c : carriers)
        a.carriers = static_cast<std::uint8_t>(a.carriers | (1u << (c - 1)));
    a.fbFrom = static_cast<std::uint8_t>(fbFrom - 1);
    a.fbTo = static_cast<std::uint8_t>(fbTo - 1);
    return a;
}
} // namespace detail

inline const FmAlgorithm& fmAlgorithm(int index) noexcept {
    using detail::fmAlg;
    static constexpr std::array<FmAlgorithm, kNumFmAlgorithms> table = {
        fmAlg({{2, 1}, {6, 5}, {5, 4}, {4, 3}}, {1, 3}, 6, 6),                 // 1
        fmAlg({{2, 1}, {6, 5}, {5, 4}, {4, 3}}, {1, 3}, 2, 2),                 // 2
        fmAlg({{2, 1}, {3, 2}, {5, 4}, {6, 5}}, {1, 4}, 6, 6),                 // 3
        fmAlg({{2, 1}, {3, 2}, {5, 4}, {6, 5}}, {1, 4}, 4, 6),                 // 4
        fmAlg({{2, 1}, {4, 3}, {6, 5}}, {1, 3, 5}, 6, 6),                      // 5
        fmAlg({{2, 1}, {4, 3}, {6, 5}}, {1, 3, 5}, 5, 6),                      // 6
        fmAlg({{2, 1}, {4, 3}, {5, 3}, {6, 5}}, {1, 3}, 6, 6),                 // 7
        fmAlg({{2, 1}, {4, 3}, {5, 3}, {6, 5}}, {1, 3}, 4, 4),                 // 8
        fmAlg({{2, 1}, {4, 3}, {5, 3}, {6, 5}}, {1, 3}, 2, 2),                 // 9
        fmAlg({{2, 1}, {3, 2}, {5, 4}, {6, 4}}, {1, 4}, 3, 3),                 // 10
        fmAlg({{2, 1}, {3, 2}, {5, 4}, {6, 4}}, {1, 4}, 6, 6),                 // 11
        fmAlg({{2, 1}, {4, 3}, {5, 3}, {6, 3}}, {1, 3}, 2, 2),                 // 12
        fmAlg({{2, 1}, {4, 3}, {5, 3}, {6, 3}}, {1, 3}, 6, 6),                 // 13
        fmAlg({{2, 1}, {4, 3}, {5, 4}, {6, 4}}, {1, 3}, 6, 6),                 // 14
        fmAlg({{2, 1}, {4, 3}, {5, 4}, {6, 4}}, {1, 3}, 2, 2),                 // 15
        fmAlg({{2, 1}, {3, 1}, {4, 3}, {5, 1}, {6, 5}}, {1}, 6, 6),            // 16
        fmAlg({{2, 1}, {3, 1}, {4, 3}, {5, 1}, {6, 5}}, {1}, 2, 2),            // 17
        fmAlg({{2, 1}, {3, 1}, {4, 1}, {5, 4}, {6, 5}}, {1}, 3, 3),            // 18
        fmAlg({{2, 1}, {3, 2}, {6, 4}, {6, 5}}, {1, 4, 5}, 6, 6),              // 19
        fmAlg({{3, 1}, {3, 2}, {5, 4}, {6, 4}}, {1, 2, 4}, 3, 3),              // 20
        fmAlg({{3, 1}, {3, 2}, {6, 4}, {6, 5}}, {1, 2, 4, 5}, 3, 3),           // 21
        fmAlg({{2, 1}, {6, 3}, {6, 4}, {6, 5}}, {1, 3, 4, 5}, 6, 6),           // 22
        fmAlg({{3, 2}, {6, 4}, {6, 5}}, {1, 2, 4, 5}, 6, 6),                   // 23
        fmAlg({{6, 3}, {6, 4}, {6, 5}}, {1, 2, 3, 4, 5}, 6, 6),                // 24
        fmAlg({{6, 4}, {6, 5}}, {1, 2, 3, 4, 5}, 6, 6),                        // 25
        fmAlg({{3, 2}, {5, 4}, {6, 4}}, {1, 2, 4}, 6, 6),                      // 26
        fmAlg({{3, 2}, {5, 4}, {6, 4}}, {1, 2, 4}, 3, 3),                      // 27
        fmAlg({{2, 1}, {4, 3}, {5, 4}}, {1, 3, 6}, 5, 5),                      // 28
        fmAlg({{4, 3}, {6, 5}}, {1, 2, 3, 5}, 6, 6),                           // 29
        fmAlg({{4, 3}, {5, 4}}, {1, 2, 3, 6}, 5, 5),                           // 30
        fmAlg({{6, 5}}, {1, 2, 3, 4, 5}, 6, 6),                                // 31
        fmAlg({}, {1, 2, 3, 4, 5, 6}, 6, 6),                                   // 32
    };
    return table[static_cast<size_t>(index < 0 ? 0 : index >= kNumFmAlgorithms ? kNumFmAlgorithms - 1 : index)];
}

// Fills the routing (matrix and outputs) from classic algorithm `index`: its modulations at full, its carriers
// heard at full, its feedback as a full diagonal cell (scaled by FmSettings::feedback), or, when it runs from
// one operator into another, as a light backward modulation.
inline void applyFmAlgorithm(int index, FmMatrix& mod, std::array<float, kNumFmOps>& out) noexcept {
    const auto& a = fmAlgorithm(index);
    for (size_t to = 0; to < static_cast<size_t>(kNumFmOps); ++to) {
        out[to] = (a.carriers >> to & 1u) != 0 ? 1.0f : 0.0f;
        for (size_t from = 0; from < static_cast<size_t>(kNumFmOps); ++from)
            mod[to][from] = (a.mods[to] >> from & 1u) != 0 ? 1.0f : 0.0f;
    }
    mod[a.fbTo][a.fbFrom] = a.fbFrom == a.fbTo ? 1.0f : 0.15f;
}

} // namespace moder
