#pragma once

// Physical modelling generator: an exciter drives a resonator.
//
// Exciters: Pluck (a noise burst one period long), Strike (a raised-cosine hammer, harder = shorter), Bow (a
// friction table on the bow / string velocity difference), Blow (a reed on the pressure difference, breath noise),
// Noise (filtered noise, held). Pluck and Strike fire at the note start (and on a mono retrigger); the others play
// while the voice does (the amp envelope ends them).
//
// Resonators: String (a waveguide: one delay line, loop lowpass, allpass dispersion for stiffness), Tube (the same
// with an inverting reflection at half the length: odd harmonics, clarinet-like), Modal (16 tuned two-pole
// resonators whose ratios morph harmonic -> bar -> bell -> membrane).
//
// Macros (0..1, all modulation destinations): Decay (T60 0.05 .. 20 s), Tone (loop / mode brightness), Position
// (pluck / strike / bow point), Material (String / Tube: stiffness; Modal: the ratio morph), Force (exciter
// hardness, bow or breath pressure), Body (a fixed-frequency resonating body after the resonator: off, then
// small wood -> large wood -> membrane), Tension (String / Tube: the pitch rises with the swing, so a loud note
// starts sharp and settles), Spread (the detune between courses, 0..25 cents).
//
// String / Tube options: Bridge (Flat; Buzz: a curved bridge on one side of the string that it bounces off at every
// swing, a contact relative to the swing so the buzz lasts the whole decay; Rattle: a loose contact that knocks down
// large swings by a random amount) and Courses (1..3 strings per note, detuned by Spread, like a mandolin's or a
// 12-string's pairs). Neither bridge adds energy: both only ever shrink a sample.
//
// Runs at the base rate (no oversampling); mono, panned by the slot.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>

