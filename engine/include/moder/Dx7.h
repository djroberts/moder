#pragma once

// Yamaha DX7 compatibility: sysex voice data (single voices and 32-voice banks) and the DX7's own
// envelope, pitch envelope, LFO and scaling curves, modelled on the reverse-engineered behaviour in
// the Music Synthesizer for Android / Dexed engine (integer Q24 maths, here in doubles).
//
// Levels follow MSFA's units: an operator envelope level is log2 amplitude in Q24 (1 << 24 = one octave,
// i.e. 6 dB); 14 << 24 is a gain of 1, i.e. one turn of phase deviation when the operator modulates.

#include "moder/Fm.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace moder::dx7 {

constexpr int kVoiceSize = 155;  // an unpacked voice (VCED)
constexpr int kPackedSize = 128; // a voice in a 32-voice bulk dump (VMEM)
constexpr int kBankVoices = 32;
constexpr int kOpSize = 21;      // per operator in an unpacked voice; operator 6 comes first

using VoiceData = std::array<std::uint8_t, kVoiceSize>;

// Offsets in an unpacked voice. Operator parameters are at op * kOpSize + offset, op 0 = OP6 .. 5 = OP1.
enum OpOffset {
    OpR1 = 0, OpR2, OpR3, OpR4, OpL1, OpL2, OpL3, OpL4,
    OpBreakPoint = 8, OpLeftDepth, OpRightDepth, OpLeftCurve, OpRightCurve, OpRateScale, OpAmpModSens,
    OpVelSens, OpOutputLevel, OpMode, OpCoarse, OpFine, OpDetune
};
enum VoiceOffset {
    PitchR1 = 126, PitchR2, PitchR3, PitchR4, PitchL1, PitchL2, PitchL3, PitchL4,
    Algorithm = 134, Feedback, OscSync, LfoSpeed, LfoDelay, LfoPmd, LfoAmd, LfoSync, LfoWave, PitchModSens, Transpose,
    Name = 145, kNameLength = 10
};

// Offset of operator `op` (0 = OP1 .. 5 = OP6, as the rest of moder numbers them) in an unpacked voice.
constexpr int opBase(int op) noexcept { return (5 - op) * kOpSize; }

// Largest legal value of each byte of an unpacked voice.
inline std::uint8_t maxValue(int offset) noexcept {
    if (offset < 126) {
        switch (offset % kOpSize) {
        case OpLeftCurve: case OpRightCurve: return 3;
        case OpRateScale: return 7;
        case OpAmpModSens: return 3;
        case OpVelSens: return 7;
        case OpMode: return 1;
        case OpCoarse: return 31;
        case OpDetune: return 14;
        default: return 99;
        }
    }
    switch (offset) {
    case Algorithm: return 31;
    case Feedback: return 7;
    case OscSync: case LfoSync: return 1;
    case LfoWave: return 5;
    case PitchModSens: return 7;
    case Transpose: return 48;
    default: return offset >= Name ? 127 : 99;
    }
}

// The DX7's init voice (algorithm 1, operator 1 alone at full level, everything else off).
inline VoiceData initVoice() noexcept {
    VoiceData v{};
    for (int op = 0; op < 6; ++op) {
        const int b = opBase(op);
        for (int i = 0; i < 4; ++i)
            v[static_cast<size_t>(b + OpR1 + i)] = 99;
        v[static_cast<size_t>(b + OpL1)] = v[static_cast<size_t>(b + OpL2)] = v[static_cast<size_t>(b + OpL3)] = 99;
        v[static_cast<size_t>(b + OpBreakPoint)] = 39;
        v[static_cast<size_t>(b + OpOutputLevel)] = op == 0 ? 99 : 0;
        v[static_cast<size_t>(b + OpCoarse)] = 1;
        v[static_cast<size_t>(b + OpDetune)] = 7;
    }
    for (int i = 0; i < 4; ++i) {
        v[static_cast<size_t>(PitchR1 + i)] = 99;
        v[static_cast<size_t>(PitchL1 + i)] = 50;
    }
    v[OscSync] = 1;
    v[LfoSpeed] = 35;
    v[LfoSync] = 1;
    v[PitchModSens] = 3;
    v[Transpose] = 24;
    const char* name = "INIT VOICE";
    for (int i = 0; i < kNameLength; ++i)
        v[static_cast<size_t>(Name + i)] = static_cast<std::uint8_t>(name[i]);
    return v;
}

