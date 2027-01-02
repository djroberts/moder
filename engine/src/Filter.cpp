#include "moder/Filter.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

// Ported from aptum's FilterSlot (same topologies and constants); volume / pan and cutoff modulation
// were left out (the lanes' inserts have their own mix), and the comb delay lines are lent by the owner.

namespace moder {

namespace {

constexpr double kPi = 3.14159265358979323846;

// Damping k = 1/Q of the Butterworth sections at zero resonance
constexpr double kButter2 = 1.41421356;   // 12 dB
constexpr double kButter3 = 1.0;          // 18 dB: SVF part of a 3rd-order Butterworth
constexpr double kButter4lo = 1.84775907; // 24 dB: low-Q section
constexpr double kButter4hi = 0.76536686; // 24 dB: high-Q section (gets the resonance)
constexpr double kMin = 0.025;            // Q = 40 at full resonance

double resonantK(double base, double res) { return base + (kMin - base) * res; }

// Chip filter (see FilterSlot::sidTick). w0 per 1 MHz cycle -> Hz: w0 * 1e6 / 2pi (the integrators shift by 17 bits).
constexpr double kSidW0ToHz = 1.0e6 / (131072.0 * 2.0 * kPi);
struct SidTables {
    std::array<double, 2048> w0_6581{}; // w0 (x 2^17) for each cutoff register value, through the 6581's DAC + tanh
    std::array<double, 2048> hull{};    // its running maximum (the DAC isn't monotonic): what a requested Hz looks up
};
const SidTables& sidTables() {
    static const SidTables t = [] {
        SidTables r;
        constexpr int bitval[11] = {0x20, 0x2f, 0x52, 0x9c, 0x12b, 0x243, 0x463, 0x880, 0x107b, 0x1ff4, 0x3df3};
        const double scale = (1.048576 / 8.0) * 2.0 * kPi * 12000.0;
        constexpr double base = 250.0; // Filter64's default curve (fc_base_6581, no offset)
        double top = 0.0;
        for (int fc = 0; fc < 2048; ++fc) {
            int sum = 1 << 3;
            for (int bit = 0; bit < 11; ++bit)
                if ((fc >> bit) & 1)
                    sum += bitval[bit];
            const double x = std::clamp(static_cast<double>(sum >> 4) - 0x600, -1023.0, 1023.0);
            const double tanhVal = scale * std::tanh(std::floor(std::abs(x)) / 350.0) * (x < 0 ? -1.0 : 1.0);
            r.w0_6581[static_cast<size_t>(fc)] = base / 8.0 + scale + tanhVal;
            top = std::max(top, r.w0_6581[static_cast<size_t>(fc)]);
            r.hull[static_cast<size_t>(fc)] = top;
        }
        return r;
    }();
    return t;
}
// Resonance 0..1 -> the register 0..15, between its table entries
double sidInvQ(bool is6581, double res) {
    const double reg = std::clamp(res, 0.0, 1.0) * 15.0;
    auto at = [&](int r) { return is6581 ? 1.0 / (0.707 + r / 2.4) : std::pow(2.0, (4.0 - r) / 4.0); };
    const int lo = std::min(14, static_cast<int>(reg));
    return 1024.0 * (at(lo) + (at(lo + 1) - at(lo)) * (reg - lo));
}

// JP ladders
constexpr double jp4MaxK = 4.4, jp8MaxK = 3.9; // > 4 self-oscillates
// JP-6 sections: both resonate, from Butterworth-ish damping down to Q ~ 8
constexpr double jp6K0 = 1.41421356, jp6KMin = 0.12;
// SEM: soft and round at zero resonance, Q ~ 12 at full - the damping pot never reaches 0
constexpr double semK0 = 1.6, semKMin = 0.08;
constexpr double semInvSat = 1.0 / 1.2; // OTA integrator inputs: compress loud signals
// MS-20: k = 2 is the oscillation edge; a little past it so full resonance screams on its own
constexpr double ms20MaxK = 2.15;
constexpr double ms20InvClip = 1.0 / 1.8; // feedback diode pair: sets the scream level, clips loud input
// Moog ladder: k = 4 is the linear oscillation edge; past it so full resonance sings on its own
constexpr double moogMaxK = 4.5;
constexpr double moogSat = 1.2, moogInvSat = 1.0 / moogSat; // signal level of one tanh "unit" (2 Vt)
constexpr double moogBassComp = 0.25;                       // input gain 1 + c*k: some of the classic bass loss stays
constexpr int moogMaxIterations = 4;
constexpr double moogTolerance = 1.0e-6;
// Steiner-Parker: critically damped core (d = 2), positive feedback brings it to the edge at k = 2
constexpr double steinerD0 = 2.0;
constexpr double steinerMaxK = 2.3;
constexpr double steinerInvSat = 1.0 / 1.8;            // diode-bridge integrators
constexpr double steinerInvClip = 1.0 / 0.9;           // feedback diode pair: sets the scream level
constexpr double steinerAsym = 0.12;                   // diode mismatch: even harmonics in the scream
constexpr double steinerAsymOff = 0.11942729853438588; // tanh(steinerAsym), keeps clip(0) = 0
constexpr int steinerMaxIterations = 4;
constexpr double steinerTolerance = 1.0e-6;

// tanh, [7/6] Pade (continued fraction): error < 2e-7 below |x| = 4.97, where it reaches 1.
inline double fastTanh(double x) noexcept {
    x = std::clamp(x, -4.97, 4.97);
    const double x2 = x * x;
    return x * (135135.0 + x2 * (17325.0 + x2 * (378.0 + x2))) / (135135.0 + x2 * (62370.0 + x2 * (3150.0 + x2 * 28.0)));
}

// tanh(x) / x, bounded and smooth (Pade tanh below 3, then 1/|x|). Never above 1.
inline double tanhRatio(double x) noexcept {
    const double x2 = x * x;
    if (x2 < 9.0)
        return (27.0 + x2) / (27.0 + 9.0 * x2);
    return 1.0 / std::sqrt(x2);
}

float driveSample(float x, float driveGain, float makeup) noexcept {
    return driveGain > 1.0001f ? std::tanh(x * driveGain) * makeup : x;
}

} // namespace

void FilterSlot::prepare(double sampleRate) {
    fs_ = sampleRate;
    rate_ = fs_;
    // Knob glide (cutoff, resonance, drive) evaluated once per control tick
    smoothCoeff_ = 1.0 - std::exp(-static_cast<double>(kControlInterval) / (kParamSmoothingSeconds * fs_));
    cutoffCoeff_ = 1.0 - std::exp(-static_cast<double>(kControlInterval) / (kCutoffSmoothingSeconds * fs_));
    reset();
}

void FilterSlot::reset() noexcept {
    for (auto& c : chans_)
        c = {};
    for (auto& h : halfbands_)
        h.reset();
    for (int ch = 0; ch < 2; ++ch)
        if (float* line = combLine_[static_cast<size_t>(ch)])
            std::fill_n(line, combMask_ + 1, 0.0f);
    oversampling_ = false;
    rate_ = fs_;
    primed_ = false;
    controlCountdown_ = 0;
}

void FilterSlot::setCombLines(float* left, float* right, int mask) noexcept {
    combLine_ = {left, right};
    combMask_ = left != nullptr ? mask : 0;
    for (auto& c : chans_)
        c.wpos = 0;
}

void FilterSlot::setSvf(Svf& s, double gc, double k) noexcept {
    s.k = k;
    s.a1 = 1.0 / (1.0 + gc * (gc + k));
    s.a2 = gc * s.a1;
    s.a3 = gc * s.a2;
}

double FilterSlot::svfTick(const Svf& s, double x, double& ic1, double& ic2, double& bp, double& hp) noexcept {
    const double v3 = x - ic2;
    const double v1 = s.a1 * ic1 + s.a2 * v3;
    const double v2 = ic2 + s.a2 * ic1 + s.a3 * v3;
    ic1 = 2.0 * v1 - ic1;
    ic2 = 2.0 * v2 - ic2;
    bp = v1;
    hp = x - s.k * v1 - v2;
    return v2; // lowpass
}

double FilterSlot::ladderMaxK(int type) noexcept {
    switch (type) {
    case FilterJp4Lp: return jp4MaxK;
    case FilterJp8Lp12:
    case FilterJp8Lp24: return jp8MaxK;
    default: return 0.0;
    }
}

bool FilterSlot::isNonlinear(int type) noexcept {
    return type == FilterJunoLp || ladderMaxK(type) > 0.0 || type == FilterJp6Lp || type == FilterJp6Bp || type == FilterJp6Hp
           || type == FilterSemLp || type == FilterSemBp || type == FilterSemNotch || type == FilterSemHp || type == FilterMs20Lp
           || type == FilterMs20Hp || isMoog(type) || isSteiner(type);
}

double FilterSlot::steinerTick(Chan& c, double x, int type) noexcept {
    // Normalised (wc = 1), with S(v) = sat*tanh(v/sat) the diode-bridge charging current:
    //   u   = x - v2 - d0*v1 + k*clip(v1)      summer; small-signal damping d0 - k
    //   v1' = S(u),  v2' = S(v1)               band-pass and low-pass capacitors
    // Trapezoidal: F1 = v1 - s1 - g S(u) = 0, F2 = v2 - s2 - g S(v1) = 0, Newton-solved together.
    double& s1 = c.ladder[0];
    double& s2 = c.ladder[1];
    auto& e = c.otaEst; // last sample's summer output and band-pass voltage (predictor)
    const double k = steinerK_, d0 = steinerD0, ai = steinerInvSat, ci = steinerInvClip, g = g_;
    x += nextNoise(); // lets full resonance start screaming from silence

    // 1) Predictor: every nonlinearity as v*T(v) with T from last sample -> linear, solved exactly
    const double tu = tanhRatio(e[0] * ai), tv = tanhRatio(e[1] * ai), tc = tanhRatio(e[1] * ci);
    const double den = std::max(0.1, 1.0 + g * tu * (g * tv + d0 - k * tc));
    double v1 = (s1 + g * tu * (x - s2)) / den;
    double v2 = s2 + g * tv * v1;

    // 2) Newton on (v1, v2); the Jacobian determinant is J11 + g^2 S'(u) S'(v1), J11 >= 1 - g S' (k - d0)
    auto clip = [ci](double v, double& slope) {
        const double t = fastTanh(ci * v + steinerAsym);
        slope = 1.0 - t * t;
        return (t - steinerAsymOff) / ci;
    };
    double u = 0.0;
    for (int it = 0; it < steinerMaxIterations; ++it) {
        double dClip;
        const double cl = clip(v1, dClip);
        u = x - v2 - d0 * v1 + k * cl;
        const double tU = fastTanh(ai * u), tV = fastTanh(ai * v1);
        const double dSu = 1.0 - tU * tU, dSv = 1.0 - tV * tV;
        const double f1 = v1 - s1 - g * tU / ai;
        const double f2 = v2 - s2 - g * tV / ai;
        const double j11 = 1.0 + g * dSu * (d0 - k * dClip), j12 = g * dSu, j21 = -g * dSv;
        const double det = j11 - j12 * j21;
        if (std::abs(det) < 1.0e-9)
            break;
        const double d1 = (f1 - j12 * f2) / det;
        const double d2 = (j11 * f2 - j21 * f1) / det;
        v1 -= d1;
        v2 -= d2;
        if (std::max(std::abs(d1), std::abs(d2)) < steinerTolerance)
            break;
    }
    double dClip;
    u = x - v2 - d0 * v1 + k * clip(v1, dClip);

    s1 = 2.0 * v1 - s1;
    s2 = 2.0 * v2 - s2;
    e[0] = u;
    e[1] = v1;

    switch (type) {
    case FilterSteinerBp: return d0 * v1; // unity at the centre with no resonance
    case FilterSteinerHp: return u;
    default: return v2;
    }
}

double FilterSlot::moogTick(Chan& c, double x, int type) noexcept {
    // Huovilainen transistor ladder, in units of 2 Vt (v = signal / moogSat):
    //   y0 = in - k*y4,  dy_i/dt = wc (tanh(y_{i-1}) - tanh(y_i)),  i = 1..4
    // Trapezoidal stage i: F_i = y_i - s_i - g (tanh(y_{i-1}) - tanh(y_i)) = 0, state s_i <- 2 y_i - s_i.
    // The four F_i = 0 are solved together each sample (true zero-delay feedback, no lagged tanh).
    auto& s = c.ladder; // integrator states
    auto& e = c.otaEst; // last sample's solution: e[0] = ladder input y0, e[1..4] = stage outputs
    const double k = moogK_, g = g_;
    const double in = x * moogInvSat * moogComp_ + nextNoise();

    // 1) Predictor: tanh(v) = v*T(v) with T from last sample -> linear loop, solved exactly
    double a[4], b[4];
    double A = 1.0, B = 0.0;
    double tIn = tanhRatio(e[0]);
    for (int i = 0; i < 4; ++i) {
        const double tOut = tanhRatio(e[static_cast<size_t>(i) + 1]);
        const double d = 1.0 / (1.0 + g * tOut);
        a[i] = g * tIn * d;
        b[i] = s[static_cast<size_t>(i)] * d;
        A = a[i] * A;
        B = a[i] * B + b[i];
        tIn = tOut;
    }
    double y[5];
    y[0] = (in - k * B) / (1.0 + k * A); // the predictor's (pre-tanh) ladder input
    for (int i = 0; i < 4; ++i)
        y[i + 1] = a[i] * y[i] + b[i];

    // 2) Newton-Raphson on y1..y4. dF_i/dy_i = 1 + g t'_i, dF_i/dy_{i-1} = -g t'_{i-1},
    //    dF_1/dy_4 = g k t'_0: bidiagonal + corner. Write delta_i = alpha_i + beta_i * delta_4, then
    //    delta_4 = alpha_4 / (1 - beta_4); beta_4 <= 0, so the solve never divides by less than 1.
    double t[5];
    for (int it = 0; it < moogMaxIterations; ++it) {
        y[0] = in - k * y[4];
        double dt[5];
        for (int i = 0; i < 5; ++i) {
            t[i] = fastTanh(y[i]);
            dt[i] = 1.0 - t[i] * t[i];
        }
        double alpha[4], beta[4];
        {
            const double f = y[1] - s[0] - g * (t[0] - t[1]);
            const double d = 1.0 / (1.0 + g * dt[1]);
            alpha[0] = -f * d;
            beta[0] = -g * k * dt[0] * d;
        }
        for (int i = 1; i < 4; ++i) {
            const double f = y[i + 1] - s[static_cast<size_t>(i)] - g * (t[i] - t[i + 1]);
            const double d = 1.0 / (1.0 + g * dt[i + 1]);
            const double cpl = g * dt[i];
            alpha[i] = (cpl * alpha[i - 1] - f) * d;
            beta[i] = cpl * beta[i - 1] * d;
        }
        const double d4 = alpha[3] / (1.0 - beta[3]);
        double change = 0.0;
        for (int i = 0; i < 4; ++i) {
            const double di = alpha[i] + beta[i] * d4;
            y[i + 1] += di;
            change = std::max(change, std::abs(di));
        }
        if (change < moogTolerance)
            break;
    }
    y[0] = in - k * y[4];

    for (int i = 0; i < 4; ++i)
        s[static_cast<size_t>(i)] = 2.0 * y[i + 1] - s[static_cast<size_t>(i)];
    for (int i = 0; i < 5; ++i)
        e[static_cast<size_t>(i)] = y[i];

    switch (type) {
    case FilterMoogLp12: return y[2] * moogSat;
    // Pole mixes (Xpander): H = one pole, u = tanh(y0) the ladder's driven input.
    // BP = 4 H^2 (1-H)^2 (unity at the cutoff), HP = (1-H)^4. Comp removed: no bass to restore.
    case FilterMoogBp: return 4.0 * (y[2] - 2.0 * y[3] + y[4]) * moogSat / moogComp_;
    case FilterMoogHp: {
        const double u = fastTanh(y[0]);
        return (u - 4.0 * y[1] + 6.0 * y[2] - 4.0 * y[3] + y[4]) * moogSat / moogComp_;
    }
    default: return y[4] * moogSat;
    }
}

double FilterSlot::ms20Tick(Chan& c, double x, bool highpass) noexcept {
    // Korg35 Sallen-Key, three trapezoidal one-poles (states s1, s2, s3; lp = G*in + s/(1+g)):
    //   LP: u = LP1(x) + HP3(fb), y = LP2(u)      HP: u = HP1(x) + LP3(fb), y = HP2(u)
    // with fb = clip(k*y). Writing clip(k*y) = k*T*y (T from last sample's feedback) makes the
    // loop linear, y * (1 - G(1-G) k T) = rest, solved exactly this sample (zero delay feedback).
    const double G = G_;
    const double s = 1.0 / (1.0 + g_);
    double& s1 = c.ladder[0];
    double& s2 = c.ladder[1];
    double& s3 = c.ladder[2];
    double& lastFb = c.otaEst[0];
    const double kt = ms20K_ * tanhRatio(lastFb * ms20InvClip);
    const double den = 1.0 - G * (1.0 - G) * kt;
    x += nextNoise(); // lets full resonance start oscillating from silence

    double y, fb;
    if (!highpass) {
        const double y1 = G * x + s1 * s;
        y = (G * (y1 - s3 * s) + s2 * s) / den;
        fb = kt * y;
        const double h3 = (1.0 - G) * fb - s3 * s; // u = y1 + h3 feeds LP2 (already solved)
        s1 = 2.0 * y1 - s1;
        s2 = 2.0 * y - s2;
        s3 = 2.0 * (fb - h3) - s3;
    } else {
        const double y1 = (1.0 - G) * x - s1 * s;
        y = ((1.0 - G) * (y1 + s3 * s) - s2 * s) / den;
        fb = kt * y;
        const double l3 = G * fb + s3 * s;
        const double u = y1 + l3;
        s1 = 2.0 * (x - y1) - s1;
        s2 = 2.0 * (u - y) - s2;
        s3 = 2.0 * l3 - s3;
    }
    lastFb = ms20K_ * y; // the clipper's input this sample
    return y;
}

double FilterSlot::otaLadderTick(Chan& c, double x, bool tapPole2) noexcept {
    // Stage i: trapezoidal integrator driven by an OTA, dy/dt = wc (tanh(in) - tanh(y)).
    // Writing tanh(v) = v * T(v) with T from last sample's voltages makes each stage linear,
    // y_i = a_i * in + b_i, so the whole loop collapses to y4 = A*u + B and the feedback
    // u = in - k*y4 is solved exactly this sample (zero delay feedback).
    auto& z = c.ladder;
    auto& e = c.otaEst;
    const double g = g_;
    double a[4], b[4];
    double tIn = tanhRatio(e[0] * ladderInvSat_);
    double A = 1.0, B = 0.0;
    for (int i = 0; i < 4; ++i) {
        const double tOut = tanhRatio(e[static_cast<size_t>(i) + 1] * ladderInvSat_);
        const double d = 1.0 / (1.0 + g * tOut);
        a[i] = g * tIn * d;
        b[i] = z[static_cast<size_t>(i)] * d;
        A = a[i] * A;
        B = a[i] * B + b[i];
        tIn = tOut; // the next stage's input OTA sees this stage's output
    }

    const double u = (x * ladderComp_ + nextNoise() - ladderK_ * B) / (1.0 + ladderK_ * A);
    e[0] = u;
    double y = u, pole2 = 0.0;
    for (int i = 0; i < 4; ++i) {
        y = a[i] * y + b[i];
        z[static_cast<size_t>(i)] = 2.0 * y - z[static_cast<size_t>(i)];
        e[static_cast<size_t>(i) + 1] = y;
        if (i == 1)
            pole2 = y;
    }
    return tapPole2 ? pole2 : y;
}

double FilterSlot::semTick(Chan& c, double x, int type) noexcept {
    // Summer: hp = x - k*bp - lp. Integrators (OTA, tanh input): bp' = wc tanh(hp), lp' = wc tanh(bp).
    // With tanh(v) = v*T(v) (T from last sample) both trapezoidal integrators are linear,
    // bp = s1 + g1*hp, lp = s2 + g2*bp, and the summer loop solves in closed form (zero delay).
    auto& e = c.otaEst;
    const double g1 = g_ * tanhRatio(e[0] * semInvSat);
    const double g2 = g_ * tanhRatio(e[1] * semInvSat);
    double& s1 = c.svf1a;
    double& s2 = c.svf2a;
    const double hp = (x - s1 * (semK_ + g2) - s2) / (1.0 + g1 * (semK_ + g2));
    const double bp = s1 + g1 * hp;
    const double lp = s2 + g2 * bp;
    s1 = 2.0 * bp - s1;
    s2 = 2.0 * lp - s2;
    e[0] = hp;
    e[1] = bp;

    switch (type) {
    case FilterSemHp: return hp;
    case FilterSemBp: return bp * semK0; // unity at zero resonance, rises with Q
    case FilterSemNotch: return lp + hp;
    default: return lp;
    }
}

double FilterSlot::onePoleLp(double x, double& z) const noexcept {
    const double v = (x - z) * G_;
    const double lp = v + z;
    z = lp + v;
    return lp;
}

void FilterSlot::updateCoefficients(int type, double cutoffHz, double res) noexcept {
    cutoffHz = std::clamp(cutoffHz, 10.0, 0.45 * fs_); // same range whether oversampled or not
    g_ = std::tan(kPi * cutoffHz / rate_);
    G_ = g_ / (1.0 + g_);

    switch (type) {
    case FilterJunoLp: ladderK_ = 4.15 * res; break; // > 4: self-oscillates, the tanh sets the amplitude
    case FilterJunoHp:
        setSvf(svfA_, g_, resonantK(1.0, res * 0.85));
        humpGain_ = 2.0 * res;
        break;
    case FilterLp12:
    case FilterBp12:
    case FilterHp12: setSvf(svfA_, g_, resonantK(kButter2, res)); break;
    case FilterLp18:
    case FilterBp18:
    case FilterHp18: setSvf(svfA_, g_, resonantK(kButter3, res)); break;
    case FilterLp24:
    case FilterHp24:
        setSvf(svfA_, g_, kButter4lo);
        setSvf(svfB_, g_, resonantK(kButter4hi, res));
        break;
    case FilterBp24:
        setSvf(svfA_, g_, kButter2);
        setSvf(svfB_, g_, resonantK(kButter2, res));
        break;
    case FilterJp4Lp:
        ladderK_ = jp4MaxK * res;
        ladderComp_ = 1.0 + 0.2 * ladderK_; // BA662 ladder: bass thins out as resonance rises
        ladderInvSat_ = 1.0 / 1.2;          // hot stages: gritty
        break;
    case FilterJp8Lp12:
    case FilterJp8Lp24:
        ladderK_ = jp8MaxK * res;
        ladderComp_ = 1.0 + 0.45 * ladderK_; // resonance compensation path keeps the low end
        ladderInvSat_ = 1.0 / 1.8;           // buffered IR3109 stages: cleaner
        break;
    case FilterSemLp:
    case FilterSemBp:
    case FilterSemNotch:
    case FilterSemHp: semK_ = semK0 * std::pow(semKMin / semK0, res); break; // damping pot: even feel across its travel
    case FilterJp6Lp:
    case FilterJp6Bp:
    case FilterJp6Hp: {
        const double k = jp6K0 + (jp6KMin - jp6K0) * res;
        setSvf(svfA_, g_, k);
        setSvf(svfB_, g_, k);
        jp6InvSat_ = 1.0 / 1.5;
        break;
    }
    case FilterMs20Lp:
    case FilterMs20Hp: ms20K_ = ms20MaxK * res; break;
    case FilterMoogLp24:
    case FilterMoogLp12:
    case FilterMoogBp:
    case FilterMoogHp: {
        moogK_ = moogMaxK * res;
        moogComp_ = 1.0 + moogBassComp * moogK_;
        // Past k = 4 the ladder oscillates and the stage tanhs pull its pitch flat (measured:
        // 24 cents at k = 4.25, 43 at 4.5, the same at every cutoff). Pre-sharpen to match, so
        // the self-oscillation tracks the cutoff / keyboard. Below k = 4 the prewarp is exact.
        if (const double over = moogK_ - 4.0; over > 0.0) {
            const double cents = over * (106.4 - 41.6 * over);
            g_ = std::tan(kPi * std::min(cutoffHz * std::exp2(cents / 1200.0), 0.47 * rate_) / rate_);
            G_ = g_ / (1.0 + g_);
        }
        break;
    }
    case FilterSteinerLp:
    case FilterSteinerBp:
    case FilterSteinerHp:
        steinerK_ = steinerMaxK * res;
        // Past the edge (2 / clip slope at 0 = 2.03) the scream's amplitude grows and the bridge
        // saturation pulls it flat (measured: 23 cents at k = 2.12, 74 at 2.3, at every cutoff).
        if (const double over = steinerK_ - 2.03; over > 0.0) {
            const double cents = over * (258.0 + 60.0 * over);
            g_ = std::tan(kPi * std::min(cutoffHz * std::exp2(cents / 1200.0), 0.47 * rate_) / rate_);
            G_ = g_ / (1.0 + g_);
        }
        break;
    case FilterDisperser:
        dispA_ = (1.0 - g_) / (1.0 + g_);
        dispFb_ = 0.9 * res;
        break;
    case FilterCombPos:
    case FilterCombNeg:
    case FilterCombFf:
    case FilterDistComb:
        combDelay_ = std::clamp(rate_ / cutoffHz, 2.0, std::max(2.0, static_cast<double>(combMask_ - 4)));
        combFb_ = (type == FilterCombNeg ? -0.97 : type == FilterDistComb ? 1.05 : type == FilterCombFf ? 1.0 : 0.97) * res;
        break;
    case FilterNotch: setSvf(svfA_, g_, 2.0 - 1.9 * res); break;
    case FilterDualNotch:
    case FilterDualBp: {
        auto gAt = [&](double f) { return std::tan(kPi * std::clamp(f, 10.0, 0.45 * fs_) / rate_); };
        const double k = 2.0 - 1.85 * res;
        setSvf(svfA_, gAt(cutoffHz / 1.5), k);
        setSvf(svfB_, gAt(cutoffHz * 1.5), k);
        break;
    }
    case FilterFormantA:
    case FilterFormantI:
    case FilterFormantU: {
        const double s = cutoffHz / 1000.0;
        const double f1 = type == FilterFormantA ? 800.0 : type == FilterFormantI ? 270.0 : 325.0;
        const double f2 = type == FilterFormantA ? 1150.0 : type == FilterFormantI ? 2140.0 : 700.0;
        auto gAt = [&](double f) { return std::tan(kPi * std::clamp(f * s, 20.0, 0.45 * fs_) / rate_); };
        const double k = 0.5 - 0.42 * res;
        setSvf(svfA_, gAt(f1), k);
        setSvf(svfB_, gAt(f2), k);
        break;
    }
    case FilterSampleHold: shInc_ = std::min(1.0, cutoffHz / fs_); break;
    default: break;
    }
    if (isSid(type)) {
        const bool is6581 = type <= FilterSid6581Hp;
        const double want = cutoffHz / kSidW0ToHz;
        double w0 = 0.0;
        if (is6581) { // the register whose curve reaches the wanted cutoff, then what the chip really plays there
            const auto& t = sidTables();
            const auto it = std::lower_bound(t.hull.begin(), t.hull.end(), want);
            const auto fc = static_cast<size_t>(std::clamp<std::ptrdiff_t>(it - t.hull.begin(), 1, 2047));
            const double h0 = t.hull[fc - 1], h1 = t.hull[fc];
            const double f = h1 > h0 ? std::clamp((want - h0) / (h1 - h0), 0.0, 1.0) : 0.0;
            w0 = t.w0_6581[fc - 1] + (t.w0_6581[fc] - t.w0_6581[fc - 1]) * f;
        } else {
            w0 = std::min(want, 5.0 * 2047.0); // 8580: 5 x the register (up to ~12.4 kHz)
        }
        sidW0_ = w0 / 131072.0;
        sidInvQ_ = sidInvQ(is6581, res);
    }
}

double FilterSlot::nextNoise() noexcept {
    noiseState_ = noiseState_ * 1664525u + 1013904223u;
    return (static_cast<double>(noiseState_ >> 9) / 8388608.0 - 0.5) * noiseAmount_;
}

double FilterSlot::tick(Chan& c, int channel, double x, int type) noexcept {
    double bp = 0, hp = 0;

    switch (type) {
    case FilterJunoLp: {
        // Solve the zero-delay feedback loop linearly, then limit the ladder input (OTA tanh)
        auto& z = c.ladder;
        const double G = G_;
        const double s = 1.0 / (1.0 + g_);
        const double S = (((z[0] * G + z[1]) * G + z[2]) * G + z[3]) * s; // G^3 b0 + G^2 b1 + G b2 + b3, b = z/(1+g)
        const double G4 = G * G * G * G;
        // tiny noise lets the resonance start oscillating on its own, like the real thing
        const double noise = nextNoise();
        const double comp = 1.0 + 0.5 * ladderK_; // Juno-style passband loss compensation
        double u = (x * comp + noise - ladderK_ * S) / (1.0 + ladderK_ * G4);
        u = std::tanh(u);
        double y = u;
        for (auto& stage : z)
            y = onePoleLp(y, stage);
        return y;
    }
    case FilterJunoHp: {
        const double hp1 = x - onePoleLp(x, c.onePole);
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        return hp1 + humpGain_ * svfA_.k * bp;
    }
    case FilterLp12: return svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
    case FilterLp18: return onePoleLp(svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp), c.onePole);
    case FilterLp24: return svfTick(svfB_, svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp), c.svf1b, c.svf2b, bp, hp);

