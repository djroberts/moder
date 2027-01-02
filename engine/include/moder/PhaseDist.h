#pragma once

// Phase Distortion: a generator slot (GeneratorSlot::pd) modelled on the mid-80s phase distortion synths.
//
// A line reads a cosine through a warped phase: with no warp it is a sine, the more warp (the DCW, "digitally
// controlled wave") the further the phase bends into a saw, square, pulse, double sine or saw-pulse. The three
// resonant waves instead run a cosine at a multiple of the pitch (rising with the DCW) under a window that resets
// every cycle: a filter-like resonance sweep with no filter.
//
// A voice has two lines, each with two waves (played on alternate cycles when the second is set) and three 8-step
// envelopes: DCO (pitch), DCW (warp amount) and DCA (amplitude). Line modes: 1, 2, 1+1' (line 1 plus a detuned copy)
// and 1+2' (line 1 plus line 2 detuned). Ring modulation multiplies line 2 by line 1, noise modulation shakes line 2's
// pitch with noise. A vibrato (4 waves, delay, rate, depth) moves both lines.
//
// Values are kept in the original units (rates and levels 0..99, DCO levels 0..63, key follow 0..9, detune fine 0..60),
// so voices imported from sysex dumps play as stored. The envelope rate, level and pitch curves are approximations of
// the hardware (no bit-exact reference): see pd::segmentPerSecond, pd::dcaGain, pd::dcoSemis.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace moder {

inline constexpr int kNumPdWaves = 8;  // Saw, Square, Pulse, Double Sine, Saw-Pulse, Reso 1 (saw), Reso 2 (triangle), Reso 3 (trapezoid)
inline constexpr int kPdWaveNone = -1; // a line's second wave: off
inline constexpr int kPdSteps = 8;
inline constexpr int kNumPdLineModes = 4; // 1, 2, 1+1', 1+2'
inline constexpr int kPdLine1 = 0, kPdLine2 = 1, kPdLine11 = 2, kPdLine12 = 3;
inline constexpr int kNumPdVibWaves = 4;  // triangle, saw up, saw down, square

// One 8-step envelope. Step i moves to level[i] at rate[i]; the envelope holds at `sustain` (-1: none) while the key
// is down and stops at `end` (0..7). Released before or at the sustain step, it goes on with the step after it (no
// sustain: straight to the end step).
struct PdEnvelope {
    std::array<std::uint8_t, kPdSteps> rate{};  // 0..99 (99 = fastest)
    std::array<std::uint8_t, kPdSteps> level{}; // 0..99 (DCO: 0..63)
    int sustain = -1;
    int end = 0;

    bool operator==(const PdEnvelope&) const = default;
};

struct PdLine {
    int wave1 = 0;                 // 0..kNumPdWaves-1
    int wave2 = kPdWaveNone;       // kPdWaveNone or a wave (played every other cycle)
    PdEnvelope dco, dcw, dca;
    int dcwKeyFollow = 0;          // 0..9: higher notes get less warp
    int dcaKeyFollow = 0;          // 0..9: higher notes run the DCA faster
    bool operator==(const PdLine&) const = default;
};

struct PdSettings {
    int lineMode = kPdLine1;
    bool ring = false;   // line 2 (or 1') multiplied by line 1 (two-line modes)
    bool noise = false;  // line 2's pitch shaken by noise (two-line modes)
    int octave = 0;      // -1..1, the whole voice
    // Detune of the second line in 1+1' / 1+2': sign * (octave * 12 + note + fine / 60) semitones
    bool detuneDown = false;
    int detuneOctave = 0; // 0..3
    int detuneNote = 0;   // 0..11
    int detuneFine = 0;   // 0..60
    int vibWave = 0;      // 0..3
    int vibDelay = 0, vibRate = 0, vibDepth = 0; // 0..99
    std::array<PdLine, 2> lines{};
    bool operator==(const PdSettings&) const = default;