// Clamps every byte to its legal range (files in the wild carry stray high bits).
inline void sanitize(VoiceData& v) noexcept {
    for (int i = 0; i < kVoiceSize; ++i)
        v[static_cast<size_t>(i)] = std::min(static_cast<std::uint8_t>(v[static_cast<size_t>(i)] & 0x7f), maxValue(i));
}

// A voice from a 32-voice bulk dump (128 bytes, bit-packed) to the unpacked 155-byte form.
inline VoiceData unpack(const std::uint8_t* p) noexcept {
    VoiceData v{};
    for (int op = 0; op < 6; ++op) { // packed operators are stored OP6 first, as unpacked ones
        const std::uint8_t* s = p + op * 17;
        std::uint8_t* d = v.data() + op * kOpSize;
        for (int i = 0; i < 11; ++i)
            d[i] = s[i]; // rates, levels, break point, depths
        d[OpLeftCurve] = s[11] & 3;
        d[OpRightCurve] = (s[11] >> 2) & 3;
        d[OpRateScale] = s[12] & 7;
        d[OpDetune] = (s[12] >> 3) & 15;
        d[OpAmpModSens] = s[13] & 3;
        d[OpVelSens] = (s[13] >> 2) & 7;
        d[OpOutputLevel] = s[14];
        d[OpMode] = s[15] & 1;
        d[OpCoarse] = (s[15] >> 1) & 31;
        d[OpFine] = s[16];
    }
    for (int i = 0; i < 8; ++i)
        v[static_cast<size_t>(PitchR1 + i)] = p[102 + i];
    v[Algorithm] = p[110] & 31;
    v[Feedback] = p[111] & 7;
    v[OscSync] = (p[111] >> 3) & 1;
    v[LfoSpeed] = p[112];
    v[LfoDelay] = p[113];
    v[LfoPmd] = p[114];
    v[LfoAmd] = p[115];
    v[LfoSync] = p[116] & 1;
    v[LfoWave] = (p[116] >> 1) & 7;
    v[PitchModSens] = (p[116] >> 4) & 7;
    v[Transpose] = p[117];
    for (int i = 0; i < kNameLength; ++i)
        v[static_cast<size_t>(Name + i)] = p[118 + i];
    sanitize(v);
    return v;
}

// The voice's name: printable ASCII, trailing spaces trimmed (DX7 names are 10 characters).
inline std::string voiceName(const VoiceData& v) {
    std::string s;
    for (int i = 0; i < kNameLength; ++i) {
        auto c = static_cast<char>(v[static_cast<size_t>(Name + i)]);
        if (c == '\\')
            c = 'Y'; // the DX7 shows a yen sign here
        else if (c == '~')
            c = '>';
        s += c >= 32 && c < 127 ? c : ' ';
    }
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    while (!s.empty() && s.front() == ' ')
        s.erase(s.begin());
    return s;
}

// Every voice in a file: 32-voice bulk dumps (F0 43 0n 09 20 00, 4096 bytes, checksum, F7), single-voice
// dumps (F0 43 0n 00 01 1B, 155 bytes), several of either back to back, or a headerless 4096-byte bank.
// Checksums are not enforced: many files in circulation have wrong ones but play fine.
inline std::vector<VoiceData> parseSysex(const std::uint8_t* data, size_t size) {
    std::vector<VoiceData> out;
    size_t i = 0;
    while (i + 6 <= size) {
        if (data[i] != 0xF0 || data[i + 1] != 0x43) {
            ++i;
            continue;
        }
        const std::uint8_t format = data[i + 3];
        const size_t count = static_cast<size_t>(data[i + 4]) << 7 | data[i + 5];
        if (format == 0x09 && count == 4096 && i + 6 + 4096 <= size) {
            for (int v = 0; v < kBankVoices; ++v)
                out.push_back(unpack(data + i + 6 + static_cast<size_t>(v) * kPackedSize));
            i += 6 + 4096;
            continue;
        }
        if (format == 0x00 && count == kVoiceSize && i + 6 + kVoiceSize <= size) {
            VoiceData v{};
            std::copy_n(data + i + 6, kVoiceSize, v.begin());
            sanitize(v);
            out.push_back(v);
            i += 6 + kVoiceSize;
            continue;
        }
        ++i;
    }
    if (out.empty() && (size == 4096 || (size > 4096 && size < 4096 + 16))) { // a bare bank (VMEM without header)
        for (int v = 0; v < kBankVoices; ++v)
            out.push_back(unpack(data + static_cast<size_t>(v) * kPackedSize));
    }
    return out;
}