namespace moder {

enum class PhysExciter : std::uint8_t { Pluck = 0, Strike, Bow, Blow, Noise };
enum class PhysResonator : std::uint8_t { String = 0, Tube, Modal };
enum class PhysBridge : std::uint8_t { Flat = 0, Buzz, Rattle };
constexpr int kNumPhysExciters = 5;
constexpr int kNumPhysResonators = 3;
constexpr int kNumPhysBridges = 3;
constexpr int kMaxPhysCourses = 3;

// The macros for one render chunk (ramped by the oscillator: the modulation matrix moves them).
struct PhysicalMacros {
    float decay = 0.5f, tone = 0.6f, position = 0.2f, material = 0.0f, force = 0.6f;
    float body = 0.0f, tension = 0.0f, spread = 0.3f;
};

struct PhysicalSettings {
    PhysExciter exciter = PhysExciter::Pluck;
    PhysResonator resonator = PhysResonator::String;
    PhysBridge bridge = PhysBridge::Flat;
    int courses = 1; // 1..kMaxPhysCourses
    float decay = 0.5f, tone = 0.6f, position = 0.2f, material = 0.0f, force = 0.6f;
    float body = 0.0f, tension = 0.0f, spread = 0.3f;
    PhysicalMacros macros() const noexcept { return {decay, tone, position, material, force, body, tension, spread}; }
    // Every field the same (bit for bit: no float ==)
    bool sameAs(const PhysicalSettings& o) const noexcept {
        auto bits = [](float v) { return std::bit_cast<std::uint32_t>(v); };
        return exciter == o.exciter && resonator == o.resonator && bridge == o.bridge && courses == o.courses
               && bits(decay) == bits(o.decay) && bits(tone) == bits(o.tone) && bits(position) == bits(o.position)
               && bits(material) == bits(o.material) && bits(force) == bits(o.force) && bits(body) == bits(o.body)
               && bits(tension) == bits(o.tension) && bits(spread) == bits(o.spread);
    }
};

namespace phys {

constexpr int kDelayLen = 8192; // power of two: ~23 Hz at 192 kHz, lower at lower rates
constexpr int kModes = 16;
constexpr int kAllpasses = 4;
constexpr int kBodyModes = 6;
constexpr float kMaxSpreadCents = 25.0f;
constexpr float kBuzzContact = 0.3f; // Buzz: the bridge contact, as a share of the swing
constexpr float kRattleKeep = 0.9f;   // Rattle: the least of a swing past the contact that survives a knock
constexpr float kMaxTensionShift = 0.11f; // the loop shortens by up to this much at full swing (~2 semitones sharp)

// A body mode: frequency (Hz), Q, gain. Three bodies, morphed by the Body knob over its upper two thirds.
struct BodyMode {
    float hz, q, gain;
};
inline BodyMode bodyMode(int k, float body) noexcept {
    static constexpr BodyMode sets[3][kBodyModes] = {
        // small wood (mandolin, ukulele, koto box)
        {{290.0f, 12.0f, 1.0f}, {520.0f, 10.0f, 0.8f}, {900.0f, 9.0f, 0.7f}, {1500.0f, 8.0f, 0.6f}, {2600.0f, 7.0f, 0.5f}, {4000.0f, 6.0f, 0.4f}},
        // large wood (guitar, oud, harp)
        {{98.0f, 14.0f, 1.2f}, {204.0f, 12.0f, 1.0f}, {380.0f, 10.0f, 0.8f}, {560.0f, 9.0f, 0.6f}, {1100.0f, 8.0f, 0.5f}, {2300.0f, 6.0f, 0.4f}},
        // membrane (banjo, sanshin, shamisen): bright, ringing
        {{260.0f, 20.0f, 1.0f}, {560.0f, 18.0f, 0.9f}, {860.0f, 16.0f, 0.8f}, {1250.0f, 14.0f, 0.8f}, {2100.0f, 12.0f, 0.7f}, {3600.0f, 10.0f, 0.6f}},
    };
    const float m = std::clamp((body - 1.0f / 3.0f) * 3.0f, 0.0f, 2.0f);
    const int a = std::min(static_cast<int>(m), 1);
    const float t = m - static_cast<float>(a);
    const auto kk = static_cast<size_t>(std::clamp(k, 0, kBodyModes - 1));
    const BodyMode& x = sets[a][kk];
    const BodyMode& y = sets[a + 1][kk];
    return {x.hz * std::pow(y.hz / x.hz, t), x.q + (y.q - x.q) * t, x.gain + (y.gain - x.gain) * t};
}

// Detune of course k of n, in cents (2 courses sit either side of the note, 3: on it, above, below).
inline float courseCents(int k, int n, float spread) noexcept {
    const float s = std::clamp(spread, 0.0f, 1.0f) * kMaxSpreadCents;
    if (n == 2)
        return k == 0 ? -0.5f * s : 0.5f * s;
    return k == 0 ? 0.0f : k == 1 ? s : -s;
}

inline float t60Seconds(float decay) noexcept { return 0.05f * std::pow(400.0f, std::clamp(decay, 0.0f, 1.0f)); }

// Modal ratio sets, morphed in log space by Material: harmonic, free bar, bell, circular membrane.
inline float modeRatio(int k, float material) noexcept {
    static const std::array<std::array<float, kModes>, 4> sets = [] {
        std::array<std::array<float, kModes>, 4> r{};
        for (int i = 0; i < kModes; ++i) {
            r[0][static_cast<size_t>(i)] = static_cast<float>(i + 1);
            const float b = (2.0f * static_cast<float>(i + 1) + 1.0f) / 3.0f;
            r[1][static_cast<size_t>(i)] = b * b;
        }
        r[2] = {1.0f, 2.0f, 2.4f, 3.0f, 4.0f, 5.04f, 5.33f, 6.0f, 8.0f, 10.6f, 13.3f, 16.0f, 18.9f, 21.8f, 24.6f, 28.0f};
        r[3] = {1.0f, 1.594f, 2.136f, 2.296f, 2.653f, 2.918f, 3.156f, 3.501f, 3.6f, 3.652f, 4.06f, 4.154f, 4.601f, 4.832f, 4.903f, 5.131f};
        return r;
    }();
    const float m = std::clamp(material, 0.0f, 1.0f) * 3.0f;
    const int a = std::min(static_cast<int>(m), 2);
    const float t = m - static_cast<float>(a);
    const auto kk = static_cast<size_t>(std::clamp(k, 0, kModes - 1));
    const float la = std::log(sets[static_cast<size_t>(a)][kk]), lb = std::log(sets[static_cast<size_t>(a + 1)][kk]);
    return std::exp(la + (lb - la) * t);
}

inline float softLimit(float x) noexcept { return x / std::sqrt(1.0f + 0.25f * x * x); } // ~linear below 1, max 2

} // namespace phys

// One slot's resonator and exciter state (per note). Lives in a PhysicalPool (it is large).
class PhysicalVoice {
public:
    // Note start: silence the resonator and excite it again. `retrigger`: excite only (a mono legato retrigger).
    void restart(bool retrigger) noexcept {
        if (!retrigger) {
            for (int k = 0; k < linesUsed_; ++k) { // (only the lines the last note used hold anything)
                auto& ln = lines_[static_cast<size_t>(k)];
                ln.delay.fill(0.0f);
                ln.lp = ln.peak = 0.0f;
                ln.ap.fill({});
            }
            linesUsed_ = 0;
            hist_.fill(0.0f);
            write_ = 0;
            env_ = 0.0f;
            bodyX1_ = bodyX2_ = 0.0f;
            bodyY1_.fill(0.0f);
            bodyY2_.fill(0.0f);
            modeY1_.fill(0.0f);
            modeY2_.fill(0.0f);
            dcX_ = dcY_ = 0.0f;
            sustain_ = 0.0f;
            noiseLp_ = 0.0f;
        }
        burst_ = 0;
        fired_ = false;
    }