    case FilterBp12: svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp); return svfA_.k * bp;
    case FilterBp18: svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp); return onePoleLp(svfA_.k * bp, c.onePole);
    case FilterBp24: {
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double first = svfA_.k * bp;
        svfTick(svfB_, first, c.svf1b, c.svf2b, bp, hp);
        return svfB_.k * bp;
    }

    case FilterHp12: svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp); return hp;
    case FilterHp18: {
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double h = hp;
        return h - onePoleLp(h, c.onePole);
    }
    case FilterHp24: {
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double first = hp;
        svfTick(svfB_, first, c.svf1b, c.svf2b, bp, hp);
        return hp;
    }
    case FilterJp4Lp: return otaLadderTick(c, x, false);
    case FilterJp8Lp12: return otaLadderTick(c, x, true);
    case FilterJp8Lp24: return otaLadderTick(c, x, false);

    case FilterSemLp:
    case FilterSemBp:
    case FilterSemNotch:
    case FilterSemHp: return semTick(c, x, type);

    case FilterJp6Lp:
    case FilterJp6Bp:
    case FilterJp6Hp: {
        // Each section's input OTA limits the signal (keeps the doubled resonance in check)
        const double inv = jp6InvSat_;
        const double lp1 = svfTick(svfA_, std::tanh(x * inv) / inv, c.svf1a, c.svf2a, bp, hp);
        const double first = type == FilterJp6Hp ? hp : lp1;
        const double lp2 = svfTick(svfB_, std::tanh(first * inv) / inv, c.svf1b, c.svf2b, bp, hp);
        return type == FilterJp6Lp ? lp2 : hp;
    }
    case FilterMs20Lp: return ms20Tick(c, x, false);
    case FilterMs20Hp: return ms20Tick(c, x, true);
    case FilterMoogLp24:
    case FilterMoogLp12:
    case FilterMoogBp:
    case FilterMoogHp: return moogTick(c, x, type);
    case FilterSteinerLp:
    case FilterSteinerBp:
    case FilterSteinerHp: return steinerTick(c, x, type);
    case FilterDisperser: return disperserTick(c, x);
    case FilterCombPos:
    case FilterCombNeg:
    case FilterCombFf:
    case FilterDistComb: return combTick(c, channel, x, type);
    case FilterNotch:
    case FilterDualBp:
    case FilterDualNotch:
    case FilterFormantA:
    case FilterFormantI:
    case FilterFormantU:
    case FilterSampleHold: return miscTick(c, x, type);
    case FilterSid6581Lp:
    case FilterSid6581Bp:
    case FilterSid6581Hp:
    case FilterSid8580Lp:
    case FilterSid8580Bp:
    case FilterSid8580Hp: return sidTick(c, x, type);
    default: return x;
    }
}