// A stable 64-bit hash of a voice (FNV-1a), for finding duplicates across collections.
inline std::uint64_t voiceHash(const VoiceData& v) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (auto b : v) {
        h ^= b;
        h *= 0x100000001b3ULL;
    }
    return h;
}

// ---------------------------------------------------------------------------------------------
// Scaling (MSFA dx7note.cc)

// Output level 0..99 to the envelope's level units.
inline int scaleOutLevel(int outlevel) noexcept {
    static constexpr std::array<int, 20> lut = {0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46};
    outlevel = std::clamp(outlevel, 0, 99);
    return outlevel >= 20 ? 28 + outlevel : lut[static_cast<size_t>(outlevel)];
}

inline int scaleCurve(int group, int depth, int curve) noexcept {
    static constexpr std::array<int, 33> expScale = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 14, 16, 19, 23, 27, 33,
                                                     39, 47, 56, 66, 80, 94, 110, 126, 142, 158, 174, 190, 206, 222, 238, 250};
    int scale;
    if (curve == 0 || curve == 3) {
        scale = (group * depth * 329) >> 12;
    } else {
        const int raw = expScale[static_cast<size_t>(std::clamp(group, 0, static_cast<int>(expScale.size()) - 1))];
        scale = (raw * depth * 329) >> 15;
    }
    return curve < 2 ? -scale : scale; // curves: 0 -LIN, 1 -EXP, 2 +EXP, 3 +LIN
}

// Keyboard level scaling. Break point 0 = A-1 (MIDI 21), 39 = C3 (MIDI 60).
inline int scaleLevel(int midinote, int breakPoint, int leftDepth, int rightDepth, int leftCurve, int rightCurve) noexcept {
    const int offset = midinote - breakPoint - 17;
    if (offset >= 0)
        return scaleCurve((offset + 1) / 3, rightDepth, rightCurve);
    return scaleCurve(-(offset - 1) / 3, leftDepth, leftCurve);
}

inline int scaleRate(int midinote, int sensitivity) noexcept {
    const int x = std::clamp(midinote / 3 - 7, 0, 31);
    return (sensitivity * x) >> 3;
}

inline int scaleVelocity(int velocity, int sensitivity) noexcept {
    static constexpr std::array<int, 64> velData = {
        0, 70, 86, 97, 106, 114, 121, 126, 132, 138, 142, 148, 152, 156, 160, 163, 166, 170, 173, 174, 178, 181,
        184, 186, 189, 190, 194, 196, 198, 200, 202, 205, 206, 209, 211, 214, 216, 218, 220, 222, 224, 225, 227,
        229, 230, 232, 233, 235, 237, 238, 240, 241, 242, 243, 244, 246, 246, 248, 249, 250, 251, 252, 253, 254};
    const int v = velData[static_cast<size_t>(std::clamp(velocity, 0, 127) >> 1)] - 239;
    return ((sensitivity * v + 7) >> 3) << 4;
}

// An operator's level offset for a note (output level, keyboard scaling, velocity), in envelope units.
inline int operatorOutLevel(int outputLevel, int midinote, int velocity, int breakPoint, int leftDepth, int rightDepth,
                            int leftCurve, int rightCurve, int velSens) noexcept {
    int ol = scaleOutLevel(outputLevel);
    ol += scaleLevel(midinote, breakPoint, leftDepth, rightDepth, leftCurve, rightCurve);
    ol = std::min(127, ol);
    ol = ol << 5;
    ol += scaleVelocity(velocity, velSens);
    return std::max(0, ol);
}

