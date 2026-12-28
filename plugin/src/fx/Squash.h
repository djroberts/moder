#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <cmath>

namespace moderfx
{

/** Squash: three-band "over the top" upward + downward compressor (in the spirit of the classic one-knob
    multiband squashers). Linkwitz-Riley (24 dB/oct) crossovers at 88 Hz and 2.5 kHz split the signal; every
    band is pushed down hard above its upper threshold and pulled up below its lower one, so quiet detail
    and tails come forward and peaks are flattened. Stereo-linked detection per band.

    Controls: depth 0..1 (scales all gain changes), time factor (scales attack / release), upward and
    downward amount 0..1, output gain in dB. */
class SquashCircuit
{
public:
    struct Settings
    {
        float depth = 0.5f, timeScale = 1.0f, upward = 1.0f, downward = 1.0f, outDb = 0.0f;
        std::array<float, 3> bandDb {}, threshDb {};   // per band (low, mid, high): level, threshold offset
    };

    void prepare (double sr)
    {
        sampleRate = sr;
        for (int c = 0; c < 2; ++c)
        {
            lp1[c].lowpass (88.0, sr);  hp1[c].highpass (88.0, sr);
            lp2[c].lowpass (2500.0, sr); hp2[c].highpass (2500.0, sr);
            apLp[c].lowpass (2500.0, sr); apHp[c].highpass (2500.0, sr);
        }
        reset();
    }

    void reset()
    {
        for (int c = 0; c < 2; ++c)
            for (auto* f : { &lp1[c], &hp1[c], &lp2[c], &hp2[c], &apLp[c], &apHp[c] })
                f->reset();
        env = { -120.0f, -120.0f, -120.0f };
    }

    void setSettings (const Settings& s)
    {
        set = s;
        for (int b = 0; b < 3; ++b)
        {
            const double scale = juce::jlimit (0.05, 20.0, (double) s.timeScale);
            atk[(size_t) b] = coeff (bands[(size_t) b].attackMs * scale);
            rel[(size_t) b] = coeff (bands[(size_t) b].releaseMs * scale);
        }
    }

    /** In place on one or two channels. */
    void process (float* const* ch, int numChannels, int n) noexcept
    {
        const float outGain = juce::Decibels::decibelsToGain (set.outDb);
        const int nc = juce::jlimit (1, 2, numChannels);
        for (int i = 0; i < n; ++i)
        {
            float band[3][2] {};
            float level[3] {};
            for (int c = 0; c < nc; ++c)
            {
                const auto ci = (size_t) c;
                const float x = ch[c][i];
                float lo = lp1[ci].process (x);
                const float rest = hp1[ci].process (x);
                // All-pass the low band through the second crossover so the three bands sum flat
                lo = apLp[ci].process (lo) + apHp[ci].process (lo);
                band[0][c] = lo;
                band[1][c] = lp2[ci].process (rest);
                band[2][c] = hp2[ci].process (rest);
                for (int b = 0; b < 3; ++b)
                    level[b] = std::max (level[b], std::abs (band[b][c]));
            }

            float sum[2] {};
            for (int b = 0; b < 3; ++b)
            {
                const auto bi = (size_t) b;
                const float inDb = level[b] > 1.0e-6f ? 20.0f * std::log10 (level[b]) : -120.0f;
                env[bi] = inDb > env[bi] ? inDb + atk[bi] * (env[bi] - inDb) : inDb + rel[bi] * (env[bi] - inDb);

                const auto& bs = bands[bi];
                float gainDb = 0.0f;
                const float downT = bs.downThreshDb + set.threshDb[bi], upT = bs.upThreshDb + set.threshDb[bi];
                if (env[bi] > downT)
                    gainDb -= set.downward * (env[bi] - downT) * (1.0f - 1.0f / bs.downRatio);
                else if (env[bi] < upT && env[bi] > -90.0f)   // leave silence (the noise floor) alone
                    gainDb += set.upward * std::min (maxUpDb, (upT - env[bi]) * (1.0f - 1.0f / bs.upRatio));
                gainDb = set.depth * (gainDb + bs.makeupDb) + set.bandDb[bi];
                const float g = juce::Decibels::decibelsToGain (gainDb);
                for (int c = 0; c < nc; ++c)
                    sum[c] += band[b][c] * g;
            }
            for (int c = 0; c < nc; ++c)
                ch[c][i] = sum[c] * outGain;
        }
    }

private:
    /** RBJ biquad, Butterworth Q; LR4 = two in series. */
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double z1 = 0, z2 = 0;
        void design (double hz, double sr, bool high)
        {
            const double w = juce::MathConstants<double>::twoPi * std::min (hz, sr * 0.45) / sr;
            const double alpha = std::sin (w) / (2.0 * 0.70710678), c = std::cos (w), a0 = 1.0 + alpha;
            b0 = (high ? (1.0 + c) : (1.0 - c)) * 0.5 / a0;
            b1 = (high ? -(1.0 + c) : (1.0 - c)) / a0;
            b2 = b0;
            a1 = -2.0 * c / a0; a2 = (1.0 - alpha) / a0;
        }
        float process (float xf) noexcept
        {
            const double x = xf, y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return (float) y;
        }
        void reset() { z1 = z2 = 0.0; }
    };

    struct LR4
    {
        Biquad a, b;
        void lowpass (double hz, double sr)  { a.design (hz, sr, false); b.design (hz, sr, false); }
        void highpass (double hz, double sr) { a.design (hz, sr, true);  b.design (hz, sr, true); }
        float process (float x) noexcept { return b.process (a.process (x)); }
        void reset() { a.reset(); b.reset(); }
    };

    struct Band { float downThreshDb, downRatio, upThreshDb, upRatio, attackMs, releaseMs, makeupDb; };
    static constexpr std::array<Band, 3> bands {{
        { -33.8f, 66.7f, -40.8f, 4.17f, 47.8f, 282.0f, 10.3f },   // low
        { -30.2f, 66.7f, -41.8f, 4.17f, 22.4f, 282.0f,  5.7f },   // mid
        { -35.5f, 66.7f, -40.8f, 4.17f, 13.5f, 132.0f, 10.3f },   // high
    }};
    static constexpr float maxUpDb = 30.0f;

    float coeff (double ms) const { return (float) std::exp (-1.0 / (std::max (0.01, ms) * 0.001 * sampleRate)); }

    double sampleRate = 48000.0;
    Settings set;
    std::array<float, 3> atk {}, rel {}, env {};
    LR4 lp1[2], hp1[2], lp2[2], hp2[2], apLp[2], apHp[2];
};

} // namespace moderfx