// The chip filter, as hellkitty's Filter64 (sidnificant/filter.h, after reDIP-SID by Dag Lem): two integrators
// and the summing stage, clocked at 1 MHz (several cycles per sample), in units where the pass band is 1.
double FilterSlot::sidTick(Chan& c, double x, int type) noexcept {
    c.sidClock += 1.0e6 / rate_;
    while (c.sidClock >= 1.0) {
        c.sidClock -= 1.0;
        c.sidLp -= sidW0_ * c.sidBp;
        c.sidBp -= sidW0_ * c.sidHp;
        c.sidHp = (-(c.sidLp * 128.0 + x) * 8.0 + sidInvQ_ * c.sidBp) / 1024.0;
    }
    // The node, gained so the pass band is 1 (the chip's LP settles at -x / 128), then the mixer's clip: 8x the
    // full-scale voice (+18 dB; the 6581's mixer sits off centre by its DC bias, so it clips one side first)
    const int mode = (type - FilterSid6581Lp) % 3;
    const double node = mode == 0 ? c.sidLp : mode == 1 ? c.sidBp : c.sidHp;
    const double bias = type <= FilterSid6581Hp ? -0.111 : 0.0;
    return std::clamp(-128.0 * node + bias, -8.0, 8.0) - bias;
}

double FilterSlot::combTick(Chan& c, int channel, double x, int type) noexcept {
    float* line = combLine_[static_cast<size_t>(channel)];
    if (line == nullptr)
        return x; // no delay line lent: pass through
    const int mask = combMask_;
    const double rp = static_cast<double>(c.wpos) - combDelay_;
    const double fl = std::floor(rp);
    const double frac = rp - fl;
    const int i0 = static_cast<int>(fl) & mask;
    const double d = line[i0] * (1.0 - frac) + line[(i0 + 1) & mask] * frac;
    double y, store;
    switch (type) {
    case FilterCombFf:
        y = (x + combFb_ * d) / (1.0 + 0.5 * combFb_);
        store = x;
        break;
    case FilterDistComb: {
        c.lpState += 0.35 * (d - c.lpState); // damping in the loop
        y = fastTanh(x + combFb_ * c.lpState);
        store = y;
        break;
    }
    default:
        y = x + combFb_ * d;
        store = y;
        y /= (1.0 + 0.5 * std::abs(combFb_));
        break;
    }
    line[c.wpos] = static_cast<float>(store);
    c.wpos = (c.wpos + 1) & mask;
    return y;
}

