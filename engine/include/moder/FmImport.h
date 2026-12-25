#pragma once

// FM chip patch import: patch files of the 4-op and 2-op FM sound chips, read natively (moder::fmimport::ChipPatch,
// played by voice mode's chip models, see FmChip.h), plus a 6-op classic approximation of each (dx7::VoiceData) for
// the library's preview / dedup and for switching the voice to the classic model.
//
// Formats (all load-only):
//   .opm  text banks for the 4-op arcade chip ("@:n name", LFO:, CH:, M1: C1: M2: C2: lines; many patches per file)
//   .tfi  one 4-op console patch, 42 bytes (algorithm, feedback, 4 x 10 operator bytes)
//   .vgi  one 4-op console patch, 47 bytes (as .tfi plus an LFO sensitivity byte and an 11th operator byte)
//   .sbi  one 2-op PC patch, 52 bytes ("SBI\x1a", a 32-byte name, the chip's 11 register bytes)
//   .y12  one 4-op console register dump, 128 bytes (4 x 16 operator bytes, algorithm, feedback, a name at 80)
//   .dmp  one tracker FM instrument (versions 9 .. 11; console, or the arcade chip when its system byte says so)
//   .op2  a bank of 175 2-op PC instruments with names
//   .vgm / .vgz  register logs: every distinct patch keyed on by the console, arcade or PC chip
//
// Engine operators: chip operator 1 (M1, the one with feedback) is engine operator 6, then 5, 4, 3, so every
// modulation runs from a higher operator to a lower one (heard on the same sample).

#include "moder/Dx7.h"
#include "moder/Fm.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace moder::fmimport {

// Algorithms: 4-op chips 0..7 (algorithm 0 = M1 > C1 > M2 > C2); the PC chip 0 = 2-op FM, 1 = 2-op AM (both heard),
// 2..5 = 4-op FM-FM, AM-FM, FM-AM, AM-AM.
struct ChipPatch {
    FmChipModel model = FmChipModel::Arcade4;
    int algorithm = 7, feedback = 0;
    FmChipVoice voice;
    std::array<FmOperator::Chip, 4> ops{}; // chip order: M1, C1, M2, C2 (PC: op 1..4)
    std::string name;

    int numOps() const noexcept { return model == FmChipModel::Pc && algorithm < 2 ? 2 : 4; }
};

// Engine operator (0..5) of chip operator i (0..3).
constexpr int engineOp(int i) noexcept { return 5 - i; }

namespace detail {

// Classic algorithm (0-based) that contains each 4-op algorithm, given engine ops 6, 5, 4, 3 = M1, C1, M2, C2
// (algorithm 2 needs M1 = 4, C1 = 6, M2 = 5 in the classic layout: only used for the classic approximation).
struct AlgMap {
    int classic;
    std::array<int, 4> op; // classic operator (1-based) of M1, C1, M2, C2
};
inline const AlgMap& algMap(int a) noexcept {
    static constexpr std::array<AlgMap, 8> table = {{
        {0, {6, 5, 4, 3}},  // M1>C1>M2>C2            = 1:  6>5>4>3, fb 6
        {13, {6, 5, 4, 3}}, // (M1+C1)>M2>C2          = 14: 6,5>4>3, fb 6
        {7, {4, 6, 5, 3}},  // (M1 + C1>M2)>C2        = 8:  4,(6>5)>3, fb 4
        {6, {6, 5, 4, 3}},  // (M1>C1 + M2)>C2        = 7:  (6>5),4>3, fb 6
        {4, {6, 5, 4, 3}},  // M1>C1, M2>C2           = 5:  6>5, 4>3, fb 6
        {21, {6, 5, 4, 3}}, // M1>(C1, M2, C2)        = 22: 6>3,4,5, fb 6
        {30, {6, 5, 4, 3}}, // M1>C1, M2, C2          = 31: 6>5, 4, 3, fb 6
        {31, {6, 5, 4, 3}}, // all four               = 32, fb 6
    }};
    return table[static_cast<size_t>(std::clamp(a, 0, 7))];
}

inline std::uint8_t level99(int v) noexcept { return static_cast<std::uint8_t>(std::clamp(v, 0, 99)); }

// An effective chip rate (0..63, every 4 steps twice as fast) as a classic rate 0..99 (whose internal rate is
// rate * 41 / 64 on the same doubling scale), and back. Chip rate 0 means "never".
inline std::uint8_t classicRate(int effective) noexcept {
    if (effective <= 0)
        return 0;
    return static_cast<std::uint8_t>(std::clamp((std::min(effective, 63) * 64 + 40) / 41, 1, 99));
}
inline int effectiveRate(int classic) noexcept { return classic <= 0 ? 0 : std::clamp(classic * 41 / 64, 1, 63); }

} // namespace detail

