#include "moder/Sculpt.h"

#include "moder/Fft.h"
#include "moder/Warp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>

namespace moder {

namespace {

constexpr int kPartials = kCustomCycleSize / 2 - 1; // 1023

// Deterministic per-partial value in -1..1 (the same partial and salt always give the same value).
double partialNoise(int h, std::uint32_t salt) {
    std::uint64_t x = 0x9E3779B97F4A7C15ULL * (static_cast<std::uint64_t>(h) + 1 + (static_cast<std::uint64_t>(salt) << 20));
    x ^= x >> 31;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 29;
    return static_cast<double>(x >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}

Harmonics fitSize(Harmonics h) {
    h.resize(static_cast<size_t>(Wavetable::kMaxHarmonics) + 1, std::complex<double>{});
    h[0] = 0.0;
    return h;
}

double energy(const Harmonics& h) {
    double e = 0.0;
    for (size_t i = 1; i < h.size(); ++i)
        e += std::norm(h[i]);
    return e;
}

// Per-sample waveshaping on a cycle, then back to partials.
template <class F>
Harmonics shapeInTime(const Harmonics& h, F&& f) {
    auto cycle = harmonicsToCycle(h);
    for (auto& v : cycle)
        v = f(v);
    return cycle.empty() ? h : cycleToHarmonics(cycle);
}

} // namespace

Harmonics cycleToHarmonics(const std::vector<float>& cycle) {
    if (cycle.size() < 8)
        return Harmonics(2);
    auto h = analyseCycle(cycle.data(), static_cast<int>(cycle.size()), kPartials);
    h.resize(static_cast<size_t>(kPartials) + 1, std::complex<double>{});
    h[0] = 0.0;
    return h;
}

std::vector<float> harmonicsToCycle(const Harmonics& h, int n, bool normalise) {
    static const Fft fft(kCustomCycleSize);
    std::vector<float> out(static_cast<size_t>(n), 0.0f);
    if (n != kCustomCycleSize)
        return out;
    std::vector<std::complex<double>> spec(static_cast<size_t>(n));
    const int top = std::min(static_cast<int>(h.size()) - 1, n / 2 - 1);
    for (int k = 1; k <= top; ++k) {
        spec[static_cast<size_t>(k)] = h[static_cast<size_t>(k)];
        spec[static_cast<size_t>(n - k)] = std::conj(h[static_cast<size_t>(k)]);
    }
    fft.inverse(spec.data());
    double peak = 0.0;
    for (int i = 0; i < n; ++i)
        peak = std::max(peak, std::abs(spec[static_cast<size_t>(i)].real()));
    const double g = !normalise ? 1.0 : peak > 1e-12 ? 1.0 / peak : 0.0;
    for (int i = 0; i < n; ++i)
        out[static_cast<size_t>(i)] = static_cast<float>(spec[static_cast<size_t>(i)].real() * g);
    return out;
}

Harmonics applyMoods(const Harmonics& base, const Moods& m) {
    bool any = false;
    for (float v : m)
        any = any || std::abs(v) > 1e-4f;
    if (!any)
        return base;

    Harmonics h = base;
    const int top = static_cast<int>(h.size()) - 1;
    const double bright = m[0], hollow = m[1], gritty = m[2], warm = m[3], nasal = m[4];
    for (int k = 1; k <= top; ++k) {
        const double kd = static_cast<double>(k);
        double gain = 1.0, phase = 0.0;

        gain *= std::pow(kd, 1.2 * bright); // BRIGHT: tilt the whole spectrum

        if (hollow > 0.0) // HOLLOW: + thins the even partials, - the odd ones
            gain *= (k % 2 == 0) ? 1.0 - 0.95 * hollow : 1.0;
        else if (hollow < 0.0)
            gain *= (k % 2 == 1) ? 1.0 + 0.95 * hollow : 1.0;

        if (gritty > 0.0) { // GRITTY: + roughens magnitudes and phases, - smooths the top
            if (k >= 2)
                gain *= std::max(0.0, 1.0 + gritty * 1.6 * partialNoise(k, 7));
            phase += gritty * 0.9 * std::numbers::pi * partialNoise(k, 13) * std::min(1.0, kd / 8.0);
        } else if (gritty < 0.0) {
            gain /= 1.0 + (-gritty) * 0.25 * kd;
        }

        if (warm > 0.0) // WARM: + fat lows, soft top; - thin lows
            gain *= std::exp(-warm * 0.1 * std::max(0.0, kd - 3.0)) * (1.0 + warm * 0.8 * std::exp(-(kd - 1.0) / 2.5));
        else if (warm < 0.0)
            gain *= 1.0 - (-warm) * 0.9 * std::exp(-(kd - 1.0) / 2.5);

        {   // NASAL: + a vowel-like peak, - a notch, around partial 8
            const double x = std::log(kd / 8.0) / 0.3;
            const double e = std::exp(-0.5 * x * x);
            gain *= nasal > 0.0 ? 1.0 + 5.0 * nasal * e : 1.0 + 0.9 * nasal * e;
        }

        h[static_cast<size_t>(k)] *= std::polar(gain, phase);
    }

    const double fat = m[5]; // FAT: + saturate, - sharpen the peaks
    if (fat > 1e-4f) {
        const double drive = 1.0 + 5.0 * fat, norm = std::tanh(drive);
        h = shapeInTime(h, [&](float v) { return static_cast<float>(std::tanh(drive * v) / norm); });
    } else if (fat < -1e-4f) {
        const double p = 1.0 + (-fat) * 1.2;
        h = shapeInTime(h, [&](float v) { return static_cast<float>(std::copysign(std::pow(std::abs(v), p), v)); });
    }
    return h;
}

Harmonics pluck(const Harmonics& base, float position, float amount) {
    Harmonics h = base;
    const double a = std::clamp(static_cast<double>(amount), 0.0, 1.0);
    const double x = std::clamp(static_cast<double>(position), 0.0, 1.0);
    for (size_t k = 1; k < h.size(); ++k)
        h[k] *= (1.0 - a) + a * std::abs(std::sin(std::numbers::pi * static_cast<double>(k) * x));
    return h;
}

Harmonics mutate(const Harmonics& base, std::uint32_t seed, float wildness) {
    std::mt19937 rng(seed * 2654435761u + 12345u);
    auto uni = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    const double w = std::clamp(static_cast<double>(wildness), 0.0, 1.0);

    Harmonics h = base;
    const int ops = 1 + (uni(0, 1) < w ? 1 : 0) + (uni(0, 1) < w * w ? 1 : 0);
    for (int i = 0; i < ops; ++i) {
        switch (std::uniform_int_distribution<int>(0, 8)(rng)) {
        case 0: applySpectralStage(WarpMode::Hollow, static_cast<float>(uni(0.4, 0.4 + 0.55 * w + 0.05)), static_cast<float>(uni(0, 1)), h); break;
        case 1: applySpectralStage(WarpMode::Tilt, static_cast<float>(0.5 + (uni(0, 1) < 0.5 ? -1 : 1) * uni(0.15, 0.15 + 0.35 * w)), 0.5f, h); break;
        case 2: applySpectralStage(WarpMode::Formant, static_cast<float>(uni(0.02, 0.35)), static_cast<float>(uni(0.1, 0.7)), h); break;
        case 3: applySpectralStage(WarpMode::Scramble, static_cast<float>(0.15 + 0.85 * w * uni(0.3, 1)), 0.5f, h); break;
        case 4: applySpectralStage(WarpMode::Comb, static_cast<float>(uni(0.4, 1.0)), static_cast<float>(uni(0, 1)), h); break;
        case 5: { // partial jitter: re-roll every partial's level a little
            const auto salt = static_cast<std::uint32_t>(rng() & 0xFFFF);
            for (size_t k = 2; k < h.size(); ++k)
                h[k] *= std::max(0.0, 1.0 + (0.4 + 1.2 * w) * partialNoise(static_cast<int>(k), salt));
            break;
        }
        case 6: { // fold
            const double g = 1.5 + 4.0 * w * uni(0.4, 1.0);
            h = shapeInTime(h, [&](float v) { return static_cast<float>(std::sin(g * v * std::numbers::pi * 0.5)); });
            break;
        }
        case 7: { // bend the phase: squeeze the cycle to one side
            const double gamma = std::exp((uni(0, 1) < 0.5 ? -1.0 : 1.0) * uni(0.2, 0.3 + 0.9 * w));
            auto cycle = harmonicsToCycle(h);
            const auto n = cycle.size();
            std::vector<float> out(n);
            for (size_t j = 0; j < n; ++j) {
                const double pos = std::pow(static_cast<double>(j) / static_cast<double>(n), gamma) * static_cast<double>(n);
                const size_t i0 = static_cast<size_t>(pos) % n, i1 = (i0 + 1) % n;
                const float f = static_cast<float>(pos - std::floor(pos));
                out[j] = cycle[i0] + (cycle[i1] - cycle[i0]) * f;
            }
            h = cycleToHarmonics(out);
            break;
        }
        default: { // an octave of the wave stacked on itself: add partial 2h as a copy of h
            const double amt = uni(0.3, 0.3 + 0.7 * w);
            Harmonics t = h;
            for (size_t k = 1; 2 * k < t.size(); ++k)
                t[2 * k] += amt * h[k];
            h = std::move(t);
            break;
        }
        }
    }
    if (energy(h) < 1e-9 * std::max(energy(base), 1e-12))
        return base; // a mutation that ate the whole sound is not a mutation
    return h;
}

Harmonics crossBreed(const Harmonics& a, const Harmonics& b, std::uint32_t seed) {
    std::mt19937 rng(seed * 2246822519u + 99u);
    const size_t n = std::min(a.size(), b.size());
    Harmonics out(n);
    size_t k = 1;
    bool fromB = (rng() & 1u) != 0;
    while (k < n) {
        const size_t width = 2 + rng() % 5;
        for (size_t j = 0; j < width && k < n; ++j, ++k)
            out[k] = fromB ? b[k] : a[k];
        fromB = !fromB;
    }
    // keep the fundamental honest: a blend of both parents so the child never loses its pitch
    if (n > 1)
        out[1] = 0.5 * (a[1] + b[1]);
    return out;
}

std::shared_ptr<Wavetable> buildCustomTable(const std::vector<Harmonics>& frames) {
    if (frames.empty())
        return nullptr;
    auto table = std::make_shared<Wavetable>();
    table->name = "Custom";
    table->frames.resize(frames.size());
    for (size_t i = 0; i < frames.size(); ++i)
        table->frames[i].build(fitSize(frames[i]), 0.0f);
    return table;
}

std::shared_ptr<Wavetable> buildCustomTable(const Harmonics& h) {
    return buildCustomTable(std::vector<Harmonics>{h});
}

std::vector<Harmonics> morphPath(const std::vector<Harmonics>& keys, int n) {
    std::vector<Harmonics> out;
    if (keys.empty() || n < 1)
        return out;
    for (int i = 0; i < n; ++i) {
        const double pos = n > 1 ? static_cast<double>(i) / (n - 1) * static_cast<double>(keys.size() - 1) : 0.0;
        const size_t a = std::min(static_cast<size_t>(pos), keys.size() - 1), b = std::min(a + 1, keys.size() - 1);
        const double t = pos - static_cast<double>(a);
        Harmonics h(std::max(keys[a].size(), keys[b].size()));
        for (size_t k = 1; k < h.size(); ++k) {
            const auto va = k < keys[a].size() ? keys[a][k] : std::complex<double>{};
            const auto vb = k < keys[b].size() ? keys[b][k] : std::complex<double>{};
            h[k] = va + (vb - va) * t;
        }
        out.push_back(std::move(h));
    }
    return out;
}

} // namespace moder