// Coarse 0..31 and fine 0..99 to a frequency ratio (coarse 0 = 0.5).
inline double ratio(int coarse, int fine) noexcept {
    return (coarse <= 0 ? 0.5 : static_cast<double>(coarse)) * (1.0 + 0.01 * fine);
}
// Fixed mode: 1, 10, 100, 1000 Hz (coarse mod 4) times 10^(fine / 100).
inline double fixedHz(int coarse, int fine) noexcept {
    return std::pow(10.0, static_cast<double>((coarse & 3) * 100 + fine) * 0.01);
}
// Detune (0..14, 7 = centre) in octaves at a frequency: the DX7's detune is a fixed step on its
// logarithmic pitch scale, so it beats at nearly the same rate across the keyboard.
inline double detuneOctaves(int detune, double hz, bool fixed) noexcept {
    if (fixed)
        return detune > 7 ? 13457.0 * (detune - 7) / 16777216.0 : 0.0;
    const double logf = std::log2(std::max(hz, 1.0));
    return 0.0209 * std::exp(-0.396 * logf) / 7.0 * logf * (detune - 7);
}

// ---------------------------------------------------------------------------------------------
// Operator envelope (MSFA env.cc): four rates and levels; key up jumps to stage 4. Rises are exponential
// in level (fast at the bottom), falls linear in dB; both stepped as the DX7's per-64-sample clock.
class Envelope {
public:
    // `retrigger`: the note restarts while still sounding: stage 1 starts from the current level, as on the
    // DX7 itself (MSFA resets to silence here, which clicks on repeated notes).
    void init(const std::array<std::uint8_t, 4>& rates, const std::array<std::uint8_t, 4>& levels, int outlevel,
              int rateScaling, double sampleRate, bool retrigger = false) noexcept {
        rates_ = rates;
        levels_ = levels;
        outlevel_ = outlevel;
        rateScaling_ = rateScaling;
        srScale_ = 44100.0 / (64.0 * sampleRate);
        if (!retrigger)
            level_ = 0.0;
        down_ = true;
        advance(0);
    }

    void keyUp() noexcept {
        if (down_) {
            down_ = false;
            advance(3);
        }
    }

    // One sample: the level (log2 amplitude, Q24 units).
    double process() noexcept {
        if (ix_ < 3 || (ix_ < 4 && !down_)) {
            if (rising_) {
                constexpr double jumpTarget = 1716.0 * 65536.0;
                if (level_ < jumpTarget)
                    level_ = jumpTarget;
                level_ += std::floor((17.0 * 16777216.0 - level_) / 16777216.0) * inc_;
                if (level_ >= target_) {
                    level_ = target_;
                    advance(ix_ + 1);
                }
            } else {
                level_ -= inc_;
                if (level_ <= target_) {
                    level_ = target_;
                    advance(ix_ + 1);
                }
            }
        }
        return level_;
    }

    double level() const noexcept { return level_; }
    int stage() const noexcept { return ix_; }
    bool held() const noexcept { return down_; }

private:
    void advance(int ix) noexcept {
        ix_ = ix;
        if (ix_ >= 4)
            return;
        const int actual = std::max(16, ((scaleOutLevel(levels_[static_cast<size_t>(ix_)]) >> 1) << 6) + outlevel_ - 4256);
        target_ = static_cast<double>(actual) * 65536.0;
        rising_ = target_ > level_;
        const int qrate = std::min(63, ((rates_[static_cast<size_t>(ix_)] * 41) >> 6) + rateScaling_);
        inc_ = static_cast<double>((4 + (qrate & 3)) << (2 + 6 + (qrate >> 2))) * srScale_;
    }

    std::array<std::uint8_t, 4> rates_{99, 99, 99, 99}, levels_{99, 99, 99, 0};
    int outlevel_ = 0, rateScaling_ = 0, ix_ = 4;
    double level_ = 0.0, target_ = 0.0, inc_ = 0.0, srScale_ = 1.0;
    bool rising_ = false, down_ = false;
};

// Gain (1 = one turn of phase deviation) of an envelope level.
inline double levelGain(double level) noexcept { return std::exp2(level * (1.0 / 16777216.0) - 14.0); }

// ---------------------------------------------------------------------------------------------
// Pitch envelope (MSFA pitchenv.cc): level 50 = no change, 0 / 99 = about -4 / +4 octaves.
class PitchEnvelope {
public:
    void init(const std::array<std::uint8_t, 4>& rates, const std::array<std::uint8_t, 4>& levels, double sampleRate,
              bool retrigger = false) noexcept {
        rates_ = rates;
        levels_ = levels;
        unit_ = 16777216.0 / (21.3 * sampleRate);
        if (!retrigger)
            level_ = tab(levels_[3]);
        down_ = true;
        advance(0);
    }