    // Adds the slot's output: level and pan ramp over the chunk; with `mono`, its unpanned output there too.
    void render(const PhysicalSettings& set, const PhysicalMacros& m, double hz, double sampleRate,
                float velocity, float levelStart, float levelEnd, float panStart, float panEnd, float* left, float* right,
                float* mono, int n) noexcept {
        // (the coefficients follow the chunk's macros; the loop length glides across the chunk)
        const float sr = static_cast<float>(sampleRate);
        hz = std::clamp(hz, 8.0, sampleRate * 0.45);
        const bool modal = set.resonator == PhysResonator::Modal;
        const bool tube = set.resonator == PhysResonator::Tube;
        const float force = std::clamp(m.force, 0.0f, 1.0f);
        const float pos = std::clamp(m.position, 0.0f, 1.0f);
        const float t60 = phys::t60Seconds(m.decay);
        const float tone = std::clamp(m.tone, 0.0f, 1.0f);

        // Waveguides (one per course): loop length, lowpass, dispersion, per-pass gain
        const int courses = modal ? 1 : std::clamp(set.courses, 1, kMaxPhysCourses);
        const float a = modal ? 0.0f : 0.92f * std::pow(1.0f - tone, 1.5f); // one-pole lowpass pole: 0 = no loss
        float period = static_cast<float>(sampleRate / hz);
        if (!modal) {
            for (int k = 0; k < courses; ++k) {
                auto& ln = lines_[static_cast<size_t>(k)];
                const double hzK = std::min(hz * std::pow(2.0, phys::courseCents(k, courses, m.spread) / 1200.0), sampleRate * 0.45);
                const float periodK = static_cast<float>(sampleRate / hzK);
                const float loop = tube ? periodK * 0.5f : periodK;
                const double w = 2.0 * 3.141592653589793 * hzK / sampleRate;
                const std::complex<double> z1 = std::polar(1.0, -w);
                // stiffness: allpasses, |c| limited so their low-frequency delay stays under half the loop
                const float q = std::max(loop * 0.5f / static_cast<float>(phys::kAllpasses), 1.0f);
                const float cMax = (q - 1.0f) / (q + 1.0f);
                ln.c = -std::min(std::clamp(m.material, 0.0f, 1.0f) * 0.85f, cMax);
                const std::complex<double> hlp = (1.0 - a) / (1.0 - static_cast<double>(a) * z1);
                const std::complex<double> hap = (static_cast<double>(ln.c) + z1) / (1.0 + static_cast<double>(ln.c) * z1);
                auto phaseDelay = [w](std::complex<double> h) {
                    double ph = -std::arg(h);
                    if (ph < 0.0)
                        ph += 2.0 * 3.141592653589793;
                    return ph / w;
                };
                const double used = phaseDelay(hlp) + phys::kAllpasses * phaseDelay(hap);
                ln.target = std::clamp(static_cast<float>(loop - used), 2.0f, static_cast<float>(phys::kDelayLen - 4));
                const float lossLp = static_cast<float>(std::abs(hlp));
                ln.g = std::min(std::pow(0.001f, loop / (sr * t60)) / std::max(lossLp, 0.05f), 0.99995f);
                if (k >= linesUsed_) { // a course that just joined starts at its length
                    ln.d = ln.target;
                    linesUsed_ = k + 1;
                }
            }
        } else {
            // modes: frequency, radius, amplitude (position comb, tone tilt), normalised
            float norm = 0.0f;
            for (int k = 0; k < phys::kModes; ++k) {
                const auto kk = static_cast<size_t>(k);
                const float ratio = phys::modeRatio(k, m.material);
                const double f = hz * ratio;
                if (f >= sampleRate * 0.45) {
                    modeAmp_[kk] = 0.0f;
                    modeB1_[kk] = modeB2_[kk] = modeIn_[kk] = 0.0f;
                    continue;
                }
                const float t = t60 * std::pow(ratio, -(1.0f - tone) * 1.3f);
                const float r = std::pow(0.001f, 1.0f / (sr * std::max(t, 0.005f)));
                const double th = 2.0 * 3.141592653589793 * f / sampleRate;
                modeB1_[kk] = 2.0f * r * static_cast<float>(std::cos(th));
                modeB2_[kk] = -r * r;
                modeIn_[kk] = static_cast<float>(std::sin(th));
                const float place = 0.15f + 0.85f * std::abs(std::sin(3.14159265f * static_cast<float>(k + 1) * (0.02f + 0.48f * pos)));
                modeAmp_[kk] = place * std::pow(ratio, -(1.0f - tone) * 0.6f);
                norm += modeAmp_[kk] * modeAmp_[kk];
            }
            const float s = 0.6f / std::sqrt(std::max(norm, 1.0e-6f));
            for (auto& v : modeAmp_)
                v *= s;
        }
        for (int k = 0; k < courses; ++k) {
            auto& ln = lines_[static_cast<size_t>(k)];
            ln.step = (ln.target - ln.d) / static_cast<float>(n);
        }
        const float courseGain = 1.0f / std::pow(static_cast<float>(courses), 0.75f);
        const float tension = modal ? 0.0f : std::clamp(m.tension, 0.0f, 1.0f) * phys::kMaxTensionShift;
        const float envCoef = 1.0f - std::exp(-1.0f / (0.01f * sr));
        const float peakFall = std::exp(-1.0f / (0.05f * sr)); // Buzz: the swing's peak, falling over ~50 ms

        // Body: off at 0, fades in over the first third, then morphs
        const float bodyMix = std::clamp(m.body * 3.0f, 0.0f, 1.0f);
        if (bodyMix > 0.0f)
            for (int k = 0; k < phys::kBodyModes; ++k) {
                const auto kk = static_cast<size_t>(k);
                const phys::BodyMode bm = phys::bodyMode(k, m.body);
                const float f = std::min(bm.hz, sr * 0.45f);
                const float r = std::exp(-3.14159265f * f / (bm.q * sr));
                bodyA1_[kk] = 2.0f * r * std::cos(6.2831853f * f / sr);
                bodyA2_[kk] = r * r;
                bodyG_[kk] = 0.5f * (1.0f - r * r) * bm.gain; // ~unity at the peak, times the mode's gain
            }

        // Excitation
        const float vel = std::clamp(velocity, 0.0f, 1.0f);
        const float hard = std::clamp(force * (0.7f + 0.3f * vel), 0.0f, 1.0f);
        if (!fired_) {
            fired_ = true;
            if (set.exciter == PhysExciter::Pluck)
                burst_ = std::max(2, static_cast<int>(modal ? sr * (0.0005f + 0.004f * (1.0f - hard)) : period));
            else if (set.exciter == PhysExciter::Strike)
                burst_ = std::max(2, static_cast<int>(sr * (0.0002f + 0.004f * (1.0f - hard))));
            burstLen_ = burst_;
            burstAmp_ = 0.35f + 0.65f * vel;
        }
        const float exLp = 0.05f + 0.9f * hard; // noise colour for pluck / noise / breath
        const int combD = std::clamp(static_cast<int>(period * (0.02f + 0.48f * pos)), 1, phys::kDelayLen - 1);
        const float sustainTarget = (set.exciter == PhysExciter::Bow || set.exciter == PhysExciter::Blow
                                     || set.exciter == PhysExciter::Noise) ? 1.0f : 0.0f;
        const float sustainCoef = 1.0f - std::exp(-1.0f / (0.015f * sr));
        const float dcR = std::exp(-2.0f * 3.14159265f * 10.0f / sr);

        const float invN = 1.0f / static_cast<float>(n);
        const float dLevel = (levelEnd - levelStart) * invN, dPan = (panEnd - panStart) * invN;
        constexpr int mask = phys::kDelayLen - 1;
        for (int i = 0; i < n; ++i) {
            sustain_ += (sustainTarget - sustain_) * sustainCoef;
            // impulsive part
            float ex = 0.0f;
            if (burst_ > 0) {
                const int at = burstLen_ - burst_;
                if (set.exciter == PhysExciter::Pluck) {
                    noiseLp_ += exLp * (white() - noiseLp_);
                    ex = noiseLp_ * burstAmp_;
                } else {
                    const float ph = static_cast<float>(at) / static_cast<float>(burstLen_);
                    ex = burstAmp_ * 0.5f * (1.0f - std::cos(6.2831853f * ph)) * (modal ? 1.0f : 0.6f);
                }
                --burst_;
            }
            // continuous part (noise; bow / blow read the resonator below)
            if (set.exciter == PhysExciter::Noise) {
                noiseLp_ += exLp * (white() - noiseLp_);
                ex += noiseLp_ * sustain_ * (0.05f + 0.25f * force);
            }

            float y;
            if (!modal) {
                // position comb on the excitation (pick / strike / bow point), shared by the courses
                hist_[static_cast<size_t>(write_)] = ex;
                const float exc = ex - hist_[static_cast<size_t>((write_ - combD) & mask)];
                float breath = 0.0f;
                if (set.exciter == PhysExciter::Blow) {
                    noiseLp_ += exLp * (white() - noiseLp_);
                    breath = sustain_ * (0.35f + 0.65f * force) * (0.7f + 0.3f * vel) * (1.0f + 0.12f * noiseLp_);
                }

                const float shorten = 1.0f - tension * std::min(1.0f, env_ * 2.5f); // tension: loud = shorter loop
                y = 0.0f;
                for (int k = 0; k < courses; ++k) {
                    auto& ln = lines_[static_cast<size_t>(k)];
                    ln.d += ln.step;
                    // read (cubic Hermite) d samples back
                    const float rp = static_cast<float>(write_) - std::max(ln.d * shorten, 2.0f);
                    const float fl = std::floor(rp);
                    const int i1 = static_cast<int>(fl);
                    const float t = rp - fl;
                    const float xm1 = ln.delay[static_cast<size_t>((i1 - 1) & mask)], x0 = ln.delay[static_cast<size_t>(i1 & mask)];
                    const float x1 = ln.delay[static_cast<size_t>((i1 + 1) & mask)], x2 = ln.delay[static_cast<size_t>((i1 + 2) & mask)];
                    const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
                    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
                    const float yk = ((c3 * t + c2) * t + c1) * t + x0;
                    ln.lp += (1.0f - a) * (yk - ln.lp);
                    float v = ln.g * ln.lp;
                    for (auto& s : ln.ap) { // first-order allpass: out = c x + x1 - c y1
                        const float out = ln.c * v + s.x1 - ln.c * s.y1;
                        s.x1 = v;
                        s.y1 = out;
                        v = out;
                    }
                    if (tube)
                        v = -v;
                    if (set.bridge == PhysBridge::Buzz) {
                        // the string meets the curved bridge on one side and bounces off it: what passes the contact
                        // point is mirrored back. The contact sits at a share of the recent swing, so the buzz rides
                        // the whole decay (as a jawari bridge does) and |v| never grows.
                        ln.peak = std::max(std::abs(v), ln.peak * peakFall);
                        const float th = phys::kBuzzContact * ln.peak;
                        if (v > th)
                            v = 2.0f * th - v;
                    } else if (set.bridge == PhysBridge::Rattle) { // only ever shrinks the sample
                        constexpr float th = 0.05f;
                        const float mag = std::abs(v);
                        if (mag > th) // a loose contact: the excess is knocked down by a random amount
                            v = std::copysign(th + (mag - th) * (phys::kRattleKeep + (1.0f - phys::kRattleKeep) * std::abs(white())), v);
                    }
                    float in = v + exc;
                    if (set.exciter == PhysExciter::Bow) {
                        const float bowV = sustain_ * (0.1f + 0.4f * force) * (0.6f + 0.4f * vel);
                        const float dv = bowV - yk;
                        const float slope = 5.0f - 4.0f * force;
                        const float tbl = std::min(1.0f, std::pow(std::abs(dv * slope) + 0.75f, -4.0f));
                        in += dv * tbl * 0.5f;
                    } else if (set.exciter == PhysExciter::Blow) {
                        const float pd = v - breath;
                        const float reed = std::clamp(0.7f - 0.3f * pd, -1.0f, 1.0f);
                        in = breath + pd * reed + exc;
                    }
                    ln.delay[static_cast<size_t>(write_)] = std::clamp(in, -4.0f, 4.0f);
                    y += yk;
                }
                y *= courseGain;
                env_ += (std::abs(y) - env_) * envCoef;
                write_ = (write_ + 1) & mask;
            } else {
                float in = ex;
                if (set.exciter == PhysExciter::Bow) {
                    // bowed bars / glass: the modes filter the bow's stick-slip noise (rough friction, a little
                    // of it in step with the output so the strongest mode locks in)
                    noiseLp_ += 0.6f * (white() - noiseLp_);
                    const float bowV = sustain_ * (0.1f + 0.4f * force) * (0.6f + 0.4f * vel);
                    const float rough = noiseLp_ * (0.15f + 0.35f * force);
                    in += bowV * (rough - 0.5f * std::clamp(last_, -1.0f, 1.0f) * (1.0f - force)) * 0.6f;
                } else if (set.exciter == PhysExciter::Blow) {
                    noiseLp_ += exLp * (white() - noiseLp_);
                    in += noiseLp_ * sustain_ * (0.02f + 0.08f * force);
                }
                y = 0.0f;
                for (int k = 0; k < phys::kModes; ++k) {
                    const auto kk = static_cast<size_t>(k);
                    if (modeAmp_[kk] == 0.0f)
                        continue;
                    const float yk = modeB1_[kk] * modeY1_[kk] + modeB2_[kk] * modeY2_[kk] + modeIn_[kk] * in;
                    modeY2_[kk] = modeY1_[kk];
                    modeY1_[kk] = std::clamp(yk, -20.0f, 20.0f);
                    y += yk * modeAmp_[kk];
                }
                last_ = y;
            }
            // Body: fixed resonances under the string (bandpass: x - x2 numerator)
            if (bodyMix > 0.0f) {
                float b = 0.0f;
                const float xd = y - bodyX2_;
                for (int k = 0; k < phys::kBodyModes; ++k) {
                    const auto kk = static_cast<size_t>(k);
                    const float bk = bodyA1_[kk] * bodyY1_[kk] - bodyA2_[kk] * bodyY2_[kk] + bodyG_[kk] * xd;
                    bodyY2_[kk] = bodyY1_[kk];
                    bodyY1_[kk] = bk;
                    b += bk;
                }
                bodyX2_ = bodyX1_;
                bodyX1_ = y;
                y = y * (1.0f - 0.6f * bodyMix) + b * (1.6f * bodyMix);
            }
            // DC block, gentle limit, level and pan
            const float yd = y - dcX_ + dcR * dcY_;
            dcX_ = y;
            dcY_ = yd;
            const float out = phys::softLimit(yd * 1.4f);
            const float fi = static_cast<float>(i);
            const float level = levelStart + dLevel * fi;
            const float pan = std::clamp(panStart + dPan * fi, -1.0f, 1.0f);
            left[i] += out * level * std::sqrt(1.0f - pan);
            right[i] += out * level * std::sqrt(1.0f + pan);
            if (mono != nullptr)
                mono[i] += out;
        }
        if (!std::isfinite(dcY_) || !std::isfinite(lines_[0].lp) || !std::isfinite(bodyY1_[0])) // never let a blown-up state stick
            restart(false);
    }

private:
    float white() noexcept {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return static_cast<float>(static_cast<std::int32_t>(rng_)) * (1.0f / 2147483648.0f);
    }