// The routing as moder's matrix: mod[to][from], out; feedback as the classic feedback cell on M1 (cell 1 = feedback 7).
inline void routing(const ChipPatch& p, FmMatrix& mod, std::array<float, kNumFmOps>& out) noexcept {
    for (auto& r : mod)
        r.fill(0.0f);
    out.fill(0.0f);
    const auto e = [](int chipOp) { return static_cast<size_t>(engineOp(chipOp)); };
    auto edge = [&](int from, int to) { mod[e(to)][e(from)] = 1.0f; };
    auto hear = [&](int i) { out[e(i)] = 1.0f; };
    if (p.model == FmChipModel::Pc) {
        switch (std::clamp(p.algorithm, 0, 5)) {
        case 0: edge(0, 1); hear(1); break;                                     // FM
        case 1: hear(0); hear(1); break;                                        // AM
        case 2: edge(0, 1); edge(1, 2); edge(2, 3); hear(3); break;             // FM-FM
        case 3: hear(0); edge(1, 2); edge(2, 3); hear(3); break;                // AM-FM
        case 4: edge(0, 1); hear(1); edge(2, 3); hear(3); break;                // FM-AM
        default: hear(0); edge(1, 2); hear(2); hear(3); break;                  // AM-AM
        }
    } else {
        // M1 = 0, C1 = 1, M2 = 2, C2 = 3
        switch (std::clamp(p.algorithm, 0, 7)) {
        case 0: edge(0, 1); edge(1, 2); edge(2, 3); hear(3); break;
        case 1: edge(0, 2); edge(1, 2); edge(2, 3); hear(3); break;
        case 2: edge(0, 3); edge(1, 2); edge(2, 3); hear(3); break;
        case 3: edge(0, 1); edge(1, 3); edge(2, 3); hear(3); break;
        case 4: edge(0, 1); hear(1); edge(2, 3); hear(3); break;
        case 5: edge(0, 1); edge(0, 2); edge(0, 3); hear(1); hear(2); hear(3); break;
        case 6: edge(0, 1); hear(1); hear(2); hear(3); break;
        default: hear(0); hear(1); hear(2); hear(3); break;
        }
    }
    mod[e(0)][e(0)] = dx7::feedbackCell(p.feedback);
}

// ---------------------------------------------------------------------------------------------
// Classic (6-op) approximation and back

// The patch as a classic voice: same shape envelopes on the classic rate / level scales, total level onto output
// level (both ~0.75 dB per step), the routing onto a classic algorithm that contains it.
inline dx7::VoiceData toClassic(const ChipPatch& p) noexcept {
    using namespace dx7;
    VoiceData v = initVoice();
    const bool pc = p.model == FmChipModel::Pc;
    // (operators stay on engine ops 6, 5, 4, 3 as in routing(), which a loaded chip voice plays in either model;
    // the algorithm byte is the nearest classic shape, for the preview)
    int classic;
    const std::array<int, 4> opOf{6, 5, 4, 3};
    if (pc) {
        static constexpr std::array<int, 6> algs = {30, 31, 0, 27, 4, 31}; // (AM-FM / AM-AM: nearest classic shapes)
        classic = algs[static_cast<size_t>(std::clamp(p.algorithm, 0, 5))];
    } else {
        classic = detail::algMap(p.algorithm).classic;
    }
    for (int op = 0; op < 6; ++op)
        v[static_cast<size_t>(opBase(op) + OpOutputLevel)] = 0; // operators the patch doesn't use stay silent
    for (int i = 0; i < p.numOps(); ++i) {
        const auto& o = p.ops[static_cast<size_t>(i)];
        auto* d = v.data() + opBase(opOf[static_cast<size_t>(i)] - 1);
        const int ks = std::clamp(static_cast<int>(o.ks), 0, 3);
        const int mult = pc ? 4 : 2;
        const std::uint8_t sustain = detail::level99(99 - 4 * std::clamp(static_cast<int>(o.sl), 0, 15));
        const int ar = pc ? (o.ar & 15) : (o.ar & 31);
        d[OpR1] = (pc ? ar >= 15 : ar >= 31) ? 99 : detail::classicRate(ar * mult);
        d[OpL1] = 99;
        d[OpR2] = o.sl == 0 ? 99 : detail::classicRate((pc ? (o.d1r & 15) : (o.d1r & 31)) * mult);
        d[OpL2] = sustain;
        const int d2 = pc ? (o.sustain ? 0 : (o.rr & 15) * 4) : (o.d2r & 31) * 2;
        d[OpR3] = detail::classicRate(d2);
        d[OpL3] = d2 > 0 ? 0 : sustain;
        d[OpR4] = detail::classicRate(4 * std::clamp(static_cast<int>(o.rr), 0, 15) + 2);
        d[OpL4] = 0;
        d[OpRateScale] = static_cast<std::uint8_t>(pc ? (o.ks ? 6 : 0) : ks * 2);
        d[OpOutputLevel] = detail::level99(99 - std::clamp(static_cast<int>(o.tl), 0, 127));
        d[OpVelSens] = 0;
        d[OpAmpModSens] = static_cast<std::uint8_t>(o.am ? (pc ? 2 : std::clamp(static_cast<int>(p.voice.ams), 0, 3)) : 0);
        d[OpMode] = 0;
        const int mul = std::clamp(static_cast<int>(o.mul), 0, 15);
        d[OpCoarse] = static_cast<std::uint8_t>(mul); // coarse 0 = 0.5, as MUL 0
        static constexpr std::array<std::uint8_t, 4> dt2Fine = {0, 41, 57, 73};
        d[OpFine] = p.model == FmChipModel::Arcade4 ? dt2Fine[static_cast<size_t>(std::clamp(static_cast<int>(o.dt2), 0, 3))] : 0;
        d[OpDetune] = static_cast<std::uint8_t>(7 + std::clamp(static_cast<int>(o.dt1), -3, 3) * 2);
    }
    v[Algorithm] = static_cast<std::uint8_t>(classic);
    v[Feedback] = static_cast<std::uint8_t>(std::clamp(p.feedback, 0, 7));
    v[OscSync] = 1; // the chips restart their phases on key-on
    const auto& lv = p.voice;
    if (p.model == FmChipModel::Arcade4) {
        v[LfoSpeed] = detail::level99((lv.lfoFreq * 99 + 127) / 255);
        v[LfoPmd] = detail::level99((std::clamp(static_cast<int>(lv.pmd), 0, 127) * 99 + 63) / 127);
        v[LfoAmd] = detail::level99((std::clamp(static_cast<int>(lv.amd), 0, 127) * 99 + 63) / 127);
        static constexpr std::array<std::uint8_t, 4> waves = {2, 3, 0, 5}; // saw up, square, triangle, sample & hold
        v[LfoWave] = waves[static_cast<size_t>(lv.lfoWave & 3)];
    } else {
        v[LfoSpeed] = static_cast<std::uint8_t>(lv.lfoOn ? 30 + (lv.lfoFreq & 7) * 8 : 0);
        v[LfoPmd] = lv.pms > 0 ? 60 : 0;
        v[LfoAmd] = lv.ams > 0 ? 60 : 0;
        v[LfoWave] = 0;
    }
    v[LfoDelay] = 0;
    v[LfoSync] = 0; // the chip LFO runs freely
    v[PitchModSens] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(lv.pms), 0, 7));
    for (int i = 0; i < kNameLength; ++i) {
        const char c = i < static_cast<int>(p.name.size()) ? p.name[static_cast<size_t>(i)] : ' ';
        v[static_cast<size_t>(Name + i)] = static_cast<std::uint8_t>(c >= 32 && c < 127 ? c : ' ');
    }
    sanitize(v);
    return v;
}