    void keyUp() noexcept {
        if (down_) {
            down_ = false;
            advance(3);
        }
    }

    // One sample: the pitch offset in octaves.
    double process() noexcept {
        if (ix_ < 3 || (ix_ < 4 && !down_)) {
            if (rising_) {
                level_ += inc_;
                if (level_ >= target_) {
                    level_ = target_;
                    advance(ix_ + 1);
                }
            } else {
                level_ -= inc_;
                if (level_ <= target_) {
                    level_ = target_;
                    advance(ix_ + 1);
                }
            }
        }
        return level_ * (1.0 / 16777216.0);
    }

    // Offset of a level 0..99, in Q24 octaves.
    static double tab(int level) noexcept {
        static constexpr std::array<int, 100> t = {
            -128, -116, -104, -95, -85, -76, -68, -61, -56, -52, -49, -46, -43, -41, -39, -37, -35, -33, -32, -31,
            -30, -29, -28, -27, -26, -25, -24, -23, -22, -21, -20, -19, -18, -17, -16, -15, -14, -13, -12, -11,
            -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
            10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
            30, 31, 32, 33, 34, 35, 38, 40, 43, 46, 49, 53, 58, 65, 73, 82, 92, 103, 115, 127};
        return static_cast<double>(t[static_cast<size_t>(std::clamp(level, 0, 99))]) * 524288.0; // << 19
    }

private:
    void advance(int ix) noexcept {
        static constexpr std::array<int, 100> rate = {
            1, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 16, 16, 17,
            18, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 30, 31, 33, 34, 36, 37, 38, 39, 41, 42, 44, 46, 47, 49,
            51, 53, 54, 56, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76, 79, 82, 85, 88, 91, 94, 98, 102, 106, 110, 115,
            120, 125, 130, 135, 141, 147, 153, 159, 165, 171, 178, 185, 193, 202, 211, 232, 243, 254, 255};
        ix_ = ix;
        if (ix_ >= 4)
            return;
        target_ = tab(levels_[static_cast<size_t>(ix_)]);
        rising_ = target_ > level_;
        inc_ = rate[static_cast<size_t>(std::min<int>(rates_[static_cast<size_t>(ix_)], 99))] * unit_;
    }

    std::array<std::uint8_t, 4> rates_{99, 99, 99, 99}, levels_{50, 50, 50, 50};
    int ix_ = 4;
    double level_ = 0.0, target_ = 0.0, inc_ = 0.0, unit_ = 0.0;
    bool rising_ = false, down_ = false;
};

// ---------------------------------------------------------------------------------------------
// LFO (MSFA lfo.cc): six waves, 0.06 .. ~24 Hz, a delay that holds it off then fades it in.
enum class Wave { Triangle = 0, SawDown, SawUp, Square, Sine, SampleHold };

class Lfo {
public:
    void set(int speed, int delay, int wave, bool sync, double sampleRate) noexcept {
        int sr = speed == 0 ? 1 : (165 * std::clamp(speed, 0, 99)) >> 6;
        sr *= sr < 160 ? 11 : (11 + ((sr - 160) >> 4));
        delta_ = 25190424.0 * sr / sampleRate / 4294967296.0; // cycles per sample
        int a = 99 - std::clamp(delay, 0, 99);
        if (a == 99) {
            delayInc_ = delayInc2_ = -1.0; // no delay
        } else {
            a = (16 + (a & 15)) << (1 + (a >> 4));
            delayInc_ = 25190424.0 * a / sampleRate;
            a &= 0xff80;
            a = std::max(0x80, a);
            delayInc2_ = 25190424.0 * a / sampleRate;
        }
        wave_ = static_cast<Wave>(std::clamp(wave, 0, 5));
        sync_ = sync;
        // the DX7 updates modulation once per 64-sample block and ramps across it: smooth steps over ~1.5 ms
        smooth_ = 1.0 - std::exp(-1.0 / (0.0015 * sampleRate));
    }