    // A plain voice: line 1, saw, DCW from 70 decaying to 20, DCA organ-like (full while held, quick release).
    static PdSettings init() noexcept {
        PdSettings s;
        for (auto& l : s.lines) {
            l.wave1 = 0;
            l.dca.rate = {99, 50, 0, 0, 0, 0, 0, 0};
            l.dca.level = {99, 0, 0, 0, 0, 0, 0, 0};
            l.dca.sustain = 0;
            l.dca.end = 1;
            l.dcw.rate = {99, 40, 50, 0, 0, 0, 0, 0};
            l.dcw.level = {70, 20, 0, 0, 0, 0, 0, 0};
            l.dcw.sustain = 1;
            l.dcw.end = 2;
            l.dco.rate = {99, 0, 0, 0, 0, 0, 0, 0};
            l.dco.level = {0, 0, 0, 0, 0, 0, 0, 0};
            l.dco.sustain = -1;
            l.dco.end = 0;
        }
        return s;
    }
};

namespace pd {

inline constexpr double kTwoPi = 6.283185307179586;

// A step's slope in level units (0..99) per second at rate 0..99: about 40 s for the full range at 0, ~2 ms at 99.
inline double segmentPerSecond(int rate) noexcept {
    const double r = std::clamp(rate, 0, 99) / 99.0;
    return 99.0 / 40.0 * std::exp2(r * 14.3);
}
// DCA level 0..99 -> gain: 0.5 dB per step below 99, faded to silence over the bottom steps.
inline float dcaGain(float level) noexcept {
    if (level <= 0.0f)
        return 0.0f;
    const float g = std::pow(10.0f, (level - 99.0f) * 0.5f / 20.0f);
    return level < 8.0f ? g * level / 8.0f : g;
}
// DCO level 0..63 -> semitones above the note (63 = two octaves).
inline double dcoSemis(float level) noexcept { return static_cast<double>(level) * (24.0 / 63.0); }
// Vibrato rate 0..99 -> Hz (~0.06 .. 12 Hz), delay 0..99 -> seconds (0 .. 6 s), depth 0..99 -> semitones (0 .. 3).
inline double vibratoHz(int rate) noexcept { return 0.06 * std::exp2(std::clamp(rate, 0, 99) / 99.0 * 7.6); }
inline double vibratoDelay(int delay) noexcept {
    const double d = std::clamp(delay, 0, 99) / 99.0;
    return d * d * 6.0;
}
inline double vibratoSemis(int depth) noexcept {
    const double d = std::clamp(depth, 0, 99) / 99.0;
    return d * d * 3.0;
}
// Detune of the second line, semitones.
inline double detuneSemis(const PdSettings& s) noexcept {
    const double st = std::clamp(s.detuneOctave, 0, 3) * 12.0 + std::clamp(s.detuneNote, 0, 11) + std::clamp(s.detuneFine, 0, 60) / 60.0;
    return s.detuneDown ? -st : st;
}

// The cosine read through the phase warp of `wave` at amount d (0..1), phase x in [0, 1). -1..1.
inline double sample(int wave, double x, double d) noexcept {
    d = std::clamp(d, 0.0, 1.0) * 0.98; // (never a vertical edge)
    auto sawWarp = [](double t, double amt) {
        const double m = 0.5 - 0.5 * amt; // breakpoint: the first half of the cosine is played in the first m of the cycle
        return t < m ? 0.5 * t / m : 0.5 + 0.5 * (t - m) / (1.0 - m);
    };
    switch (wave) {
    case 0: // Saw
        return std::cos(kTwoPi * sawWarp(x, d));
    case 1: { // Square: each half falls (rises) early, then holds
        const bool second = x >= 0.5;
        const double h = second ? (x - 0.5) * 2.0 : x * 2.0;
        const double w = std::min(h / (1.0 - d), 1.0) * 0.5;
        return std::cos(kTwoPi * (second ? 0.5 + w : w));
    }
    case 2: // Pulse: the whole cosine early in the cycle, then held high
        return std::cos(kTwoPi * std::min(x / (1.0 - d), 1.0));
    case 3: { // Double sine: the phase runs ahead in the first half and back in the second (two humps at full warp)
        const double a = x < 0.5 ? x : 1.0 - x;
        const double p = a * (1.0 + d);
        return std::cos(kTwoPi * (x < 0.5 ? p : 1.0 - p));
    }
    case 4: { // Saw-pulse: a saw squeezed into the start of the cycle, then held high
        const double k = 1.0 - 0.5 * d;
        return x < k ? std::cos(kTwoPi * sawWarp(x / k, d)) : 1.0;
    }
    default: { // Resonant: a cosine at a multiple of the pitch under a window that resets every cycle
        const double mult = 1.0 + d * 15.0;
        const double c = x * mult - std::floor(x * mult);
        double w;
        if (wave == 5)
            w = 1.0 - x; // saw window
        else if (wave == 6)
            w = 1.0 - std::abs(2.0 * x - 1.0); // triangle window
        else
            w = std::min(1.0, 2.0 * (1.0 - x)); // trapezoid window
        return 1.0 - (1.0 - std::cos(kTwoPi * c)) * w;
    }
    }
}
inline bool resonant(int wave) noexcept { return wave >= 5; }

// The highest DCW a line's envelope reaches while the key is held (its sustain, or the end without one), 0..1.
inline double peakDcw(const PdEnvelope& e) noexcept {
    const int last = std::clamp(e.sustain >= 0 ? e.sustain : e.end, 0, kPdSteps - 1);
    int top = 0;
    for (int i = 0; i <= last; ++i)
        top = std::max(top, static_cast<int>(e.level[static_cast<size_t>(i)]));
    return top / 99.0;
}

// For displays: one cycle of the voice at phase x (0..1), every sounding line at its peak DCW plus `warp` (no detune).
inline double displayValue(const PdSettings& s, double x, double warp) noexcept {
    const int mode = std::clamp(s.lineMode, 0, kNumPdLineModes - 1);
    auto line = [&](int l) {
        const auto& ln = s.lines[static_cast<size_t>(l)];
        return sample(std::clamp(ln.wave1, 0, kNumPdWaves - 1), x - std::floor(x), std::clamp(peakDcw(ln.dcw) + warp, 0.0, 1.0));
    };
    switch (mode) {
    case kPdLine2: return line(1);
    case kPdLine11: return line(0);
    case kPdLine12: return 0.5 * (line(0) + line(1));
    default: return line(0);
    }
}

// A running 8-step envelope (one per line and kind, per voice).
struct EnvState {
    double value = 0.0; // current level (0..99)
    int step = 0;
    bool done = false;  // reached the end step's level
    bool released = false;