double FilterSlot::miscTick(Chan& c, double x, int type) noexcept {
    double bp, hp;
    switch (type) {
    case FilterNotch: {
        const double lp = svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        return lp + hp;
    }
    case FilterDualNotch: {
        double lp = svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double first = lp + hp;
        lp = svfTick(svfB_, first, c.svf1b, c.svf2b, bp, hp);
        return lp + hp;
    }
    case FilterDualBp: {
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double a = bp * svfA_.k;
        svfTick(svfB_, x, c.svf1b, c.svf2b, bp, hp);
        return 0.7 * (a + bp * svfB_.k);
    }
    case FilterSampleHold:
        c.shPhase += shInc_;
        if (c.shPhase >= 1.0) {
            c.shPhase -= 1.0;
            c.shHold = x;
        }
        return c.shHold;
    default: { // formants: two band-passes, the second a little quieter
        svfTick(svfA_, x, c.svf1a, c.svf2a, bp, hp);
        const double a = bp * svfA_.k;
        svfTick(svfB_, x, c.svf1b, c.svf2b, bp, hp);
        return a + 0.7 * bp * svfB_.k;
    }
    }
}

double FilterSlot::disperserTick(Chan& c, double x) noexcept {
    double v = x + dispFb_ * c.dispLast;
    for (int k = 0; k < dispPoles_; ++k) {
        const auto ks = static_cast<size_t>(k);
        const double y = dispA_ * (v + c.dispY[ks]) - c.dispX[ks];
        c.dispX[ks] = v;
        c.dispY[ks] = y;
        v = y;
    }
    c.dispLast = v;
    return v;
}