    struct Allpass {
        float x1 = 0.0f, y1 = 0.0f;
    };
    struct Line { // one string (course): delay, loop lowpass, dispersion
        std::array<float, phys::kDelayLen> delay{};
        float d = 2.0f, target = 2.0f, step = 0.0f, lp = 0.0f, g = 0.0f, c = 0.0f, peak = 0.0f;
        std::array<Allpass, phys::kAllpasses> ap{};
    };
    std::array<Line, kMaxPhysCourses> lines_{};
    int linesUsed_ = 0; // lines primed since the note start (also: the ones restart must clear)
    std::array<float, phys::kDelayLen> hist_{};
    int write_ = 0;
    float env_ = 0.0f; // the swing, for Tension
    std::array<float, phys::kBodyModes> bodyA1_{}, bodyA2_{}, bodyG_{}, bodyY1_{}, bodyY2_{};
    float bodyX1_ = 0.0f, bodyX2_ = 0.0f;
    std::array<float, phys::kModes> modeY1_{}, modeY2_{}, modeB1_{}, modeB2_{}, modeIn_{}, modeAmp_{};
    float last_ = 0.0f;
    float dcX_ = 0.0f, dcY_ = 0.0f;
    float sustain_ = 0.0f, noiseLp_ = 0.0f;
    int burst_ = 0, burstLen_ = 1;
    float burstAmp_ = 1.0f;
    bool fired_ = false;
    std::uint32_t rng_ = 0x2545F491u;
};

// Per-voice storage for the physical slots that play at once (shared by the voice's oscillators). Audio thread.
class PhysicalPool {
public:
    static constexpr int kVoices = 4; // physical slots one synth voice can play at once (more stay silent)
    PhysicalPool() : voices_(std::make_unique<std::array<PhysicalVoice, kVoices>>()) {}
    PhysicalVoice* claim() noexcept {
        for (size_t k = 0; k < kVoices; ++k)
            if (!used_[k]) {
                used_[k] = true;
                (*voices_)[k].restart(false);
                return &(*voices_)[k];
            }
        return nullptr;
    }
    void release(PhysicalVoice* v) noexcept {
        for (size_t k = 0; k < kVoices; ++k)
            if (&(*voices_)[k] == v)
                used_[k] = false;
    }
    int inUse() const noexcept {
        int n = 0;
        for (const bool u : used_)
            n += u ? 1 : 0;
        return n;
    }

private:
    std::unique_ptr<std::array<PhysicalVoice, kVoices>> voices_;
    std::array<bool, kVoices> used_{};
};

} // namespace moder
