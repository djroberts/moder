// Ported from Nephilim (VerbCosmos). Wet only.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// Original ambient reverb, not a reconstruction of the reference algorithm.
// Dense stereo diffusion -> staggered bloom -> sixteen diffused feedback lines.
// The lush, non-metallic character comes from continuous, incoherent delay
// modulation of both the tank lines and their in-loop diffusers (MOTION):
// a static tank of this size leaves fixed resonances that read as metallic.
// Size and density are fixed internally (with DECAY set in seconds, size
// barely changed the result). Modulation is DEPTH x RATE: pitch wobble grows
// with both, so slow-and-deep stays stable while still smearing fixed modes;
// DEPTH 0 is static and brings the metallic ring back. No reference audio is embedded.
class CosmosCircuit
{
public:
    enum Control { decay, swell, launch, modDepth, modRate, lowCut, air, width, numControls };
    struct Settings
    {
        std::array<double, numControls> values { 7.0, 0.0, 0.0, 34.0, 30.0, 40.0, 20000.0, 1.0 };
        bool freeze = false;
    };
    static constexpr std::array<const char*, numControls> names {
        "DECAY", "SWELL", "PRE-DELAY", "DEPTH", "RATE", "LOW CUT", "TONE", "WIDTH" };
    static constexpr std::array<double, numControls> minimum { 1, 0, 0, 0, 0, 20, 1000, 0 };
    static constexpr std::array<double, numControls> maximum { 120, 1, 500, 100, 100, 1000, 20000, 1.5 };
    // Saved-state index of each control in older layouts. Version 1 stored ten
    // controls (SPACE, DECAY, BLOOM, LAUNCH, DENSITY, DRIFT, ORBIT, LOW CUT,
    // AIR, WIDTH); version 2 stored eight (SPACE, DECAY, BLOOM, PRE-DELAY,
    // MOTION, LOW CUT, TONE, WIDTH); version 3 stored six (DECAY, SWELL,
    // PRE-DELAY, LOW CUT, TONE, WIDTH). SWELL is the old BLOOM, unchanged.
    // DEPTH/RATE are new (-1): older sessions get their defaults.
    static constexpr int stateVersion = 4;
    static constexpr std::array<int, numControls> v1Index { 1, 2, 3, -1, -1, 7, 8, 9 };
    static constexpr std::array<int, numControls> v2Index { 1, 2, 3, -1, -1, 5, 6, 7 };
    static constexpr std::array<int, numControls> v3Index { 0, 1, 2, -1, -1, 3, 4, 5 };
    // RATE 0..100 -> 0.05..3 Hz (log): the slowest line's main LFO rate.
    static double rateHz (double rate) { return 0.05 * std::pow (60.0, std::clamp (rate, 0.0, 100.0) / 100.0); }

    static Settings sanitise (Settings s)
    {
        const Settings defaults;
        for (size_t i = 0; i < numControls; ++i)
            s.values[i] = std::clamp (std::isfinite (s.values[i]) ? s.values[i] : defaults.values[i], minimum[i], maximum[i]);
        return s;
    }
    static double blend (double dry, double wet, double mix)
    {
        mix = std::clamp (mix, 0.0, 1.0);
        if (mix == 0.0) return dry;
        if (mix == 1.0) return wet;
        return dry * std::cos (mix * 1.5707963267948966)
             + wet * std::sin (mix * 1.5707963267948966);
    }
    void setSettings (Settings s) { target = sanitise (s); }
    void prepare (double rate, int /*blockSize*/ = 512)
    {
        sampleRate = std::isfinite (rate) && rate >= 8000.0 ? rate : 48000.0;
        const size_t tankHeadroom = (size_t) std::ceil (sampleRate * tankDepthSeconds) + 8;
        const size_t loopHeadroom = (size_t) std::ceil (sampleRate * loopDepthSeconds) + 4;
        for (auto& line : tank) line.prepare ((size_t) std::ceil (sampleRate * 0.22) + tankHeadroom);
        for (auto& line : inputDelay) line.prepare ((size_t) std::ceil (sampleRate * 2.6) + 8);
        for (size_t j = 0; j < lines; ++j)
            for (size_t stage = 0; stage < 3; ++stage)
                loopDiffusers[j][stage].prepare ((size_t) std::ceil (sampleRate * loopTime (j, stage)) + loopHeadroom);
        for (size_t ch = 0; ch < 2; ++ch) {
            for (size_t j = 0; j < diffusionSeconds.size(); ++j)
                diffusers[ch][j].prepare ((size_t) std::ceil (sampleRate * diffusionSeconds[j] * (ch == 0 ? 1.0 : 1.113)) + 1);
            for (size_t stage = 0; stage < outputSeconds.size(); ++stage)
                outputDiffusers[ch][stage].prepare ((size_t) std::ceil (
                    sampleRate * outputSeconds[stage] * (ch == 0 ? 1.0 : 1.137)) + 1);
        }
        slew = 1.0 - std::exp (-1.0 / (0.08 * sampleRate));
        reset();
    }
    void reset()
    {
        for (auto& line : tank) line.clear();
        for (auto& line : inputDelay) line.clear();
        for (auto& channel : diffusers) for (auto& line : channel) line.clear();
        for (auto& stages : loopDiffusers) for (auto& line : stages) line.clear();
        for (auto& stages : outputDiffusers) for (auto& line : stages) line.clear();
        outputLow = {}; outputHigh = {}; damping = {}; silkDamping = {}; inputLow = {}; inputHigh = {};
        current = target.values;
        hp = 1.0 - std::exp (-twoPi * current[lowCut] / sampleRate);
        lp = 1.0 - std::exp (-twoPi * std::min (current[air], 0.45 * sampleRate) / sampleRate);
        frozen = target.freeze ? 1.0 : 0.0;
        for (size_t j = 0; j < lines; ++j) {
            fastPhase[j] = (double) ((j * 7) % lines) / lines;
            slowPhase[j] = (double) ((j * 11) % lines) / lines;
            delaySamples[j] = std::round (baseSeconds[j] * sizeScale (fixedSpace) * sampleRate);
            freezeDelay[j] = delaySamples[j];
        }
        wasFrozen = target.freeze;
    }