// A classic operator as chip registers for `model` (to play a classic voice on a chip model).
inline FmOperator::Chip chipFromClassic(const FmOperator::Dx& d, int coarse, FmChipModel model) noexcept {
    FmOperator::Chip c;
    const bool pc = model == FmChipModel::Pc;
    const int div = pc ? 4 : 2, top = pc ? 15 : 31;
    auto rate = [&](int classic) { return std::clamp((detail::effectiveRate(classic) + div - 1) / div, 0, top); };
    c.ar = static_cast<std::uint8_t>(d.rate[0] >= 99 ? top : rate(d.rate[0]));
    c.d1r = static_cast<std::uint8_t>(rate(d.rate[1]));
    c.sl = static_cast<std::uint8_t>(std::clamp((99 - std::min<int>(d.level[1], 99)) / 4, 0, 15));
    const bool decays = d.level[2] + 2 < d.level[1];
    c.d2r = static_cast<std::uint8_t>(decays && !pc ? rate(d.rate[2]) : 0);
    c.sustain = !decays;
    c.rr = static_cast<std::uint8_t>(std::clamp((detail::effectiveRate(d.rate[3]) - 2 + 3) / 4, 0, 15));
    c.tl = static_cast<std::uint8_t>(std::clamp(99 - static_cast<int>(d.outputLevel), 0, pc ? 63 : 127));
    c.ks = static_cast<std::uint8_t>(pc ? (d.rateScale >= 4 ? 1 : 0) : std::clamp(d.rateScale / 2, 0, 3));
    c.mul = static_cast<std::uint8_t>(std::clamp(coarse, 0, 15));
    c.dt1 = static_cast<std::int8_t>(pc ? 0 : std::clamp((d.detune + (d.detune >= 0 ? 1 : -1)) / 2, -3, 3));
    c.am = d.ampModSens > 0;
    return c;
}

// A chip operator moved to another chip model (the PC chip's rates are 0..15 on twice the step; levels the same).
inline FmOperator::Chip convertChip(FmOperator::Chip c, FmChipModel from, FmChipModel to) noexcept {
    const bool a = from == FmChipModel::Pc, b = to == FmChipModel::Pc;
    if (a && !b) {
        c.ar = static_cast<std::uint8_t>(std::min(31, (c.ar & 15) >= 15 ? 31 : (c.ar & 15) * 2));
        c.d1r = static_cast<std::uint8_t>(std::min(31, (c.d1r & 15) * 2));
        c.d2r = static_cast<std::uint8_t>(c.sustain ? 0 : std::min(31, (c.rr & 15) * 2));
        c.ks = static_cast<std::uint8_t>(c.ks ? 3 : 1);
    } else if (!a && b) {
        c.ar = static_cast<std::uint8_t>((c.ar & 31) >= 31 ? 15 : (c.ar & 31) / 2);
        c.d1r = static_cast<std::uint8_t>((c.d1r & 31) / 2);
        c.sustain = c.d2r == 0;
        c.tl = static_cast<std::uint8_t>(std::min<int>(c.tl, 63));
        c.ks = static_cast<std::uint8_t>(c.ks >= 2 ? 1 : 0);
    }
    if (to != FmChipModel::Console4)
        c.ssg = 0;
    return c;
}

// ---------------------------------------------------------------------------------------------
// .opm text banks

