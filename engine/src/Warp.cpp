#include "moder/Warp.h"

#include <complex>

namespace moder {

namespace {

// Deterministic per-partial noise in -1..1 (the same partial always gets the same value).
double partialNoise(int h) {
    std::uint64_t x = 0x9E3779B97F4A7C15ULL * static_cast<std::uint64_t>(h + 1);
    x ^= x >> 31;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 29;
    return static_cast<double>(x >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}

void applySpectral(WarpMode mode, float amount, float second, Harmonics& c) {
    const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
    const double b = std::clamp(static_cast<double>(second), 0.0, 1.0);
    const int top = static_cast<int>(c.size()) - 1;
    for (int h = 1; h <= top; ++h) {
        auto& v = c[static_cast<size_t>(h)];
        switch (mode) {
        case WarpMode::Hollow: // thin out the even (b < 0.5) or the odd partials
            if ((b < 0.5) == (h % 2 == 0))
                v *= 1.0 - a;
            break;
        case WarpMode::Tilt: v *= std::pow(static_cast<double>(h), (2.0 * a - 1.0) * 1.5); break;
        case WarpMode::Formant: { // a resonant peak that moves up the spectrum
            const double fc = 1.0 + a * 40.0, sigma = 0.15 + 0.6 * b;
            const double x = std::log(static_cast<double>(h) / fc) / sigma;
            v *= 1.0 + 6.0 * std::exp(-0.5 * x * x);
            break;
        }
        case WarpMode::Scramble: // rotate every partial's phase by a fixed random amount
            v *= std::polar(1.0, a * std::numbers::pi * partialNoise(h));
            break;
        case WarpMode::Comb: { // notches at multiples of a spacing
            const double spacing = 2.0 + 14.0 * b;
            v *= 1.0 - a * (0.5 + 0.5 * std::cos(2.0 * std::numbers::pi * h / spacing));
            break;
        }
        default: break;
        }
    }
}

} // namespace

void applySpectralStage(WarpMode mode, float amount, float second, Harmonics& c) { applySpectral(mode, amount, second, c); }

std::vector<float> sampleCycle(const Wavetable& src, float index, float pulseWidth, int n) {
    std::vector<float> cycle(static_cast<size_t>(n), 0.0f);
    if (src.frames.empty())
        return cycle;
    const int frames = src.numFrames();
    const float pos = std::clamp(index, 0.0f, 1.0f) * static_cast<float>(frames - 1);
    const int fa = static_cast<int>(pos);
    const int fb = std::min(fa + 1, frames - 1);
    const float mix = pos - static_cast<float>(fa);
    const auto& la = src.frames[static_cast<size_t>(fa)].level(0);
    const auto& lb = src.frames[static_cast<size_t>(fb)].level(0);
    auto read = [&](double p) {
        const float va = la.read(p);
        return mix > 0.0f ? va + (lb.read(p) - va) * mix : va;
    };
    for (int i = 0; i < n; ++i) {
        const double p = static_cast<double>(i) / n;
        float v = read(p);
        if (pulseWidth > 0.0f) {
            double p2 = p + static_cast<double>(pulseWidth);
            v -= read(p2 - std::floor(p2));
        }
        cycle[static_cast<size_t>(i)] = v;
    }
    return cycle;
}

std::shared_ptr<Wavetable> bakeSpectral(const Wavetable& src, float index, float pulseWidth, const WarpStack& ws) {
    if (src.frames.empty())
        return nullptr;

    constexpr int kCycle = 4096;
    constexpr int kPartials = Wavetable::kMaxHarmonics;

    const auto cycle = sampleCycle(src, index, pulseWidth, kCycle);
    float peak = 0.0f;
    for (float v : cycle)
        peak = std::max(peak, std::abs(v));

    auto harmonics = analyseCycle(cycle.data(), kCycle, kPartials);
    for (size_t i = 0; i < ws.mode.size(); ++i)
        if (warpKind(ws.mode[i]) == WarpKind::Spectral)
            applySpectral(ws.mode[i], ws.amount[i], ws.second[i], harmonics);

    auto table = std::make_shared<Wavetable>();
    table->name = src.name;
    table->frames.resize(1);
    table->frames[0].build(harmonics, 0.0f); // normalised to peak 1 ...
    table->frames[0].scale(peak);            // ... then back to the source's level
    return table;
}

} // namespace moder