    void start(bool keepValue) noexcept { // keepValue: a retrigger starts from where the envelope is (no click)
        if (!keepValue)
            value = 0.0;
        step = 0;
        done = false;
        released = false;
    }
    void release(const PdEnvelope& e) noexcept {
        if (released)
            return;
        released = true;
        const int end = std::clamp(e.end, 0, kPdSteps - 1);
        if (e.sustain >= 0 && e.sustain < end && step <= e.sustain) {
            step = e.sustain + 1;
            done = false;
        } else if (e.sustain < 0 || step <= end) {
            step = end; // no sustain (or it is the end step): straight to the end level
            done = false;
        }
    }
    // Advances by `seconds`, rates scaled by rateMul. Returns the level.
    double advance(const PdEnvelope& e, double seconds, double rateMul) noexcept {
        const int end = std::clamp(e.end, 0, kPdSteps - 1);
        double left = seconds;
        while (!done && left > 0.0) {
            const auto k = static_cast<size_t>(std::clamp(step, 0, kPdSteps - 1));
            const double target = e.level[k];
            const double slope = segmentPerSecond(e.rate[k]) * rateMul;
            const double dist = std::abs(target - value);
            const double need = dist / slope;
            if (need > left) {
                value += (target > value ? 1.0 : -1.0) * slope * left;
                left = 0.0;
                break;
            }
            value = target;
            left -= need;
            if (!released && step == e.sustain)
                break; // hold
            if (step >= end) {
                done = true;
                break;
            }
            ++step;
        }
        return value;
    }
    // True once a released envelope has reached its end (for the DCA: the line is silent from here).
    bool finished() const noexcept { return done && released; }
};

// One voice read from a sysex tone dump (with a name when the dump carries one).
struct SysexVoice {
    PdSettings settings;
    std::string name; // "" when the dump has none
    int program = -1; // the program byte of the dump (-1: unknown)
};

// Decodes the 128 tone bytes (after de-nibbling) into settings. The layout and encodings follow the published
// MIDI implementation; values out of range are clamped.
inline PdSettings decodeTone(const std::uint8_t* b) noexcept {
    PdSettings s;
    const int pflag = b[0];
    s.lineMode = pflag & 3;
    const int oct = (pflag >> 2) & 3;
    s.octave = oct == 1 ? 1 : oct == 2 ? -1 : 0;
    s.detuneDown = (b[1] & 1) != 0;
    s.detuneFine = std::clamp(static_cast<int>(std::lround((b[2] >> 2) * 60.0 / 63.0)), 0, 60);
    s.detuneOctave = std::clamp(b[3] / 12, 0, 3);
    s.detuneNote = b[3] % 12;
    switch (b[4]) {
    case 0x04: s.vibWave = 1; break;
    case 0x20: s.vibWave = 2; break;
    case 0x02: s.vibWave = 3; break;
    default: s.vibWave = 0; break; // 0x08: triangle
    }
    s.vibDelay = std::clamp<int>(b[5], 0, 99);
    s.vibRate = std::clamp<int>(b[8], 0, 99);
    s.vibDepth = std::clamp<int>(b[11], 0, 99);

    // Waveform words: first wave bits 7..5 of the first byte, second wave bits 4..2, bit 1 = second wave on;
    // second byte bits 7..6 = resonance window (with code 6), bit 5 = ring, bit 3 = noise (line 1's word).
    auto waveOf = [](int code, int reso) {
        switch (code) {
        case 0: return 0;
        case 1: return 1;
        case 2: return 2;
        case 4: return 3;
        case 5: return 4;
        case 6: return reso == 1 ? 5 : reso == 2 ? 6 : 7;
        default: return 0;
        }
    };
    auto words = [&](int at, PdLine& line, bool first) {
        const int w0 = b[at], w1 = b[at + 1];
        const int reso = (w1 >> 6) & 3;
        line.wave1 = waveOf((w0 >> 5) & 7, reso);
        line.wave2 = (w0 & 0x02) != 0 ? waveOf((w0 >> 2) & 7, reso) : kPdWaveNone;
        if (first) {
            s.ring = (w1 & 0x20) != 0;
            s.noise = (w1 & 0x08) != 0;
        }
    };
    auto keyFollow = [](int v) { return std::clamp(v & 0x0F, 0, 9); };
    // Envelope: end byte (end step 0..7), then 8 (rate, level) pairs; bit 7 of a level = sustain here.
    enum Kind { Dca, Dcw, Dco };
    auto env = [&](int at, PdEnvelope& e, Kind kind) {
        e.end = std::clamp(b[at] & 7, 0, kPdSteps - 1);
        e.sustain = -1;
        for (int i = 0; i < kPdSteps; ++i) {
            const int r = b[at + 1 + 2 * i] & 0x7F, l = b[at + 2 + 2 * i];
            if ((l & 0x80) != 0 && e.sustain < 0)
                e.sustain = i;
            const int lv = l & 0x7F;
            int rate = 0, level = 0;
            switch (kind) {
            case Dca:
                rate = static_cast<int>(std::lround(r * 99.0 / 119.0));
                level = lv == 0 ? 0 : lv - 28;
                break;
            case Dcw:
                rate = static_cast<int>(std::lround(std::max(0, r - 8) * 99.0 / 119.0));
                level = static_cast<int>(std::lround(lv * 99.0 / 127.0));
                break;
            case Dco:
                rate = static_cast<int>(std::lround(r * 99.0 / 127.0));
                level = lv >= 68 ? lv - 4 : lv;
                break;
            }
            e.rate[static_cast<size_t>(i)] = static_cast<std::uint8_t>(std::clamp(rate, 0, 99));
            e.level[static_cast<size_t>(i)] = static_cast<std::uint8_t>(std::clamp(level, 0, kind == Dco ? 63 : 99));
        }
        if (e.sustain > e.end)
            e.sustain = -1;
    };
    words(14, s.lines[0], true);
    s.lines[0].dcaKeyFollow = keyFollow(b[16]);
    s.lines[0].dcwKeyFollow = keyFollow(b[18]);
    env(20, s.lines[0].dca, Dca);
    env(37, s.lines[0].dcw, Dcw);
    env(54, s.lines[0].dco, Dco);
    words(71, s.lines[1], false);
    s.lines[1].dcaKeyFollow = keyFollow(b[73]);
    s.lines[1].dcwKeyFollow = keyFollow(b[75]);
    env(77, s.lines[1].dca, Dca);
    env(94, s.lines[1].dcw, Dcw);
    env(111, s.lines[1].dco, Dco);
    return s;
}

// Every tone dump in a sysex file: F0 44 00 00 7n 20 pp <256 nibbles, low first> [<32 nibbles of name>] F7
// (bank files are several of them back to back). Anything else in the file is skipped.
inline std::vector<SysexVoice> parseSysex(const std::uint8_t* data, size_t size) {
    std::vector<SysexVoice> out;
    size_t i = 0;
    while (i < size) {
        if (data[i] != 0xF0) {
            ++i;
            continue;
        }
        size_t endPos = i + 1;
        while (endPos < size && data[endPos] != 0xF7)
            ++endPos;
        const size_t len = endPos - i; // bytes from F0 up to (not including) F7
        if (endPos < size && len >= 7 + 256 && data[i + 1] == 0x44 && data[i + 2] == 0x00 && data[i + 3] == 0x00
            && (data[i + 4] & 0xF0) == 0x70 && data[i + 5] == 0x20) {
            const std::uint8_t* nib = data + i + 7;
            const size_t nibbles = len - 7;
            std::array<std::uint8_t, 144> bytes{};
            const size_t count = std::min<size_t>(nibbles / 2, bytes.size());
            for (size_t k = 0; k < count; ++k)
                bytes[k] = static_cast<std::uint8_t>((nib[2 * k] & 0x0F) | ((nib[2 * k + 1] & 0x0F) << 4));
            SysexVoice v;
            v.settings = decodeTone(bytes.data());
            v.program = data[i + 6];
            if (count >= 144) { // a 16-character name after the tone
                for (size_t k = 128; k < 144; ++k)
                    if (bytes[k] >= 0x20 && bytes[k] < 0x7F)
                        v.name.push_back(static_cast<char>(bytes[k]));
                while (!v.name.empty() && v.name.back() == ' ')
                    v.name.pop_back();
            }
            out.push_back(std::move(v));
        }
        i = endPos + 1;
    }
    return out;
}

} // namespace pd

// One voice of a phase distortion slot: phases, envelopes, vibrato and noise per line.
struct PdVoiceState {
    bool started = false;  // envelopes running (false: start them at the next render)
    bool fresh = true;     // the next start is a new note (envelopes from 0, phases from the slot's place)
    bool keyUp = false;    // the key went up (applied at the next render)
    bool released = false; // key up applied
    double note = 60.0;    // played note at the start (key follow)
    std::array<double, 2> phase{};   // the two sounding lines
    std::array<int, 2> cycle{};      // cycle counters (alternate waves)
    std::array<std::array<pd::EnvState, 3>, 2> env{}; // [line][dco, dcw, dca]
    double vibPhase = 0.0, vibTime = 0.0;
    std::uint32_t noise = 0x1234567u;
    double noiseValue = 0.0, noisePhase = 0.0;
    float dcX = 0.0f, dcY = 0.0f;    // DC blocker (the warped waves carry DC)
    float lastWarp = 0.0f;           // the DCW offset at the end of the last chunk (ramped from there)
};

} // namespace moder
