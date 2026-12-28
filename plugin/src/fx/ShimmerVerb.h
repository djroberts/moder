// Shimmer: lush modulated reverb with two pitch shifters in its feedback loop. Wet only.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// Input diffusion -> eight modulated, damped feedback lines (Hadamard mixed).
// The tank's output is fed through two independent granular pitch shifters
// (PITCH A / PITCH B, in semitones) and injected back into the tank, so every
// circulation climbs (or falls) another interval: the classic octave-up halo,
// or two intervals at once (octave + fifth) for a chord that blooms upwards.
// The shimmer path is band-limited and soft-limited so it never runs away.
class ShimmerCircuit
{
public:
    struct Settings
    {
        double decay = 6.0;      // seconds (T60 of the tank)
        double shimmer = 0.5;    // 0..1, amount of pitched signal fed back
        double pitchA = 12.0;    // semitones
        double pitchB = 7.0;     // semitones
        double tone = 9000.0;    // Hz, damping / shimmer low-pass
    };

    void setSettings (const Settings& s)
    {
        target.decay   = std::clamp (finite (s.decay, 6.0), 0.5, 60.0);
        target.shimmer = std::clamp (finite (s.shimmer, 0.5), 0.0, 1.0);
        target.pitchA  = std::clamp (finite (s.pitchA, 12.0), -24.0, 24.0);
        target.pitchB  = std::clamp (finite (s.pitchB, 7.0), -24.0, 24.0);
        target.tone    = std::clamp (finite (s.tone, 9000.0), 500.0, 20000.0);
    }

    void prepare (double rate)
    {
        sampleRate = std::isfinite (rate) && rate >= 8000.0 ? rate : 48000.0;
        for (size_t j = 0; j < lines; ++j)
            tank[j].prepare ((size_t) std::ceil (sampleRate * (baseSeconds[j] + modSeconds)) + 8);
        for (size_t ch = 0; ch < 2; ++ch)
            for (size_t k = 0; k < diffusionSeconds.size(); ++k)
                diffusers[ch][k].prepare ((size_t) std::ceil (sampleRate * diffusionSeconds[k] * (ch == 0 ? 1.0 : 1.117)) + 2);
        for (auto& s : shifters) s.prepare (sampleRate);
        slew = 1.0 - std::exp (-1.0 / (0.05 * sampleRate));
        reset();
    }

    void reset()
    {
        for (auto& l : tank) l.clear();
        for (auto& ch : diffusers) for (auto& d : ch) d.clear();
        for (auto& s : shifters) s.reset();
        damp = {}; shimLow = {}; shimHigh = {}; outLow = {};
        lastOut = {};
        current = target;
        for (size_t j = 0; j < lines; ++j) phase[j] = (double) ((j * 5) % lines) / lines;
    }

    void process (float* const* channels, int numChannels, int numSamples)
    {
        if (channels == nullptr || numChannels <= 0 || channels[0] == nullptr || tank[0].data.empty()) return;
        const bool stereo = numChannels > 1 && channels[1] != nullptr;
        const double hpShim = 1.0 - std::exp (-twoPi * 250.0 / sampleRate);
        const double hpOut  = 1.0 - std::exp (-twoPi * 30.0 / sampleRate);

        for (int i = 0; i < numSamples; ++i)
        {
            current.decay   += slew * (target.decay - current.decay);
            current.shimmer += slew * (target.shimmer - current.shimmer);
            current.tone    += slew * (target.tone - current.tone);
            // Pitches jump (stepped knobs): a glide would sweep audibly.
            current.pitchA = target.pitchA; current.pitchB = target.pitchB;
            const double lp = 1.0 - std::exp (-twoPi * std::min (current.tone, 0.45 * sampleRate) / sampleRate);

            // Shimmer path: the previous output, high-passed (no mud), low-passed
            // (no fizz), each side through its own shifter.
            std::array<double, 2> shim {};
            for (size_t ch = 0; ch < 2; ++ch)
            {
                shimLow[ch]  += hpShim * (lastOut[ch] - shimLow[ch]);
                shimHigh[ch] += lp * ((lastOut[ch] - shimLow[ch]) - shimHigh[ch]);
            }
            const double a = shifters[0].process (shimHigh[0], ratio (current.pitchA));
            const double b = shifters[1].process (shimHigh[1], ratio (current.pitchB));
            const double amount = 0.42 * current.shimmer;
            shim[0] = softLimit (amount * (0.8 * a + 0.2 * b));
            shim[1] = softLimit (amount * (0.2 * a + 0.8 * b));

            std::array<double, 2> in {};
            for (size_t ch = 0; ch < 2; ++ch)
            {
                double x = safe (stereo || ch == 0 ? channels[ch][i] : channels[0][i]);
                for (size_t k = 0; k < diffusionSeconds.size(); ++k)
                    x = diffusers[ch][k].allpass (x, k & 1 ? -0.62 : 0.62);
                in[ch] = x + shim[ch];
            }

            std::array<double, lines> y {};
            for (size_t j = 0; j < lines; ++j)
            {
                phase[j] += (0.11 + 0.037 * (double) j) / sampleRate;
                if (phase[j] >= 1.0) phase[j] -= 1.0;
                const double wobble = std::sin (twoPi * phase[j]);
                const double d = sampleRate * (baseSeconds[j] + 0.5 * modSeconds * (1.0 + wobble));
                double tap = tank[j].readCubic (d);
                damp[j] += lp * (tap - damp[j]);
                const double loop = d / sampleRate;
                y[j] = damp[j] * std::pow (10.0, -3.0 * loop / current.decay);
            }

            std::array<double, lines> m = y;
            for (size_t stride = 1; stride < lines; stride *= 2)
                for (size_t base = 0; base < lines; base += 2 * stride)
                    for (size_t k = 0; k < stride; ++k)
                    {
                        const double p = m[base + k], q = m[base + k + stride];
                        m[base + k] = p + q; m[base + k + stride] = p - q;
                    }
            // The shimmer loop adds gain; take as much out of the tank so the
            // total never exceeds unity (a downward shift keeps its energy in band).
            const double norm = (1.0 - 0.0 * current.shimmer) / std::sqrt ((double) lines);

            std::array<double, 2> out {};
            for (size_t j = 0; j < lines; ++j)
            {
                const double feed = m[(j * 3 + 1) % lines] * norm * (j & 1 ? -1.0 : 1.0);
                tank[j].push (std::clamp (safe (feed + 0.35 * in[j & 1]), -16.0, 16.0));
                out[0] += y[j] * (j & 2 ? -1.0 : 1.0);
                out[1] += y[j] * ((j ^ (j >> 2)) & 1 ? -1.0 : 1.0);
            }
            for (size_t ch = 0; ch < 2; ++ch)
            {
                out[ch] *= 0.45;
                lastOut[ch] = out[ch];
                outLow[ch] += hpOut * (out[ch] - outLow[ch]);
                out[ch] -= outLow[ch];
            }
            channels[0][i] = (float) (stereo ? out[0] : 0.5 * (out[0] + out[1]));
            if (stereo) channels[1][i] = (float) out[1];
        }
    }

private:
    static constexpr size_t lines = 8;
    static constexpr double twoPi = 6.2831853071795864769;
    static constexpr double modSeconds = 0.0012;
    static constexpr std::array<double, lines> baseSeconds {
        .0437, .0531, .0613, .0719, .0827, .0941, .1063, .1187 };
    static constexpr std::array<double, 6> diffusionSeconds { .00141, .00337, .00563, .00911, .01427, .02213 };