double FilterSlot::oversampledTick(int ch, float x, int type) noexcept {
    auto& h = halfbands_[static_cast<size_t>(ch)];
    auto& c = chans_[static_cast<size_t>(ch)];
    double a, b;
    h.up(x, a, b);
    a = tick(c, ch, driveSample(static_cast<float>(a), driveGain_, makeup_), type);
    b = tick(c, ch, driveSample(static_cast<float>(b), driveGain_, makeup_), type);
    return h.down(a, b);
}

void FilterSlot::process(const FilterSettings& p, float* l, float* r, int numSamples, float midiNote) noexcept {
    const int type = std::clamp(p.type, 0, kNumFilterTypes - 1);
    const double targetLog2 = std::log2(std::max(10.0f, p.cutoff));
    const double targetRes = std::clamp(static_cast<double>(p.res), 0.0, 1.0);
    const double keyOct = static_cast<double>(p.keyTrack) * (static_cast<double>(midiNote) - 60.0) / 12.0;
    const float targetDrive = std::clamp(p.drive, 0.0f, 1.0f);
    const double targetModOct = static_cast<double>(p.cutoffModOct);

    if (!primed_) {
        modOct_ = targetModOct;
        smoothedLog2Hz_ = targetLog2;
        smoothedRes_ = targetRes;
        smoothedDrive_ = targetDrive;
        controlCountdown_ = 0;
        primed_ = true;
    }

    // Oversample whatever saturates: the nonlinear types, or any type with drive engaged
    if (!oversampling_ && oversamplingAllowed_ && (isNonlinear(type) || targetDrive > 0.0f || smoothedDrive_ > 0.0f)) {
        oversampling_ = true;
        rate_ = 2.0 * fs_;
        for (auto& h : halfbands_)
            h.reset();
        controlCountdown_ = 0; // recompute coefficients for the new rate right away
    }

    // Modulation (envelopes, LFOs) steps once per block: ramp it straight across the block, in octaves,
    // instead of through the knob glide, so a snappy envelope opens the filter as fast as it moves
    const double modFrom = modOct_;
    const double modSpan = targetModOct - modFrom;
    const double invN = numSamples > 0 ? 1.0 / numSamples : 0.0;
    for (int i = 0; i < numSamples; ++i) {
        if (--controlCountdown_ < 0) {
            controlCountdown_ = kControlInterval - 1;
            const double modOct = modFrom + modSpan * std::min(1.0, static_cast<double>(i + kControlInterval) * invN);
            smoothedLog2Hz_ += (targetLog2 - smoothedLog2Hz_) * cutoffCoeff_;
            smoothedRes_ += (targetRes - smoothedRes_) * smoothCoeff_;
            smoothedDrive_ += (targetDrive - smoothedDrive_) * static_cast<float>(smoothCoeff_);
            driveGain_ = 1.0f + 9.0f * smoothedDrive_;
            makeup_ = 1.0f / std::sqrt(driveGain_); // small signals gain sqrt(driveGain): up to +10 dB
            updateCoefficients(type, std::exp2(smoothedLog2Hz_ + modOct + keyOct), smoothedRes_);
        }

        if (oversampling_) {
            l[i] = static_cast<float>(oversampledTick(0, l[i], type));
            if (r != nullptr)
                r[i] = static_cast<float>(oversampledTick(1, r[i], type));
        } else {
            l[i] = static_cast<float>(tick(chans_[0], 0, driveSample(l[i], driveGain_, makeup_), type));
            if (r != nullptr)
                r[i] = static_cast<float>(tick(chans_[1], 1, driveSample(r[i], driveGain_, makeup_), type));
        }
    }
    modOct_ = targetModOct;
}