inline std::vector<ChipPatch> parseOpm(const std::string& text) {
    std::vector<ChipPatch> out;
    std::istringstream in(text);
    std::string line;
    ChipPatch* cur = nullptr;
    auto numbers = [](const std::string& s, size_t from) {
        std::vector<int> v;
        std::istringstream ns(s.substr(from));
        int x;
        while (ns >> x)
            v.push_back(x);
        return v;
    };
    while (std::getline(in, line)) {
        if (const auto c = line.find("//"); c != std::string::npos)
            line.erase(c);
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
            line.pop_back();
        size_t s = 0;
        while (s < line.size() && std::isspace(static_cast<unsigned char>(line[s])))
            ++s;
        line.erase(0, s);
        if (line.empty())
            continue;
        if (line.rfind("@:", 0) == 0) {
            out.emplace_back();
            cur = &out.back();
            cur->model = FmChipModel::Arcade4;
            size_t i = 2;
            while (i < line.size() && std::isdigit(static_cast<unsigned char>(line[i])))
                ++i;
            while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
                ++i;
            cur->name = line.substr(i);
            if (cur->name.empty())
                cur->name = "PATCH " + line.substr(2, i - 2);
            continue;
        }
        if (cur == nullptr)
            continue;
        const auto colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        std::string key = line.substr(0, colon);
        for (auto& ch : key)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        const auto n = numbers(line, colon + 1);
        auto u8 = [](int v, int hi) { return static_cast<std::uint8_t>(std::clamp(v, 0, hi)); };
        if (key == "LFO" && n.size() >= 4) {
            cur->voice.lfoFreq = u8(n[0], 255);
            cur->voice.amd = u8(n[1], 127);
            cur->voice.pmd = u8(n[2], 127);
            cur->voice.lfoWave = u8(n[3], 3);
        } else if (key == "CH" && n.size() >= 5) { // PAN FL CON AMS PMS [SLOT NE]
            cur->feedback = std::clamp(n[1], 0, 7);
            cur->algorithm = std::clamp(n[2], 0, 7);
            cur->voice.ams = u8(n[3], 3);
            cur->voice.pms = u8(n[4], 7);
        } else if ((key == "M1" || key == "C1" || key == "M2" || key == "C2") && n.size() >= 10) {
            const int idx = key == "M1" ? 0 : key == "C1" ? 1 : key == "M2" ? 2 : 3;
            auto& o = cur->ops[static_cast<size_t>(idx)];
            o.ar = u8(n[0], 31);
            o.d1r = u8(n[1], 31);
            o.d2r = u8(n[2], 31);
            o.rr = u8(n[3], 15);
            o.sl = u8(n[4], 15);
            o.tl = u8(n[5], 127);
            o.ks = u8(n[6], 3);
            o.mul = u8(n[7], 15);
            const int dt1 = n[8] & 7; // register form: 0..3 up, 4..7 down
            o.dt1 = static_cast<std::int8_t>(dt1 < 4 ? dt1 : -(dt1 - 4));
            o.dt2 = u8(n[9], 3);
            o.am = n.size() >= 11 && n[10] != 0;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// .tfi / .vgi (4-op console; operators in logical order, detune 0..6 with 3 = centre) and .sbi (2-op PC)

inline bool parseTfi(const std::uint8_t* d, size_t size, ChipPatch& p) {
    if (size != 42)
        return false;
    p.model = FmChipModel::Console4;
    p.algorithm = d[0] & 7;
    p.feedback = d[1] & 7;
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t* o = d + 2 + i * 10;
        auto& op = p.ops[static_cast<size_t>(i)];
        op.mul = o[0] & 15;
        op.dt1 = static_cast<std::int8_t>(std::clamp(static_cast<int>(o[1]), 0, 6) - 3);
        op.tl = o[2] & 127;
        op.ks = o[3] & 3;
        op.ar = o[4] & 31;
        op.d1r = o[5] & 31;
        op.d2r = o[6] & 31;
        op.rr = o[7] & 15;
        op.sl = o[8] & 15;
        op.ssg = o[9] & 15;
    }
    return true;
}

inline bool parseVgi(const std::uint8_t* d, size_t size, ChipPatch& p) {
    if (size != 47)
        return false;
    p.model = FmChipModel::Console4;
    p.algorithm = d[0] & 7;
    p.feedback = d[1] & 7;
    p.voice.pms = d[2] & 7;                                    // FMS
    p.voice.ams = static_cast<std::uint8_t>((d[2] >> 4) & 3); // AMS
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t* o = d + 3 + i * 11;
        auto& op = p.ops[static_cast<size_t>(i)];
        op.mul = o[0] & 15;
        op.dt1 = static_cast<std::int8_t>(std::clamp(static_cast<int>(o[1]), 0, 6) - 3);
        op.tl = o[2] & 127;
        op.ks = o[3] & 3;
        op.ar = o[4] & 31;
        op.d1r = o[5] & 31;
        op.am = (o[5] & 0x80) != 0;
        op.d2r = o[6] & 31;
        op.rr = o[7] & 15;
        op.sl = o[8] & 15;
        op.ssg = o[9] & 15;
    }
    return true;
}

// The PC chip's operator registers: 0x20 (AM VIB EGT KSR MUL), 0x40 (KSL TL), 0x60 (AR DR), 0x80 (SL RR), 0xE0 (wave).
inline FmOperator::Chip pcOperator(std::uint8_t r20, std::uint8_t r40, std::uint8_t r60, std::uint8_t r80, std::uint8_t rE0) noexcept {
    FmOperator::Chip o;
    o.am = (r20 & 0x80) != 0;
    o.vib = (r20 & 0x40) != 0;
    o.sustain = (r20 & 0x20) != 0;
    o.ks = (r20 & 0x10) ? 1 : 0;
    o.mul = r20 & 15;
    static constexpr std::array<std::uint8_t, 4> ksl = {0, 2, 1, 3}; // register bits -> 0, 1.5, 3, 6 dB / octave index
    o.ksl = ksl[(r40 >> 6) & 3];
    o.tl = r40 & 63;
    o.ar = (r60 >> 4) & 15;
    o.d1r = r60 & 15;
    o.sl = (r80 >> 4) & 15;
    o.rr = r80 & 15;
    o.wave = rE0 & 7;
    return o;
}

inline bool parseSbi(const std::uint8_t* d, size_t size, ChipPatch& p) {
    if (size < 47 || std::memcmp(d, "SBI\x1a", 4) != 0)
        return false;
    p.model = FmChipModel::Pc;
    std::string name(reinterpret_cast<const char*>(d + 4), 32);
    name = name.substr(0, name.find('\0'));
    if (!name.empty())
        p.name = name;
    const std::uint8_t* r = d + 36;
    p.ops[0] = pcOperator(r[0], r[2], r[4], r[6], r[8]);
    p.ops[1] = pcOperator(r[1], r[3], r[5], r[7], r[9]);
    p.feedback = (r[10] >> 1) & 7;
    p.algorithm = r[10] & 1; // 0 = FM, 1 = AM
    return true;
}

// Fixed-size byte form (cache files): header 16 bytes, 4 x 16 operator bytes, 32 name bytes.
constexpr int kPackedSize = 16 + 4 * 16 + 32;
using Packed = std::array<std::uint8_t, kPackedSize>;
inline Packed pack(const ChipPatch& p) noexcept;

// ---------------------------------------------------------------------------------------------
// .y12 (a 4-op console register dump, 128 bytes) and .dmp (tracker instrument, FM mode)

namespace detail {
// A console / arcade operator from its register bytes (register order fields, DT1 in register form 0..7).
inline FmOperator::Chip consoleOperator(std::uint8_t r30, std::uint8_t r40, std::uint8_t r50, std::uint8_t r60, std::uint8_t r70,
                                        std::uint8_t r80, std::uint8_t r90) noexcept {
    FmOperator::Chip o;
    const int dt = (r30 >> 4) & 7;
    o.dt1 = static_cast<std::int8_t>(dt < 4 ? dt : -(dt - 4));
    o.mul = r30 & 15;
    o.tl = r40 & 127;
    o.ks = (r50 >> 6) & 3;
    o.ar = r50 & 31;
    o.am = (r60 & 0x80) != 0;
    o.d1r = r60 & 31;
    o.d2r = r70 & 31;
    o.sl = (r80 >> 4) & 15;
    o.rr = r80 & 15;
    o.ssg = r90 & 15;
    return o;
}
} // namespace detail

inline bool parseY12(const std::uint8_t* d, size_t size, ChipPatch& p) {
    if (size != 128)
        return false;
    p.model = FmChipModel::Console4;
    for (int i = 0; i < 4; ++i) { // operators 1..4, 16 bytes each: the 0x30 .. 0x90 registers
        const std::uint8_t* o = d + i * 16;
        p.ops[static_cast<size_t>(i)] = detail::consoleOperator(o[0], o[1], o[2], o[3], o[4], o[5], o[6]);
    }
    p.algorithm = d[64] & 7;
    p.feedback = d[65] & 7;
    std::string name(reinterpret_cast<const char*>(d + 80), 16);
    name = name.substr(0, name.find('\0'));
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    if (!name.empty())
        p.name = name;
    return true;
}

inline bool parseDmp(const std::uint8_t* d, size_t size, ChipPatch& p) {
    if (size < 3)
        return false;
    const int version = d[0];
    size_t i = 1;
    int system = 2; // console
    if (version >= 11) {
        system = d[1];
        i = 2;
    }
    if (version < 9 || i >= size || d[i] != 1) // FM instruments only
        return false;
    ++i;
    if (i + 4 + 4 * 11 > size)
        return false;
    p.model = system == 8 ? FmChipModel::Arcade4 : FmChipModel::Console4;
    p.voice.pms = d[i] & 7;       // FMS
    p.feedback = d[i + 1] & 7;
    p.algorithm = d[i + 2] & 7;
    p.voice.ams = d[i + 3] & 3;   // AMS
    i += 4;
    for (int k = 0; k < 4; ++k, i += 11) { // MULT TL AR DR SL RR AM RS DT D2R SSG
        auto& o = p.ops[static_cast<size_t>(k)];
        o.mul = d[i] & 15;
        o.tl = d[i + 1] & 127;
        o.ar = d[i + 2] & 31;
        o.d1r = d[i + 3] & 31;
        o.sl = d[i + 4] & 15;
        o.rr = d[i + 5] & 15;
        o.am = d[i + 6] != 0;
        o.ks = d[i + 7] & 3;
        o.dt1 = static_cast<std::int8_t>(std::clamp(static_cast<int>(d[i + 8] & 7), 0, 6) - 3);
        o.d2r = d[i + 9] & 31;
        o.ssg = d[i + 10] & 15;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// .op2 banks (2-op PC chip: "#OPL_II#", 175 instruments of 36 bytes, then 175 names of 32 bytes)

inline std::vector<ChipPatch> parseOp2(const std::uint8_t* d, size_t size) {
    std::vector<ChipPatch> out;
    constexpr int kCount = 175, kInst = 36, kName = 32;
    if (size < 8 + static_cast<size_t>(kCount * kInst) || std::memcmp(d, "#OPL_II#", 8) != 0)
        return out;
    const bool names = size >= 8 + static_cast<size_t>(kCount * (kInst + kName));
    for (int n = 0; n < kCount; ++n) {
        const std::uint8_t* in = d + 8 + n * kInst;
        const std::uint8_t* v = in + 4; // flags (2), fine tune, fixed note, then the first voice (16 bytes)
        // mod: char, attack, sustain, wave, scale, level; feedback; car: char, attack, sustain, wave, scale, level
        ChipPatch p;
        p.model = FmChipModel::Pc;
        p.ops[0] = pcOperator(v[0], static_cast<std::uint8_t>(v[4] | v[5]), v[1], v[2], v[3]);
        p.ops[1] = pcOperator(v[7], static_cast<std::uint8_t>(v[11] | v[12]), v[8], v[9], v[10]);
        p.feedback = (v[6] >> 1) & 7;
        p.algorithm = v[6] & 1;
        if (names) {
            std::string name(reinterpret_cast<const char*>(d + 8 + kCount * kInst + n * kName), kName);
            p.name = name.substr(0, name.find('\0'));
        }
        if (p.name.empty())
            p.name = "OPL " + std::to_string(n + 1);
        out.push_back(p);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// VGM register logs: every distinct patch keyed on (console 4-op chip, arcade 4-op chip, PC chip 2-op)

inline std::vector<ChipPatch> parseVgm(const std::uint8_t* d, size_t size, const std::string& name) {
    std::vector<ChipPatch> out;
    if (size < 0x40 || std::memcmp(d, "Vgm ", 4) != 0)
        return out;
    auto u32 = [&](size_t at) {
        if (at + 4 > size)
            return 0u;
        return static_cast<std::uint32_t>(d[at]) | static_cast<std::uint32_t>(d[at + 1]) << 8 | static_cast<std::uint32_t>(d[at + 2]) << 16
               | static_cast<std::uint32_t>(d[at + 3]) << 24;
    };
    const std::uint32_t version = u32(0x08);
    size_t pos = 0x40;
    if (version >= 0x150 && u32(0x34) != 0)
        pos = 0x34 + u32(0x34);
    std::array<std::array<std::uint8_t, 256>, 2> opn{};      // console chip: ports 0 / 1
    std::array<std::uint8_t, 256> opm{};                       // arcade chip
    std::array<std::array<std::uint8_t, 256>, 2> opl{};       // PC chip: banks 0 / 1
    std::vector<Packed> seen;
    std::uint8_t opmAmd = 0, opmPmd = 0;
    auto keep = [&](ChipPatch p) {
        // drivers set the carriers' total level for note volume: the loudest carrier goes to 0, so volumes fold together
        FmMatrix mod{};
        std::array<float, kNumFmOps> heard{};
        routing(p, mod, heard);
        int lowest = 127;
        for (int i = 0; i < p.numOps(); ++i)
            if (heard[static_cast<size_t>(engineOp(i))] > 0.0f)
                lowest = std::min(lowest, static_cast<int>(p.ops[static_cast<size_t>(i)].tl));
        for (int i = 0; i < p.numOps(); ++i)
            if (heard[static_cast<size_t>(engineOp(i))] > 0.0f)
                p.ops[static_cast<size_t>(i)].tl = static_cast<std::uint8_t>(p.ops[static_cast<size_t>(i)].tl - lowest);
        p.name = name + " " + std::to_string(out.size() + 1);
        auto k = pack(p);
        std::fill(k.begin() + 80, k.end(), 0); // (names don't count)
        if (std::find(seen.begin(), seen.end(), k) != seen.end())
            return;
        seen.push_back(k);
        out.push_back(std::move(p));
    };
    auto opnPatch = [&](int ch) {
        const auto& r = opn[static_cast<size_t>(ch / 3)];
        const int c = ch % 3;
        ChipPatch p;
        p.model = FmChipModel::Console4;
        static constexpr std::array<int, 4> slotOf = {0, 8, 4, 12}; // M1, C1, M2, C2 at register offsets 0, 8, 4, 12
        for (int i = 0; i < 4; ++i) {
            const int s = c + slotOf[static_cast<size_t>(i)];
            p.ops[static_cast<size_t>(i)] = detail::consoleOperator(r[static_cast<size_t>(0x30 + s)], r[static_cast<size_t>(0x40 + s)],
                                                                    r[static_cast<size_t>(0x50 + s)], r[static_cast<size_t>(0x60 + s)],
                                                                    r[static_cast<size_t>(0x70 + s)], r[static_cast<size_t>(0x80 + s)],
                                                                    r[static_cast<size_t>(0x90 + s)]);
        }
        p.algorithm = r[static_cast<size_t>(0xB0 + c)] & 7;
        p.feedback = (r[static_cast<size_t>(0xB0 + c)] >> 3) & 7;
        p.voice.pms = r[static_cast<size_t>(0xB4 + c)] & 7;
        p.voice.ams = static_cast<std::uint8_t>((r[static_cast<size_t>(0xB4 + c)] >> 4) & 3);
        p.voice.lfoOn = (opn[0][0x22] & 8) != 0;
        p.voice.lfoFreq = opn[0][0x22] & 7;
        keep(p);
    };
    auto opmPatch = [&](int ch) {
        ChipPatch p;
        p.model = FmChipModel::Arcade4;
        static constexpr std::array<int, 4> slotOf = {0, 16, 8, 24}; // M1, C1, M2, C2
        for (int i = 0; i < 4; ++i) {
            const auto s = static_cast<size_t>(ch + slotOf[static_cast<size_t>(i)]);
            auto& o = p.ops[static_cast<size_t>(i)];
            const int dt = (opm[0x40 + s] >> 4) & 7;
            o.dt1 = static_cast<std::int8_t>(dt < 4 ? dt : -(dt - 4));
            o.mul = opm[0x40 + s] & 15;
            o.tl = opm[0x60 + s] & 127;
            o.ks = (opm[0x80 + s] >> 6) & 3;
            o.ar = opm[0x80 + s] & 31;
            o.am = (opm[0xA0 + s] & 0x80) != 0;
            o.d1r = opm[0xA0 + s] & 31;
            o.dt2 = (opm[0xC0 + s] >> 6) & 3;
            o.d2r = opm[0xC0 + s] & 31;
            o.sl = (opm[0xE0 + s] >> 4) & 15;
            o.rr = opm[0xE0 + s] & 15;
        }
        p.algorithm = opm[static_cast<size_t>(0x20 + ch)] & 7;
        p.feedback = (opm[static_cast<size_t>(0x20 + ch)] >> 3) & 7;
        p.voice.pms = (opm[static_cast<size_t>(0x38 + ch)] >> 4) & 7;
        p.voice.ams = opm[static_cast<size_t>(0x38 + ch)] & 3;
        p.voice.lfoFreq = opm[0x18];
        p.voice.lfoWave = opm[0x1B] & 3;
        p.voice.amd = opmAmd;
        p.voice.pmd = opmPmd;
        keep(p);
    };
    auto oplPatch = [&](int bank, int ch) {
        const auto& r = opl[static_cast<size_t>(bank)];
        static constexpr std::array<int, 9> modSlot = {0, 1, 2, 8, 9, 10, 16, 17, 18};
        const int m = modSlot[static_cast<size_t>(ch)], c = m + 3;
        ChipPatch p;
        p.model = FmChipModel::Pc;
        auto op = [&](int s) {
            const auto u = static_cast<size_t>(s);
            return pcOperator(r[0x20 + u], r[0x40 + u], r[0x60 + u], r[0x80 + u], r[0xE0 + u]);
        };
        p.ops[0] = op(m);
        p.ops[1] = op(c);
        p.feedback = (r[static_cast<size_t>(0xC0 + ch)] >> 1) & 7;
        p.algorithm = r[static_cast<size_t>(0xC0 + ch)] & 1;
        p.voice.deepAm = (opl[0][0xBD] & 0x80) != 0;
        p.voice.deepVib = (opl[0][0xBD] & 0x40) != 0;
        keep(p);
    };
    constexpr size_t kMaxPatches = 512;
    while (pos < size && out.size() < kMaxPatches) {
        const std::uint8_t cmd = d[pos];
        if (cmd == 0x66)
            break;
        auto arg = [&](size_t k) { return pos + k < size ? d[pos + k] : std::uint8_t{0}; };
        if (cmd == 0x52 || cmd == 0x53) { // console chip, port 0 / 1
            const int port = cmd - 0x52;
            const std::uint8_t reg = arg(1), val = arg(2);
            if (port == 0 && reg == 0x28) {
                if ((val & 0xF0) != 0) {
                    const int c = val & 7;
                    if ((c & 3) != 3)
                        opnPatch((c & 4 ? 3 : 0) + (c & 3));
                }
            } else {
                opn[static_cast<size_t>(port)][reg] = val;
            }
            pos += 3;
        } else if (cmd == 0x54) { // arcade chip
            const std::uint8_t reg = arg(1), val = arg(2);
            if (reg == 0x08) {
                if ((val & 0x78) != 0)
                    opmPatch(val & 7);
            } else if (reg == 0x19) {
                (val & 0x80 ? opmPmd : opmAmd) = val & 0x7F;
            } else {
                opm[reg] = val;
            }
            pos += 3;
        } else if (cmd == 0x5A || cmd == 0x5E || cmd == 0x5F) { // PC chips (2-op voices)
            const int bank = cmd == 0x5F ? 1 : 0;
            const std::uint8_t reg = arg(1), val = arg(2);
            const bool wasOn = (opl[static_cast<size_t>(bank)][reg] & 0x20) != 0;
            opl[static_cast<size_t>(bank)][reg] = val;
            if (reg >= 0xB0 && reg <= 0xB8 && (val & 0x20) && !wasOn)
                oplPatch(bank, reg - 0xB0);
            pos += 3;
        } else if (cmd == 0x67) { // data block
            pos += 7 + u32(pos + 3);
        } else if (cmd == 0x61) {
            pos += 3;
        } else if (cmd == 0x62 || cmd == 0x63 || (cmd >= 0x70 && cmd <= 0x8F)) {
            pos += 1;
        } else if (cmd == 0xE0) {
            pos += 5;
        } else if (cmd >= 0x30 && cmd <= 0x3F) {
            pos += 2;
        } else if ((cmd >= 0x40 && cmd <= 0x4E) || (cmd >= 0x51 && cmd <= 0x5F) || (cmd >= 0xA0 && cmd <= 0xBF)) {
            pos += 3;
        } else if (cmd >= 0xC0 && cmd <= 0xDF) {
            pos += 4;
        } else if (cmd >= 0xE1) {
            pos += 5;
        } else if (cmd == 0x4F || cmd == 0x50) {
            pos += 2;
        } else {
            pos += 1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Files and the library's compact form

// Every patch in a file of one of the formats above, by its extension (lower case, with the dot); `name` names
// single-patch files without a name of their own. Empty if the data isn't one.
inline std::vector<ChipPatch> parseFile(const std::string& ext, const std::uint8_t* data, size_t size, const std::string& name) {
    if (ext == ".opm")
        return parseOpm(std::string(reinterpret_cast<const char*>(data), size));
    if (ext == ".op2")
        return parseOp2(data, size);
    if (ext == ".vgm") // (.vgz: decompressed by the caller)
        return parseVgm(data, size, name);
    ChipPatch p;
    p.name = name;
    if ((ext == ".tfi" && parseTfi(data, size, p)) || (ext == ".vgi" && parseVgi(data, size, p))
        || (ext == ".sbi" && parseSbi(data, size, p)) || (ext == ".y12" && parseY12(data, size, p))
        || (ext == ".dmp" && parseDmp(data, size, p)))
        return {p};
    return {};
}

inline bool isPatchExtension(const std::string& ext) {
    return ext == ".opm" || ext == ".tfi" || ext == ".vgi" || ext == ".sbi" || ext == ".y12" || ext == ".dmp" || ext == ".op2"
           || ext == ".vgm" || ext == ".vgz";
}

// Fixed-size byte form (cache files, see Packed above).

inline Packed pack(const ChipPatch& p) noexcept {
    Packed b{};
    const auto& v = p.voice;
    b[0] = 0xC7; // marker
    b[1] = static_cast<std::uint8_t>(p.model);
    b[2] = static_cast<std::uint8_t>(p.algorithm);
    b[3] = static_cast<std::uint8_t>(p.feedback);
    b[4] = v.lfoFreq; b[5] = v.lfoOn; b[6] = v.amd; b[7] = v.pmd; b[8] = v.lfoWave; b[9] = v.ams; b[10] = v.pms;
    b[11] = v.deepAm; b[12] = v.deepVib; b[13] = v.character;
    for (int i = 0; i < 4; ++i) {
        const auto& o = p.ops[static_cast<size_t>(i)];
        auto* q = b.data() + 16 + i * 16;
        q[0] = o.ar; q[1] = o.d1r; q[2] = o.d2r; q[3] = o.rr; q[4] = o.sl; q[5] = o.tl; q[6] = o.ks; q[7] = o.mul;
        q[8] = static_cast<std::uint8_t>(o.dt1 + 8); q[9] = o.dt2; q[10] = o.ssg; q[11] = o.wave; q[12] = o.ksl;
        q[13] = o.am; q[14] = o.sustain; q[15] = o.vib;
    }
    for (size_t i = 0; i < 32 && i < p.name.size(); ++i)
        b[80 + i] = static_cast<std::uint8_t>(p.name[i]);
    return b;
}

inline bool unpack(const Packed& b, ChipPatch& p) noexcept {
    if (b[0] != 0xC7 || b[1] == 0 || b[1] >= static_cast<std::uint8_t>(FmChipModel::kCount))
        return false;
    p.model = static_cast<FmChipModel>(b[1]);
    p.algorithm = b[2];
    p.feedback = b[3] & 7;
    auto& v = p.voice;
    v.lfoFreq = b[4]; v.lfoOn = b[5] != 0; v.amd = b[6]; v.pmd = b[7]; v.lfoWave = b[8]; v.ams = b[9]; v.pms = b[10];
    v.deepAm = b[11] != 0; v.deepVib = b[12] != 0; v.character = b[13] != 0;
    for (int i = 0; i < 4; ++i) {
        auto& o = p.ops[static_cast<size_t>(i)];
        const auto* q = b.data() + 16 + i * 16;
        o.ar = q[0]; o.d1r = q[1]; o.d2r = q[2]; o.rr = q[3]; o.sl = q[4]; o.tl = q[5]; o.ks = q[6]; o.mul = q[7];
        o.dt1 = static_cast<std::int8_t>(static_cast<int>(q[8]) - 8); o.dt2 = q[9]; o.ssg = q[10]; o.wave = q[11]; o.ksl = q[12];
        o.am = q[13] != 0; o.sustain = q[14] != 0; o.vib = q[15] != 0;
    }
    p.name.clear();
    for (int i = 80; i < kPackedSize && b[static_cast<size_t>(i)] != 0; ++i)
        p.name += static_cast<char>(b[static_cast<size_t>(i)]);
    return true;
}

} // namespace moder::fmimport