    // Wet only; rack blends footer MIX at the processing sample rate.
    void process (float* const* channels, int numChannels, int numSamples)
    {
        if (channels == nullptr || numChannels <= 0 || numSamples <= 0 || channels[0] == nullptr || tank[0].data.empty()) return;
        const bool stereo = numChannels > 1 && channels[1] != nullptr;
        if (target.freeze && !wasFrozen)
            for (size_t j = 0; j < lines; ++j) freezeDelay[j] = std::round (delaySamples[j]);
        wasFrozen = target.freeze;
        const double hpTarget = 1.0 - std::exp (-twoPi * target.values[lowCut] / sampleRate);
        const double lpTarget = 1.0 - std::exp (-twoPi * std::min (target.values[air], 0.45 * sampleRate) / sampleRate);
        // Gentle upper-mid relaxation, separate from TONE: the tail darkens as
        // it decays while 1-4 kHz still hangs on (dark but open, not boxy).
        const double silkPole = 1.0 - std::exp (-twoPi * std::min (4200.0, 0.35 * sampleRate) / sampleRate);
        for (int i = 0; i < numSamples; ++i) {
            for (size_t k = 0; k < numControls; ++k) current[k] += slew * (target.values[k] - current[k]);
            frozen += slew * ((target.freeze ? 1.0 : 0.0) - frozen);
            hp += slew * (hpTarget - hp); lp += slew * (lpTarget - lp);
            double input[2] { safe (channels[0][i]), safe (stereo ? channels[1][i] : channels[0][i]) };
            for (size_t ch = 0; ch < 2; ++ch) {
                inputLow[ch] += hp * (input[ch] - inputLow[ch]);
                inputHigh[ch] += lp * (input[ch] - inputLow[ch] - inputHigh[ch]);
                double x = inputHigh[ch] * (1.0 - frozen);
                for (size_t stage = 0; stage < diffusionSeconds.size(); ++stage)
                    x = diffusers[ch][stage].allpass (x, (stage & 1 ? -1.0 : 1.0) * (0.12 + 0.61 * density));
                inputDelay[ch].push (x);
            }
            const double bloomAmount = current[swell];
            const double swellGain = 0.85 * bloomAmount;
            const double body = std::sqrt (1.0 - swellGain * swellGain);
            const double predelay = 1.0 + sampleRate * current[launch] * 0.001;
            // Modulation fades out under freeze so the held cloud stays put.
            const double depth = 0.01 * current[modDepth] * (1.0 - frozen);
            const double baseRate = rateHz (current[modRate]);
            std::array<double, lines> y {}, mixed {}, audible {};
            for (size_t j = 0; j < lines; ++j) {
                // Two incommensurate rates per line: the main RATE wander and
                // a much slower drift, so no two lines (or periods) line up.
                fastPhase[j] += baseRate * (1.0 + 0.11 * (double) j) / sampleRate;
                slowPhase[j] += baseRate * (0.13 + 0.021 * (double) j) / sampleRate;
                if (fastPhase[j] >= 1.0) fastPhase[j] -= 1.0;
                if (slowPhase[j] >= 1.0) slowPhase[j] -= 1.0;
                const double fast = std::sin (twoPi * fastPhase[j]);
                const double slow = std::sin (twoPi * slowPhase[j]);
                const double wobble = 0.7 * fast + 0.3 * slow;
                // Fixed tank length (glides only after FREEZE); modulation rides on top.
                const double destination = target.freeze ? freezeDelay[j]
                    : std::round (baseSeconds[j] * sizeScale (fixedSpace) * sampleRate);
                delaySamples[j] += std::clamp (destination - delaySamples[j], -0.025, 0.025);
                if (std::abs (destination - delaySamples[j]) < 0.026) delaySamples[j] = destination;
                const double tankDelay = delaySamples[j] + depth * sampleRate * tankDepthSeconds * wobble;
                double tap = tank[j].readCubic (tankDelay);
                for (size_t stage = 0; stage < 3; ++stage) {
                    // Static line-dependent gain spread keeps resonant envelopes
                    // apart; moving delays smear whatever modes remain.
                    const double spread = 0.035 * double (int ((j * 5 + stage * 7) % 9) - 4);
                    const double stageWobble = std::sin (twoPi * (fastPhase[j] + 0.29 * (double) (stage + 1))) * 0.6 + 0.4 * slow;
                    const double apDelay = sampleRate * loopTime (j, stage)
                        + depth * sampleRate * loopDepthSeconds * stageWobble;
                    tap = loopDiffusers[j][stage].allpassAt (tap,
                        ((j + stage) & 1 ? -1.0 : 1.0) * (0.22 + 0.48 * density + spread), apDelay);
                }
                damping[j] += lp * (tap - damping[j]);
                // A fixed low-pass on each circulation overdamps a 100s tail.
                // Blend its loss in proportion to loopTime/Decay instead. Thus
                // spectral evolution scales with tail duration, not loop count.
                const double loop = delaySamples[j] / sampleRate + loopTime (j, 0) + loopTime (j, 1) + loopTime (j, 2);
                const double loss = -std::expm1 (-6.907755278982137 * loop / current[decay]);
                const double dampingMix = std::min (1.0, 7.0 * loss) * (1.0 - frozen);
                const double airFiltered = tap + dampingMix * (damping[j] - tap);
                silkDamping[j] += silkPole * (airFiltered - silkDamping[j]);
                const double silkMix = std::min (0.5, 0.25 * loss) * (1.0 - frozen);
                y[j] = (airFiltered + silkMix * (silkDamping[j] - airFiltered))
                    * (1.0 - loss * (1.0 - frozen));
                // Output is the circulating lines only: extra early taps
                // read from inside the lines added a comb colouring.
                audible[j] = y[j];
            }
            mixed = y;
            for (size_t stride = 1; stride < lines; stride *= 2)
                for (size_t base = 0; base < lines; base += 2 * stride)
                    for (size_t k = 0; k < stride; ++k) {
                        const double a = mixed[base + k], b = mixed[base + k + stride];
                        mixed[base + k] = a + b; mixed[base + k + stride] = a - b;
                    }
            double output[2] {};
            for (size_t j = 0; j < lines; ++j) {
                const double onset = double ((j * 7) % lines + 1) / lines;
                // Small irregular entry offsets reduce coherent injection while
                // the prompt body remains independent of Decay and Space.
                const double entry = predelay + sampleRate * 0.00037 * (double) j;
                const double feed = body * inputDelay[j & 1].read (entry)
                    + swellGain * inputDelay[j & 1].read (entry + sampleRate * (0.031 + bloomAmount * 1.8 * onset));
                const double excitation = (1.0 - frozen) * feed * (j & 2 ? -0.25 : 0.25);
                // Signed permutation breaks the repeated Hadamard routing pattern
                // while retaining an orthogonal, freeze-safe feedback matrix.
                const double feedback = mixed[(j * 5 + 3) % lines] * (j & 1 ? -0.25 : 0.25);
                tank[j].push (std::clamp (safe (feedback + excitation), -32.0, 32.0));
                output[0] += audible[j] * (j & 2 ? -0.25 : 0.25);
                output[1] += audible[j] * ((j ^ (j >> 1)) & 1 ? -0.25 : 0.25);
            }
            for (size_t ch = 0; ch < 2; ++ch) {
                for (auto& diffuser : outputDiffusers[ch])
                    output[ch] = diffuser.allpass (output[ch], 0.10 + 0.60 * density);
                outputLow[ch] += hp * (output[ch] - outputLow[ch]);
                outputHigh[ch] += lp * (output[ch] - outputLow[ch] - outputHigh[ch]);
                output[ch] = 1.6 * outputHigh[ch];
            }
            const double mid = 0.5 * (output[0] + output[1]);
            const double side = 0.5 * (output[0] - output[1]) * current[width];
            channels[0][i] = (float) (stereo ? mid + side : mid);
            if (stereo) channels[1][i] = (float) (mid - side);
        }
    }

private:
    static constexpr size_t lines = 16;
    static constexpr double twoPi = 6.2831853071795864769;
    static constexpr double density = 0.92;
    // Size from the by-ear setting; motion measured closest to the reference.
    static constexpr double fixedSpace = 0.2;
    static constexpr double tankDepthSeconds = 0.005;
    static constexpr double loopDepthSeconds = 0.001;
    static constexpr std::array<double, lines> baseSeconds {
        .02113, .02497, .02971, .03439, .03983, .04417, .04993, .05579,
        .06167, .06791, .07427, .08131, .08869, .09617, .10459, .11383 };
    static constexpr std::array<double, 8> diffusionSeconds {
        .00073, .00179, .00313, .00553, .00917, .01483, .02371, .03731 };
    static constexpr std::array<double, 4> outputSeconds { .0023, .0059, .0113, .0191 };
    static double loopTime (size_t line, size_t stage) {
        static constexpr double seconds[] { .00317, .00773, .01793 };
        return seconds[stage] * (0.79 + 0.031 * double ((line * 7 + stage * 3) % 16));
    }
    static double sizeScale (double v) { return 0.3 + 1.6 * v; }
    static double safe (double x) { return std::isfinite (x) ? x : 0.0; }
    struct Delay
    {
        std::vector<double> data;
        size_t position = 0;
        void prepare (size_t n) { data.assign (n, 0.0); position = 0; }
        void clear() { std::fill (data.begin(), data.end(), 0.0); position = 0; }
        void push (double x) { data[position] = x; if (++position == data.size()) position = 0; }
        double read (double samples) const {
            double p = (double) position - std::clamp (samples, 1.0, (double) data.size() - 2.0);
            if (p < 0.0) p += (double) data.size();
            const auto a = (size_t) p;
            const auto b = a + 1 == data.size() ? 0 : a + 1;
            return data[a] + (p - (double) a) * (data[b] - data[a]);
        }
        double allpass (double x, double g) {
            const double y = data[position] - g * x;
            push (x + g * y);
            return y;
        }
        // Hermite read for moving delays: linear interpolation would low-pass
        // every circulation and dull the tail as soon as MOTION is up.
        double readCubic (double samples) const {
            const double n = (double) data.size();
            double p = (double) position - std::clamp (samples, 2.0, n - 3.0);
            if (p < 0.0) p += n;
            const auto i1 = (size_t) p;
            const double t = p - (double) i1;
            const size_t size = data.size();
            const double x0 = data[(i1 + size - 1) % size], x1 = data[i1],
                         x2 = data[(i1 + 1) % size], x3 = data[(i1 + 2) % size];
            const double c1 = 0.5 * (x2 - x0);
            const double c2 = x0 - 2.5 * x1 + 2.0 * x2 - 0.5 * x3;
            const double c3 = 0.5 * (x3 - x0) + 1.5 * (x1 - x2);
            return ((c3 * t + c2) * t + c1) * t + x1;
        }
        // Allpass with a fractional, moving delay (buffer carries headroom).
        double allpassAt (double x, double g, double delay) {
            const double y = readCubic (delay) - g * x;
            push (x + g * y);
            return y;
        }
    };
    Settings target;
    std::array<double, numControls> current = target.values;
    std::array<Delay, lines> tank;
    std::array<Delay, 2> inputDelay;
    std::array<std::array<Delay, 8>, 2> diffusers;
    std::array<std::array<Delay, 3>, lines> loopDiffusers;
    std::array<std::array<Delay, 4>, 2> outputDiffusers;
    std::array<double, 2> outputLow {}, outputHigh {}, inputLow {}, inputHigh {};
    std::array<double, lines> fastPhase {}, slowPhase {}, delaySamples {}, freezeDelay {}, damping {}, silkDamping {};
    double sampleRate = 48000.0, slew = 0.001, frozen = 0.0, hp = 0.01, lp = 0.5;
    bool wasFrozen = false;
};