    static double finite (double x, double fallback) { return std::isfinite (x) ? x : fallback; }
    static double safe (double x) { return std::isfinite (x) ? x : 0.0; }
    static double ratio (double semis) { return std::pow (2.0, semis / 12.0); }
    static double softLimit (double x) { return std::tanh (x); }

    struct Delay
    {
        std::vector<double> data;
        size_t position = 0;
        void prepare (size_t n) { data.assign (n, 0.0); position = 0; }
        void clear() { std::fill (data.begin(), data.end(), 0.0); position = 0; }
        void push (double x) { data[position] = x; if (++position == data.size()) position = 0; }
        double allpass (double x, double g)
        {
            const double y = data[position] - g * x;
            push (x + g * y);
            return y;
        }
        double readCubic (double samples) const
        {
            const size_t size = data.size();
            double p = (double) position - std::clamp (samples, 2.0, (double) size - 3.0);
            if (p < 0.0) p += (double) size;
            const auto i1 = (size_t) p;
            const double t = p - (double) i1;
            const double x0 = data[(i1 + size - 1) % size], x1 = data[i1 % size],
                         x2 = data[(i1 + 1) % size], x3 = data[(i1 + 2) % size];
            const double c1 = 0.5 * (x2 - x0);
            const double c2 = x0 - 2.5 * x1 + 2.0 * x2 - 0.5 * x3;
            const double c3 = 0.5 * (x3 - x0) + 1.5 * (x1 - x2);
            return ((c3 * t + c2) * t + c1) * t + x1;
        }
    };

    // Two overlapping grains reading a delay line at the shifted rate, each
    // faded by a sine-squared window (the pair sums to constant gain).
    struct PitchShifter
    {
        Delay line;
        double window = 4000.0, ph = 0.0;
        void prepare (double sr)
        {
            window = std::round (0.07 * sr);
            line.prepare ((size_t) window + 8);
            reset();
        }
        void reset() { line.clear(); ph = 0.0; }
        double process (double x, double r)
        {
            line.push (x);
            ph += (1.0 - r) / window;
            ph -= std::floor (ph);
            const double p2 = ph + 0.5 - std::floor (ph + 0.5);
            const double g1 = std::sin (0.5 * twoPi * ph), g2 = std::sin (0.5 * twoPi * p2);
            return g1 * g1 * line.readCubic (2.0 + ph * window) + g2 * g2 * line.readCubic (2.0 + p2 * window);
        }
    };

    Settings target, current;
    std::array<Delay, lines> tank;
    std::array<std::array<Delay, 6>, 2> diffusers;
    std::array<PitchShifter, 2> shifters;
    std::array<double, lines> damp {}, phase {};
    std::array<double, 2> shimLow {}, shimHigh {}, outLow {}, lastOut {};
    double sampleRate = 48000.0, slew = 0.001;
};