void FilterSlot::impulseResponse(const FilterSettings& p, double sampleRate, float* out, int numSamples) {
    auto f = std::make_unique<FilterSlot>(); // big (Disperser states): keep it off the stack
    f->prepare(sampleRate);
    f->noiseAmount_ = 0.0;
    constexpr int kCombMask = 16383; // > the longest comb delay (cutoff floor 10 Hz at 48 kHz is 4800 samples)
    std::vector<float> combs(2 * (kCombMask + 1), 0.0f);
    f->setCombLines(combs.data(), combs.data() + kCombMask + 1, kCombMask);

    auto q = p;
    q.type = std::clamp(q.type, 0, kNumFilterTypes - 1);
    q.keyTrack = 0.0f;
    q.res = std::min(q.res, 0.97f);
    if (const double kMax = ladderMaxK(q.type); kMax > 0.0)
        q.res = std::min(q.res, static_cast<float>(3.8 / kMax));
    if (q.type == FilterMs20Lp || q.type == FilterMs20Hp) // linear core rings forever at k = 2
        q.res = std::min(q.res, static_cast<float>(1.95 / ms20MaxK));
    if (isMoog(q.type)) // linear ladder rings forever at k = 4
        q.res = std::min(q.res, static_cast<float>(3.8 / moogMaxK));
    if (isSteiner(q.type)) // linear core rings forever at k = 2
        q.res = std::min(q.res, static_cast<float>(1.95 / steinerMaxK));

    constexpr float amp = 1.0e-4f; // small signal: drive and the ladders' tanh stay linear
    std::fill(out, out + numSamples, 0.0f);
    if (numSamples <= 0)
        return;
    out[0] = amp;
    f->process(q, out, nullptr, numSamples, 60.0f);
    for (int i = 0; i < numSamples; ++i)
        out[i] /= amp;
}

} // namespace moder
