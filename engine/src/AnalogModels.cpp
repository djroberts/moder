#include "moder/AnalogModels.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <mutex>
#include <numbers>
#include <thread>

namespace moder {

namespace {

constexpr int kDrawSize = 1 << 14; // 16384-point drawing of one cycle
constexpr double pi = std::numbers::pi;
constexpr int kNumModels = static_cast<int>(AnalogModel::Count);
constexpr int kNumShapes = static_cast<int>(AnalogShape::Count);

// Partials a band keeps: up to ~24 kHz at the band's lowest pitch (more could never be audible).
int bandHarmonics(int b) {
    return std::clamp(static_cast<int>(24000.0 / AnalogTable::bandHz(b)), 1, Wavetable::kMaxHarmonics);
}

// Saw flyback length as a fraction of the cycle - grows with pitch.
double resetFraction(const ShapeModel& m, double hz) { return std::clamp(double(m.resetUs) * 1.0e-6 * hz, 0.0, 0.45); }

// Saw ramp core: rises -1 -> +1, flyback at the start of the cycle (phase 0).
double drawSaw(const ShapeModel& m, double hz, double t, bool linearCore) {
    if (linearCore)
        return 2.0 * t - 1.0;

    const double r = resetFraction(m, hz);
    if (t < r) // capacitor discharge: smooth fall from +1 to -1
        return std::cos(pi * t / r);

    const double u = (t - r) / (1.0 - r);

    // Exponential charge (leakage): curvature grows with the period for VCOs, constant for DCOs
    const double c = std::clamp(double(m.rampCurve) * std::pow(kModelRefHz / hz, double(m.curveTrack)), 0.0, 4.0);
    double v = c < 1.0e-4 ? 2.0 * u - 1.0 : -1.0 + 2.0 * (1.0 - std::exp(-c * u)) / (1.0 - std::exp(-c));

    if (m.spike > 0.0f) {
        const double w = std::max(double(m.spikeUs) * 1.0e-6 * hz, 1.0 / kDrawSize);
        v -= m.spike * std::exp(-(t - r) / w);
    }
    return v;
}

// Triangle: -1 at phase 0.75, +1 at 0.25 (ideal), with skew, reset notch at the peak, static peak
// rounding and shaper slew (a moving average whose width is a time -> rounding grows with pitch).
void drawTri(const ShapeModel& m, double hz, std::vector<double>& buf) {
    const double d = 0.5 + m.triSkew;
    const double k = m.triRound * 3.0;
    const double r = resetFraction(m, hz);
    const double peak = d - 0.25;

    for (int i = 0; i < kDrawSize; ++i) {
        const double t = double(i) / kDrawSize;
        const double u = std::fmod(t + 0.25, 1.0); // 0 at the trough
        double v = u < d ? -1.0 + 2.0 * u / d : 1.0 - 2.0 * (u - d) / (1.0 - d);

        if (m.triNotch > 0.0f && r > 0.0) {
            double x = t - peak;
            x -= std::round(x);
            if (std::abs(x) < 0.5 * r)
                v -= m.triNotch * std::cos(pi * x / r);
        }
        if (k > 1.0e-3)
            v = std::tanh(k * v) / std::tanh(k);
        buf[static_cast<size_t>(i)] = v;
    }

    const int w = static_cast<int>(std::lround(std::clamp(double(m.triSlewUs) * 1.0e-6 * hz, 0.0, 0.2) * kDrawSize));
    if (w > 1) {
        std::vector<double> prefix(static_cast<size_t>(kDrawSize) + 1, 0.0);
        for (int i = 0; i < kDrawSize; ++i)
            prefix[static_cast<size_t>(i) + 1] = prefix[static_cast<size_t>(i)] + buf[static_cast<size_t>(i)];
        const double total = prefix[static_cast<size_t>(kDrawSize)];
        auto sumTo = [&](int j) { // sum of buf[0 .. j), j may wrap either way
            const int wraps = j >= 0 ? j / kDrawSize : -((-j + kDrawSize - 1) / kDrawSize);
            return wraps * total + prefix[static_cast<size_t>(j - wraps * kDrawSize)];
        };
        std::vector<double> out(static_cast<size_t>(kDrawSize));
        const int half = w / 2;
        for (int i = 0; i < kDrawSize; ++i)
            out[static_cast<size_t>(i)] = (sumTo(i - half + w) - sumTo(i - half)) / w;
        buf.swap(out);
    }
}

// Sine shaped from the model's triangle, so it inherits notch and slew.
void drawSine(const ShapeModel& m, double hz, std::vector<double>& buf) {
    drawTri(m, hz, buf);
    for (auto& v : buf) {
        const double ideal = std::sin(pi * 0.5 * v);
        const double diffPair = std::tanh(1.8 * v) / std::tanh(1.8);
        v = (1.0 - m.sineShape) * ideal + m.sineShape * diffPair;
    }
}

// One band's partials: draw at hz (+ output saturation), analyse, then the coupling high-pass and
// buffer low-pass per partial.
Harmonics renderBand(const ShapeModel& m, AnalogShape shape, double hz, int maxHarmonic) {
    std::vector<double> buf(static_cast<size_t>(kDrawSize));
    switch (shape) {
    case AnalogShape::Saw:
    case AnalogShape::PulseSaw:
        for (int i = 0; i < kDrawSize; ++i)
            buf[static_cast<size_t>(i)] = drawSaw(m, hz, double(i) / kDrawSize, shape == AnalogShape::PulseSaw);
        break;
    case AnalogShape::Triangle: drawTri(m, hz, buf); break;
    case AnalogShape::Sine: drawSine(m, hz, buf); break;
    case AnalogShape::Count: break;
    }

    const bool saturate = m.drive > 0.0f && shape != AnalogShape::PulseSaw;
    const double k = 1.0 + 2.0 * m.drive;
    std::vector<float> samples(static_cast<size_t>(kDrawSize));
    for (size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(saturate ? std::tanh(k * buf[i]) / std::tanh(k) : buf[i]);

    auto c = analyseCycle(samples.data(), kDrawSize, maxHarmonic);
    for (size_t h = 1; h < c.size(); ++h) {
        const double f = double(h) * hz;
        if (m.couplingHz > 0.0f) {
            const std::complex<double> jw(0.0, f / m.couplingHz);
            c[h] *= jw / (1.0 + jw); // one-pole high-pass (AC coupling)
        }
        if (m.bufferLpHz > 0.0f)
            c[h] *= 1.0 / (1.0 + std::complex<double>(0.0, f / m.bufferLpHz)); // one-pole low-pass
    }
    return c;
}

double rmsOf(const Harmonics& c) {
    double s = 0.0;
    for (size_t h = 1; h < c.size(); ++h)
        s += 2.0 * std::norm(c[h]);
    return std::sqrt(s);
}

double rmsOf(const BandlimitedTable& t) {
    const auto& lvl = t.level(0);
    double s = 0.0;
    for (int i = 1; i <= lvl.size; ++i)
        s += double(lvl.data[static_cast<size_t>(i)]) * lvl.data[static_cast<size_t>(i)];
    return std::sqrt(s / lvl.size);
}

Waveform idealShape(AnalogShape s) {
    switch (s) {
    case AnalogShape::Triangle: return Waveform::Triangle;
    case AnalogShape::Sine: return Waveform::Sine;
    default: return Waveform::Saw;
    }
}

AnalogTable buildTable(AnalogModel model, AnalogShape shape) {
    const auto& m = kShapeModels[static_cast<size_t>(model)];
    AnalogTable t;
    t.name = m.name;
    t.bands.resize(AnalogTable::kBands);

    // Loudness match to the ideal shape at the reference pitch
    const int refBand = AnalogTable::bandFor(kModelRefHz).index;
    const auto ref = renderBand(m, shape, AnalogTable::bandHz(refBand), bandHarmonics(refBand));
    const double gain = rmsOf(builtinWavetable(idealShape(shape)).frames.front()) / std::max(1.0e-9, rmsOf(ref));

    for (int b = 0; b < AnalogTable::kBands; ++b) {
        const auto c = b == refBand ? ref : renderBand(m, shape, AnalogTable::bandHz(b), bandHarmonics(b));
        t.bands[static_cast<size_t>(b)].build(c, static_cast<float>(gain));
    }
    return t;
}

struct Tables {
    std::array<AnalogTable, static_cast<size_t>(kNumModels * kNumShapes)> t;
};

const Tables& tables() {
    static const Tables all = [] {
        builtinWavetable(Waveform::Saw); // initialise the built-ins before the threads use them
        Tables x;
        std::vector<std::thread> workers;
        for (int i = kNumShapes; i < kNumModels * kNumShapes; ++i) // model 0 (Ideal) uses the built-ins
            workers.emplace_back([&x, i] {
                x.t[static_cast<size_t>(i)] = buildTable(static_cast<AnalogModel>(i / kNumShapes),
                                                         static_cast<AnalogShape>(i % kNumShapes));
            });
        for (auto& w : workers)
            w.join();
        return x;
    }();
    return all;
}

} // namespace

const AnalogTable* analogTable(AnalogModel model, AnalogShape shape) {
    const int m = static_cast<int>(model), s = static_cast<int>(shape);
    if (m <= 0 || m >= kNumModels || s < 0 || s >= kNumShapes)
        return nullptr;
    return &tables().t[static_cast<size_t>(m * kNumShapes + s)];
}

void warmAnalogTables() { (void)tables(); }

} // namespace moder