    // Key down: restart the delay; with key sync also the wave. `freePhase` (0..1) is where a free-running LFO is.
    void keyDown(double freePhase) noexcept {
        phase_ = sync_ ? 0.5 - 1.0 / 4294967296.0 : freePhase - std::floor(freePhase);
        delayState_ = 0.0;
        primed_ = false;
    }

    // One sample: the wave (0..1) and the delay ramp (0..1).
    void process(double& value, double& delay) noexcept {
        phase_ += delta_;
        const bool wrapped = phase_ >= 1.0;
        phase_ -= std::floor(phase_);
        const double p = phase_;
        switch (wave_) {
        case Wave::Triangle: value = p < 0.5 ? 2.0 * p : 2.0 - 2.0 * p; break;
        case Wave::SawDown: { const double x = 1.5 - p; value = x - std::floor(x); break; }
        case Wave::SawUp: { const double x = p + 0.5; value = x - std::floor(x); break; }
        case Wave::Square: value = p < 0.5 ? 1.0 : 0.0; break;
        case Wave::Sine: value = 0.5 + 0.5 * std::sin(6.283185307179586 * p); break;
        case Wave::SampleHold:
            if (wrapped)
                rand_ = (rand_ * 179 + 17) & 0xff;
            value = static_cast<double>((rand_ ^ 0x80) + 1) / 256.0;
            break;
        }
        if (!primed_) {
            out_ = value;
            primed_ = true;
        }
        out_ += (value - out_) * smooth_;
        value = out_;
        delay = nextDelay();
    }

private:
    double nextDelay() noexcept {
        constexpr double top = 4294967295.0, half = 2147483648.0;
        if (delayInc_ < 0.0)
            return 1.0;
        const double d = delayState_ + (delayState_ < half ? delayInc_ : delayInc2_);
        if (d > top)
            return 1.0;
        delayState_ = d;
        return d < half ? 0.0 : (d - half) / half;
    }

    double phase_ = 0.0, delta_ = 0.0, delayState_ = 0.0, delayInc_ = -1.0, delayInc2_ = -1.0;
    double smooth_ = 1.0, out_ = 0.5;
    Wave wave_ = Wave::Triangle;
    bool primed_ = false;
    int rand_ = 0;
    bool sync_ = true;
};

// Pitch / amp modulation sensitivity tables (MSFA dx7note.cc).
inline int pitchModSens(int pms) noexcept {
    static constexpr std::array<int, 8> t = {0, 10, 20, 33, 55, 92, 153, 255};
    return t[static_cast<size_t>(std::clamp(pms, 0, 7))];
}
inline double ampModSens(int ams) noexcept {
    static constexpr std::array<int, 4> t = {0, 4342338, 7171437, 16777216};
    return t[static_cast<size_t>(std::clamp(ams, 0, 3))] / 16777216.0;
}
inline int modDepth(int depth) noexcept { return (std::clamp(depth, 0, 99) * 165) >> 6; }

// The LFO's pitch offset in octaves for a wave value and delay ramp.
inline double lfoPitch(int pmd, int pms, double value, double delay) noexcept {
    return modDepth(pmd) * pitchModSens(pms) * delay * (value - 0.5) * 512.0 / 16777216.0;
}
// An operator's level after amplitude modulation (level in Q24 envelope units).
inline double lfoAmp(double level, int amd, int ams, double value, double delay) noexcept {
    if (ams <= 0)
        return level;
    const double amod = modDepth(amd) * delay * (1.0 - value) * 65536.0;
    const double sens = amod * ampModSens(ams);
    const double pt = std::exp(sens / 262144.0 * 0.07 + 12.2);
    return level - level * pt / 16777216.0;
}

// How long (seconds) an operator envelope takes from key up until it is ~60 dB down or settles (capped).
inline double releaseSeconds(const std::array<std::uint8_t, 4>& rates, const std::array<std::uint8_t, 4>& levels,
                             int outlevel, int rateScaling, double cap = 30.0) noexcept {
    constexpr double sr = 2000.0;
    Envelope e;
    e.init(rates, levels, outlevel, rateScaling, sr);
    for (int i = 0; i < static_cast<int>(sr * 4.0) && e.stage() < 3; ++i) // let the attack and decays run (or sustain)
        e.process();
    e.keyUp();
    const double start = e.level();
    const double floor = start - 10.0 * 16777216.0; // 10 octaves = 60 dB
    int n = 0;
    for (; n < static_cast<int>(sr * cap); ++n) {
        const double l = e.process();
        if (l <= floor || e.stage() >= 4 || l < 1.0e3)
            break;
    }
    return n / sr;
}

