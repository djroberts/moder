#pragma once

// VCO64: the C64-style chip oscillator of hellkitty's VCO64 Rack module, as a generator slot (GeneratorSlot::vco64).
//
// One voice is the chip's 24-bit phase accumulator read out through its waveform logic and the 6581's
// non-linear 12-bit DAC: triangle, saw and pulse, and their combinations (the chip ANDs the waveform bits,
// modelled here with the sampled / bit-equation tables in Vco64Tables.h). Ring modulation XORs the waveform
// with the top bit of a second accumulator, as VCO64 does (triangle as on the chip; saw, pulse and the
// combinations are VCO64's extension). Differences from VCO64: the ring accumulator follows the note at an
// interval (Ring Semis) instead of its own V/Oct input; there is no noise, no sub oscillator; and the pitch is
// not limited to the chip's 16-bit frequency register (~3.9 kHz).
//
// Credits: the waveform model and tables come from hellkitty's sidnificant code, which follows reSID and
// reDIP-SID by Dag Lem (https://github.com/daglem/reSID, https://github.com/daglem/reDIP-SID).

#include "moder/Vco64Tables.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace moder {

// Waveform bits as on the chip (append only: saved as a choice index 0..6 = bits 1..7).
inline constexpr int kVco64Triangle = 0x01, kVco64Saw = 0x02, kVco64Pulse = 0x04;
inline constexpr int kVco64Noise = 0x08; // the chip's noise: table rows only (the slot's wave has none)
inline constexpr int kNumVco64Waves = 7;   // every non-empty combination of the three bits
inline constexpr int kMaxVco64Voices = 3;  // VCO64's unison: the voice and two detuned copies
inline constexpr int kVco64TableRows = 12;
inline constexpr int kVco64TableOneShot = 0, kVco64TableLoop = 1, kVco64TablePingPong = 2;

struct Vco64Settings {
    int wave = kVco64Saw;    // waveform bits (kVco64Triangle | kVco64Saw | kVco64Pulse), 1..7
    bool ring = false;       // ring modulation on
    float ringSemis = 7.0f;  // Track: the ring accumulator's pitch above the voice, -24..24 semitones
    bool ringFixed = false;  // Fixed: the ring accumulator runs at ringHz whatever the note (VCO64 with its input unpatched: C4)
    float ringHz = 261.6256f; // 1..5000 Hz
    // VCO64's unison: 1 = the voice alone, 2 = plus a copy `detuneSemis` above, 3 = plus one as far below.
    // The voices are summed as they are (no level compensation, no panning), like the module.
    int voices = 1;
    float detuneSemis = 0.0f; // 0..1 semitone
    // VCO64Arp's arpeggiator: the held notes, low to high, cycled by one voice (see SlotOscillator::setArpChord);
    // one held note just plays. Speed 0..1 = 0.5 .. 128 Hz (vco64::arpRateHz).
    int arp = 0;              // kVco64ArpOff / Up / Down / PingPong
    float arpSpeed = 0.5f;
    // VCO64Arp's table: rows stepped by their own clock (from the note start), each adding a semitone offset and
    // optionally overriding the wave and pulse width. Runs on top of the arp (the offset adds to the chord note).
    bool tableOn = false;
    int tableMode = 1;        // kVco64TableOneShot / Loop / PingPong
    float tableSpeed = 0.5f;  // 0..1 = 0.5 .. 128 rows per second (vco64::arpRateHz)
    int tableLength = 12;     // rows played, 2..kVco64TableRows
    struct Row {
        int semis = 0;        // -24..24
        int wave = 0;         // 0 = the slot's wave, else waveform bits 1..7, or kVco64Noise
        int pw = 0;           // 0 = the slot's width, else -7..7 -> 0.5 + pw / 14
    };
    std::array<Row, kVco64TableRows> rows{};
};
inline constexpr int kVco64ArpOff = 0, kVco64ArpUp = 1, kVco64ArpDown = 2, kVco64ArpPingPong = 3;
inline constexpr int kMaxArpNotes = 16;