// The matrix cell for DX7 feedback 0..7 (see DxVoiceSettings).
inline float feedbackCell(int fb) noexcept { return fb <= 0 ? 0.0f : static_cast<float>(std::exp2(std::min(fb, 7) - 7)); }
inline int feedbackFromCell(float cell) noexcept {
    return cell <= 0.0f ? 0 : std::clamp(static_cast<int>(std::lround(std::log2(cell) + 7.0)), 1, 7);
}

// A whole DX7 voice as FM settings (DX7 mode on, routing from its algorithm, macros at 1).
inline void toFmSettings(const VoiceData& v, FmSettings& f) noexcept {
    auto at = [&v](int i) { return static_cast<int>(v[static_cast<size_t>(i)]); };
    f = FmSettings{};
    f.amount = 1.0f;
    f.feedback = 1.0f;
    const int alg = std::clamp(at(Algorithm), 0, kNumFmAlgorithms - 1);
    applyFmAlgorithm(alg, f.mod, f.out);
    const auto& a = fmAlgorithm(alg);
    f.mod[a.fbTo][a.fbFrom] = feedbackCell(at(Feedback));
    for (int k = 0; k < kNumFmOps; ++k) {
        const int b = opBase(k);
        auto& op = f.ops[static_cast<size_t>(k)];
        op.fixed = at(b + OpMode) != 0;
        op.ratio = static_cast<float>(ratio(at(b + OpCoarse), at(b + OpFine)));
        op.fixedHz = static_cast<float>(fixedHz(at(b + OpCoarse), at(b + OpFine)));
        op.level = 1.0f;
        op.velocity = 0.0f;
        op.keyScale = 0.0f;
        op.detuneCents = 0.0f;
        auto& d = op.dx;
        for (int i = 0; i < 4; ++i) {
            d.rate[static_cast<size_t>(i)] = static_cast<std::uint8_t>(at(b + OpR1 + i));
            d.level[static_cast<size_t>(i)] = static_cast<std::uint8_t>(at(b + OpL1 + i));
        }
        d.outputLevel = static_cast<std::uint8_t>(at(b + OpOutputLevel));
        d.velSens = static_cast<std::uint8_t>(at(b + OpVelSens));
        d.ampModSens = static_cast<std::uint8_t>(at(b + OpAmpModSens));
        d.rateScale = static_cast<std::uint8_t>(at(b + OpRateScale));
        d.breakPoint = static_cast<std::uint8_t>(at(b + OpBreakPoint));
        d.leftDepth = static_cast<std::uint8_t>(at(b + OpLeftDepth));
        d.rightDepth = static_cast<std::uint8_t>(at(b + OpRightDepth));
        d.leftCurve = static_cast<std::uint8_t>(at(b + OpLeftCurve));
        d.rightCurve = static_cast<std::uint8_t>(at(b + OpRightCurve));
        d.detune = static_cast<std::int8_t>(at(b + OpDetune) - 7);
    }
    auto& x = f.dx;
    x.on = true;
    for (int i = 0; i < 4; ++i) {
        x.pitchRate[static_cast<size_t>(i)] = static_cast<std::uint8_t>(at(PitchR1 + i));
        x.pitchLevel[static_cast<size_t>(i)] = static_cast<std::uint8_t>(at(PitchL1 + i));
    }
    x.lfoSpeed = static_cast<std::uint8_t>(at(LfoSpeed));
    x.lfoDelay = static_cast<std::uint8_t>(at(LfoDelay));
    x.lfoPmd = static_cast<std::uint8_t>(at(LfoPmd));
    x.lfoAmd = static_cast<std::uint8_t>(at(LfoAmd));
    x.lfoWave = static_cast<std::uint8_t>(at(LfoWave));
    x.pitchModSens = static_cast<std::uint8_t>(at(PitchModSens));
    x.lfoSync = at(LfoSync) != 0;
    x.oscSync = at(OscSync) != 0;
    x.transpose = static_cast<std::int8_t>(at(Transpose) - 24);
}

} // namespace moder::dx7