namespace vco64 {

struct Tables {
    std::array<std::uint16_t, 4096> dac{};  // 6581 DAC: 12-bit input -> output with its R-2R bit weights
    std::array<std::uint8_t, 4096> st{}, pst{};
};

// The 6581 DAC (2R/R = 2.5, no termination) and the computed combined waveforms. Built once, on first use.
inline const Tables& tables() {
    static const Tables t = [] {
        Tables r;
        constexpr int kBits = 12;
        constexpr double k2RdivR = 2.5;
        std::array<double, kBits> weight{};
        for (int bit = 0; bit < kBits; ++bit) {
            double vn = 1.0, rn = 1.0e12;
            const double R = 1.0, R2 = k2RdivR * R;
            for (int n = 0; n < bit; ++n)
                rn = R + (R2 * rn) / (R2 + rn);
            rn = (R2 * rn) / (R2 + rn);
            vn = vn * (rn / R2);
            for (int n = bit + 1; n < kBits; ++n) {
                const double i = vn / (rn + R);
                rn = (R2 * (rn + R)) / (R2 + (rn + R));
                vn = rn * i;
            }
            weight[static_cast<size_t>(bit)] = vn;
        }
        for (int i = 0; i < 4096; ++i) {
            double sum = 0.0;
            for (int bit = 0; bit < kBits; ++bit)
                if ((i >> bit) & 1)
                    sum += weight[static_cast<size_t>(bit)] * 4095.0;
            r.dac[static_cast<size_t>(i)] = static_cast<std::uint16_t>(std::lround(sum));
            r.st[static_cast<size_t>(i)] = waveform_ST_6581(static_cast<std::uint16_t>(i));
            r.pst[static_cast<size_t>(i)] = waveform_PST_6581(static_cast<std::uint16_t>(i));
        }
        return r;
    }();
    return t;
}

// One output of a voice: accumulator `acc` (24 bit), ring accumulator `ringAcc` (24 bit, used when `ring`),
// pulse width `pw` (12 bit: the pulse is high while the accumulator's top 12 bits are >= pw).
// Returns the DAC output, 0..4095.
inline std::uint16_t sample(const Tables& t, int wave, std::uint32_t acc, std::uint32_t ringAcc, bool ring, std::uint32_t pw) noexcept {
    const std::uint32_t ringMsb = ring ? (ringAcc >> 23) & 1u : 0u;
    auto dac8 = [&](std::uint8_t v) { return t.dac[static_cast<size_t>(v) << 4]; };
    switch (wave & 7) {
    case kVco64Triangle: {
        const std::uint32_t msb = ((acc >> 23) & 1u) ^ ringMsb;
        if (msb != 0)
            acc = ~acc;
        return t.dac[(acc >> 11) & 0xFFFu];
    }
    case kVco64Saw:
        if (ringMsb != 0)
            acc = ~acc;
        return t.dac[(acc >> 12) & 0xFFFu];
    case kVco64Pulse:
        if (ringMsb != 0)
            acc = ~acc;
        return t.dac[((acc >> 12) & 0xFFFu) >= pw ? 0xFFFu : 0u];
    case kVco64Triangle | kVco64Saw: {
        const std::uint32_t msb = ((acc >> 23) & 1u) ^ ringMsb;
        if (msb != 0)
            acc = ~acc;
        const std::uint32_t sawTri = ((acc >> 11) & 0xFFEu) | ((acc >> 12) & 0x001u);
        return dac8(t.st[sawTri]);
    }
    case kVco64Triangle | kVco64Pulse: {
        if (ringMsb != 0)
            acc = ~acc;
        std::uint32_t folded = acc;
        if ((folded >> 23) & 1u)
            folded = ~folded;
        if (((acc >> 12) & 0xFFFu) < pw)
            return 0;
        return dac8(pt_6581_data[(folded >> 11) & 0x7FFu]);
    }
    case kVco64Saw | kVco64Pulse: {
        if (ringMsb != 0)
            acc = ~acc;
        const std::uint32_t saw = (acc >> 12) & 0xFFFu;
        if (saw < pw)
            return 0;
        return dac8(ps_6581_data[saw]);
    }
    case kVco64Triangle | kVco64Saw | kVco64Pulse: {
        std::uint32_t folded = acc;
        if ((folded >> 23) & 1u)
            folded = ~folded;
        if (((acc >> 12) & 0xFFFu) < pw)
            return 0;
        const std::uint32_t sawTri = ((folded >> 11) & 0xFFEu) | ((folded >> 12) & 0x001u);
        const std::uint16_t v = dac8(t.pst[sawTri]);
        return ringMsb != 0 ? static_cast<std::uint16_t>(~static_cast<std::uint32_t>(v) & 0xFFFu) : v;
    }
    default:
        return 0;
    }
}

// Arp speed 0..1 -> steps per second, as VCO64Arp: 0.5 * 2^(8 * speed), 0.5 .. 128 Hz.
inline double arpRateHz(float speed) noexcept {
    const float s = speed < 0.0f ? 0.0f : speed > 1.0f ? 1.0f : speed;
    return 0.5 * std::exp2(8.0 * static_cast<double>(s));
}

// The next step of an arp over `count` notes: index and (ping-pong) direction, as VCO64Arp steps.
inline void arpStep(int mode, int count, int& index, int& dir) noexcept {
    if (count <= 1) {
        index = 0;
        dir = 1;
    } else if (mode == kVco64ArpUp) {
        index = index + 1 >= count ? 0 : index + 1;
    } else if (mode == kVco64ArpDown) {
        index = index - 1 < 0 ? count - 1 : index - 1;
    } else {
        index += dir;
        if (index >= count) {
            dir = -1;
            index = count - 2;
        } else if (index < 0) {
            dir = 1;
            index = 1;
        }
    }
    index = index < 0 ? 0 : index >= count ? count - 1 : index;
}

// The table's next row over `length` rows, as VCO64Arp: one-shot holds the last (done), loop wraps, ping-pong bounces.
inline void tableStep(int mode, int length, int& index, int& dir, bool& done) noexcept {
    if (done || length <= 1) {
        index = length <= 1 ? 0 : index;
        return;
    }
    if (mode == kVco64TableOneShot) {
        if (index + 1 >= length)
            done = true;
        else
            ++index;
    } else if (mode == kVco64TableLoop) {
        index = index + 1 >= length ? 0 : index + 1;
    } else {
        index += dir;
        if (index >= length) {
            dir = -1;
            index = length - 2;
        } else if (index < 0) {
            dir = 1;
            index = 1;
        }
    }
    index = index < 0 ? 0 : index >= length ? length - 1 : index;
}

// A table row's pulse width override -7..7 -> width (VCO64Arp: 0.5 + v / 14, kept off the ends).
inline float tablePulseWidth(int v) noexcept {
    const float w = 0.5f + static_cast<float>(v) / 14.0f;
    return w < 0.01f ? 0.01f : w > 0.99f ? 0.99f : w;
}

// The chip's noise: a 23-bit LFSR (taps 22, 17) clocked on each rise of accumulator bit 19, read out on 8 of its bits
// into the DAC's top bits (as sidnificant / reSID). `fresh`: the first clock after a reset feeds a 1 (as VCO64).
inline constexpr std::uint32_t kNoiseSeed = 0x7FFFFFu;
inline void clockNoise(std::uint32_t& lfsr, bool& fresh) noexcept {
    const std::uint32_t feedback = (fresh ? 1u : (lfsr >> 22) & 1u) ^ ((lfsr >> 17) & 1u);
    lfsr = ((lfsr << 1) | feedback) & 0x7FFFFFu;
    fresh = false;
}
inline std::uint16_t noise(const Tables& t, std::uint32_t lfsr) noexcept {
    const std::uint32_t n8 = ((lfsr >> 20) & 1u) << 7 | ((lfsr >> 18) & 1u) << 6 | ((lfsr >> 14) & 1u) << 5 | ((lfsr >> 11) & 1u) << 4
                             | ((lfsr >> 9) & 1u) << 3 | ((lfsr >> 5) & 1u) << 2 | ((lfsr >> 2) & 1u) << 1 | (lfsr & 1u);
    return t.dac[n8 << 4];
}

// Phase 0..1 -> the 24-bit accumulator.
inline std::uint32_t accumulator(double phase) noexcept {
    return static_cast<std::uint32_t>(phase * 16777216.0) & 0xFFFFFFu;
}

// Pulse width 0..1 -> the 12-bit compare value.
inline std::uint32_t pulseWidth(float width) noexcept {
    const float w = width < 0.0f ? 0.0f : width > 1.0f ? 1.0f : width;
    return static_cast<std::uint32_t>(w * 4095.0f + 0.5f);
}

// A sample as audio: the DAC's 0..4095 around 0 (about -1..1; the DAC's own offset is left for a DC blocker).
inline float toAudio(std::uint16_t dac) noexcept { return static_cast<float>(dac) * (1.0f / 2048.0f) - 1.0f; }

// The slot's value at phase `ph` (0..1, any range) for displays: one voice, ring accumulator at its interval
// (Fixed: at ringHz against a voice at `displayHz`).
inline float valueAt(const Vco64Settings& s, double ph, float width, double displayHz = 261.6256) noexcept {
    const double ringRatio = s.ringFixed ? static_cast<double>(s.ringHz) / displayHz : std::exp2(static_cast<double>(s.ringSemis) / 12.0);
    double rp = ph * ringRatio;
    ph -= std::floor(ph);
    rp -= std::floor(rp);
    return toAudio(sample(tables(), s.wave, accumulator(ph), accumulator(rp), s.ring, pulseWidth(width)));
}

} // namespace vco64
} // namespace moder
