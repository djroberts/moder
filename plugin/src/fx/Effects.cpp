#include "Effects.h"
#include "VcaCompressor.h"
#include "VintageVerb.h"
#include "CosmosVerb.h"
#include "ShimmerVerb.h"
#include "Squash.h"

namespace moderfx
{

namespace
{
    constexpr float twoPi = juce::MathConstants<float>::twoPi;

    struct OnePole
    {
        float a = 1.0f, y = 0.0f;
        void set (float hz, double sr) { a = 1.0f - std::exp (-twoPi * juce::jmin (hz, (float) sr * 0.45f) / (float) sr); }
        float lp (float x) noexcept { y += a * (x - y); return y; }
        float hp (float x) noexcept { return x - lp (x); }
        void reset() { y = 0.0f; }
    };

    /** RBJ low-pass biquad (transposed direct form II). */
    struct Biquad
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void setLowpass (float hz, float q, double sr)
        {
            const float w = twoPi * juce::jmin (hz, (float) sr * 0.45f) / (float) sr;
            const float alpha = std::sin (w) / (2.0f * q), c = std::cos (w), a0 = 1.0f + alpha;
            b0 = (1.0f - c) * 0.5f / a0; b1 = (1.0f - c) / a0; b2 = b0;
            a1 = -2.0f * c / a0; a2 = (1.0f - alpha) / a0;
        }
        float process (float x) noexcept
        {
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void reset() { z1 = z2 = 0.0f; }
    };

    /** Triangle -1..1, phase 0..1 (0 -> -1, 0.5 -> +1). */
    float tri (double phase) noexcept
    {
        const double p = phase - std::floor (phase);
        return (float) (1.0 - 4.0 * std::abs (p - 0.5));
    }

    void advance (double& phase, double inc) noexcept
    {
        phase += inc;
        phase -= std::floor (phase);
    }

    double syncedHz (int division, double bpm)
    {
        return juce::jmax (0.01, bpm) / 60.0 / fxmap::divisions[(size_t) division].beats;
    }
}

//==============================================================================
void FxDelayLine::prepare (int maxSamples)
{
    const int size = juce::nextPowerOfTwo (juce::jmax (8, maxSamples + 4));
    buf.assign ((size_t) size, 0.0f);
    mask = size - 1;
    write = 0;
}

void FxDelayLine::reset()
{
    std::fill (buf.begin(), buf.end(), 0.0f);
    write = 0;
}

float FxDelayLine::read (float delay) const noexcept
{
    delay = juce::jlimit (1.0f, (float) (mask - 3), delay);
    const int d = (int) delay;
    const float f = delay - (float) d;
    const float xm1 = readInt (d - 1), x0 = readInt (d), x1 = readInt (d + 1), x2 = readInt (d + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

//==============================================================================
/** Reverb: an 8-line feedback delay network (room) plus the Nephilim-derived vintage engines:
    dispersive spring with drip, vintage plate and lush vintage hall. */
class Reverb final : public Effect
{
public:
    void prepare (double sr) override
    {
        sampleRate = sr;
        for (auto& l : lines) l.prepare ((int) (0.16 * sr));
        for (auto& d : diffusers) d.line.prepare ((int) (0.02 * sr));
        pre.prepare ((int) (0.26 * sr));
        er.prepare ((int) (0.12 * sr));
        spring.prepare (sr);
        plate.prepare (sr, false);
        vhall.prepare (sr, true);
        configure (ReverbPlate);
        reset();
    }

    void reset() override
    {
        for (auto& l : lines) l.reset();
        for (auto& d : diffusers) d.line.reset();
        pre.reset();
        er.reset();
        for (auto& f : damp) f.reset();
        spring.reset(); plate.reset(); vhall.reset();
        sendHp = sendLp = scatter = scatterMemory = 0.0;
        for (auto& f : tone) f.reset();
        for (auto& f : outHp) f.reset();
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        const int mode = juce::jlimit (0, 3, s.mode);
        if (mode != currentMode)
        {
            configure (mode);
            reset();
        }

        const float rt60 = fxmap::reverbDecaySec (s.p[0]);
        const float toneHz = fxmap::reverbToneHz (s.p[1]);
        const int preSamples = juce::jlimit (0, pre.capacity() - 8, (int) (fxmap::reverbPreMs (s.p[2]) * 0.001 * sampleRate));
        const float width = s.p[3];
        diffusionGain = juce::jlimit (0.0f, 0.85f, cfg.diffusion * s.p[4] / 0.8f);

        for (auto& f : outHp) f.set (mode == ReverbSpring ? 120.0f : 60.0f, sampleRate);
        for (auto& f : tone) f.set (toneHz, sampleRate);

        if (mode == ReverbSpring || mode == ReverbPlate || mode == ReverbVintageHall)
        {
            processVintage (mode, inL, inR, wetL, wetR, n, rt60, preSamples);
        }
        else
        {
            for (int i = 0; i < N; ++i)
            {
                gains[(size_t) i] = std::pow (10.0f, -3.0f * lengths[(size_t) i] / (rt60 * (float) sampleRate));
                damp[(size_t) i].set (toneHz * cfg.dampMul, sampleRate);
            }
            processFdn (inL, inR, wetL, wetR, n, preSamples);
        }

        for (int i = 0; i < n; ++i)
        {
            const float l = outHp[0].hp (wetL[i]), r = outHp[1].hp (wetR[i]);
            const float m = 0.5f * (l + r), sd = 0.5f * (l - r) * width;
            wetL[i] = m + sd;
            wetR[i] = m - sd;
        }
    }

private:
    static constexpr int N = 8;
    float diffusionGain = 0.7f;

    struct Config { float scale, diffusion, modMs, dampMul, erGain, diffScale; };

    struct Diffuser
    {
        FxDelayLine line;
        int length = 1;
        float process (float x, float g) noexcept
        {
            const float d = line.readInt (length - 1);
            const float v = x - g * d;
            line.push (v);
            return d + g * v;
        }
    };

    void configure (int mode)
    {
        currentMode = mode;
        switch (mode)
        {
            case ReverbRoom:  cfg = { 0.42f, 0.62f, 0.04f, 0.75f, 0.7f, 0.6f }; break;
            default:          cfg = { 0.85f, 0.75f, 0.12f, 1.25f, 0.0f, 1.0f }; break;   // plate
        }
        static constexpr float baseMs[N] { 29.7f, 33.3f, 37.9f, 41.9f, 46.3f, 51.7f, 56.9f, 63.1f };
        for (int i = 0; i < N; ++i)
            lengths[(size_t) i] = juce::jmax (8.0f, std::round (baseMs[i] * cfg.scale * 0.001f * (float) sampleRate));

        static constexpr float diffMs[4] { 4.77f, 3.59f, 12.73f, 9.31f };
        for (int i = 0; i < 4; ++i)
            diffusers[(size_t) i].length = juce::jmax (2, (int) (diffMs[i] * cfg.diffScale * 0.001f * (float) sampleRate));
    }

    void processFdn (const float* inL, const float* inR, float* wetL, float* wetR, int n, int preSamples)
    {
        // Early reflections (room): stereo tapped delay, times in ms
        struct Tap { float ms, l, r; };
        static constexpr Tap taps[] { { 4.3f, 0.8f, 0.3f }, { 7.9f, 0.3f, 0.75f }, { 11.2f, 0.6f, 0.5f }, { 16.8f, 0.45f, 0.2f },
                                      { 21.7f, 0.2f, 0.5f }, { 27.1f, 0.4f, 0.35f }, { 33.9f, 0.25f, 0.3f }, { 41.3f, 0.2f, 0.15f } };
        const float erScale = 1.0f;
        const float modDepth = cfg.modMs * 0.001f * (float) sampleRate;
        const double modInc = 0.7 / sampleRate;

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * (inL[i] + inR[i]);
            pre.push (x);
            const float delayed = preSamples > 0 ? pre.readInt (preSamples) : x;

            float u = delayed;
            for (auto& d : diffusers)
                u = d.process (u, diffusionGain);

            std::array<float, N> y;
            float sum = 0.0f;
            for (int k = 0; k < N; ++k)
            {
                float len = lengths[(size_t) k];
                if (k < 4 && modDepth > 0.0f)
                    len += modDepth * (1.0f + std::sin ((float) (modPhase * twoPi) + (float) k * 1.7f));
                const float v = damp[(size_t) k].lp (lines[(size_t) k].read (len)) * gains[(size_t) k];
                y[(size_t) k] = v;
                sum += v;
            }
            sum *= 2.0f / (float) N;

            for (int k = 0; k < N; ++k)
                lines[(size_t) k].push (y[(size_t) k] - sum + ((k & 1) ? -u : u) * 0.6f);

            float l = (y[0] - y[2] + y[4] - y[6]) * 0.55f;
            float r = (y[1] - y[3] + y[5] - y[7]) * 0.55f;

            if (cfg.erGain > 0.0f)
            {
                er.push (delayed);
                float el = 0.0f, rr = 0.0f;
                for (const auto& t : taps)
                {
                    const float v = er.readInt ((int) (t.ms * erScale * 0.001f * (float) sampleRate));
                    el += v * t.l;
                    rr += v * t.r;
                }
                l += el * cfg.erGain * 0.5f;
                r += rr * cfg.erGain * 0.5f;
            }

            wetL[i] = l;
            wetR[i] = r;
            advance (modPhase, modInc);
        }
    }

    void processVintage (int mode, const float* inL, const float* inR, float* wetL, float* wetR, int n,
                         double rt60, int preSamples)
    {
        constexpr double pi = vintage::pi;
        const double hpK = 1.0 / (1.0 + sampleRate / (2.0 * pi * 170.0));
        const double lpK = 1.0 / (1.0 + sampleRate / (2.0 * pi * 4500.0));
        // Spring / plate / hall levels, matched by ear to the other modes
        const double outGain = mode == ReverbSpring ? 1.0 : mode == ReverbPlate ? 3.5 : 4.5;

        for (int i = 0; i < n; ++i)
        {
            const float x = 0.5f * (inL[i] + inR[i]);
            pre.push (x);
            const double in = preSamples > 0 ? pre.readInt (preSamples) : x;

            // Send shaping: 170 Hz high-pass, 4.5 kHz low-pass, soft clip
            sendHp += (in - sendHp) * hpK;
            sendLp += ((in - sendHp) - sendLp) * lpK;
            const double send = sendLp / std::sqrt (1.0 + sendLp * sendLp);

            // Right bank is decorrelated by a phase-rotating allpass
            scatter = -0.55 * send + scatterMemory;
            scatterMemory = send + 0.55 * scatter;
            const double sendR = sendDelay;
            sendDelay = scatterMemory;

            double l = 0.0, r = 0.0;
            if (mode == ReverbSpring)     spring.process (send, sendR, rt60, l, r);
            else if (mode == ReverbPlate) plate.process (send, rt60, l, r);
            else                          vhall.process (send, rt60, l, r);

            wetL[i] = tone[0].lp ((float) (l * outGain));
            wetR[i] = tone[1].lp ((float) (r * outGain));
        }
    }

    double sampleRate = 48000.0;
    int currentMode = -1;
    Config cfg {};
    std::array<FxDelayLine, N> lines;
    std::array<float, N> lengths {}, gains {};
    std::array<OnePole, N> damp;
    std::array<Diffuser, 4> diffusers;
    FxDelayLine pre, er;
    vintage::SpringTank spring;
    vintage::Space plate, vhall;
    std::array<OnePole, 2> tone;
    double sendHp = 0.0, sendLp = 0.0, scatter = 0.0, scatterMemory = 0.0, sendDelay = 0.0;
    std::array<OnePole, 2> outHp;
    double modPhase = 0.0;
};

//==============================================================================
/** Cosmos: Nephilim's ambient reverb (16-line modulated FDN with in-loop diffusion). Wet only. */
class Cosmos final : public Effect
{
public:
    void prepare (double sr) override { verb.prepare (sr); reset(); }
    void reset() override { verb.reset(); }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        CosmosCircuit::Settings cs;
        cs.values[CosmosCircuit::decay]    = fxmap::cosmosDecaySec (s.p[0]);
        cs.values[CosmosCircuit::swell]    = s.p[1];
        cs.values[CosmosCircuit::launch]   = fxmap::cosmosPreMs (s.p[2]);
        cs.values[CosmosCircuit::modDepth] = 100.0 * s.p[3];
        cs.values[CosmosCircuit::air]      = fxmap::cosmosToneHz (s.p[4]);
        verb.setSettings (cs);

        std::copy (inL, inL + n, wetL);
        std::copy (inR, inR + n, wetR);
        float* ch[2] { wetL, wetR };
        verb.process (ch, 2, n);
    }

private:
    CosmosCircuit verb;
};

//==============================================================================
/** Shimmer: modulated eight-line reverb with two pitch shifters (A / B) in its feedback loop. Wet only. */
class Shimmer final : public Effect
{
public:
    void prepare (double sr) override { verb.prepare (sr); reset(); }
    void reset() override { verb.reset(); }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        ShimmerCircuit::Settings ss;
        ss.decay   = fxmap::shimmerDecaySec (s.p[0]);
        ss.shimmer = s.p[1];
        ss.pitchA  = fxmap::shimmerSemis (s.p[2]);
        ss.pitchB  = fxmap::shimmerSemis (s.p[3]);
        ss.tone    = fxmap::shimmerToneHz (s.p[4]);
        verb.setSettings (ss);

        std::copy (inL, inL + n, wetL);
        std::copy (inR, inR + n, wetR);
        float* ch[2] { wetL, wetR };
        verb.process (ch, 2, n);
    }

private:
    ShimmerCircuit verb;
};

//==============================================================================
/** Squash: three-band upward + downward compressor (see Squash.h). */
class Squash final : public Effect
{
public:
    void prepare (double sr) override { circuit.prepare (sr); }
    void reset() override { circuit.reset(); }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        SquashCircuit::Settings ss;
        ss.depth     = s.p[0];
        ss.timeScale = fxmap::squashTimeScale (s.p[1]);
        ss.upward    = s.p[2];
        ss.downward  = s.p[3];
        ss.outDb     = fxmap::squashOutDb (s.p[4]);
        for (size_t b = 0; b < 3; ++b)
        {
            ss.bandDb[b]   = fxmap::squashOutDb (s.p[5 + b]);
            ss.threshDb[b] = fxmap::squashThreshDb (s.p[8 + b]);
        }
        circuit.setSettings (ss);

        std::copy (inL, inL + n, wetL);
        std::copy (inR, inR + n, wetR);
        float* ch[2] { wetL, wetR };
        circuit.process (ch, 2, n);
    }

private:
    SquashCircuit circuit;
};

//==============================================================================
/** Dual-BBD polysynth chorus: two BBD lines (MN3009, 256 stages) swept by one LFO, the right line's sweep inverted.
    Figures measured by pendragon-andyh/Juno60 (Chorus/README.md):
      I     0.513 Hz triangle, 1.66 - 5.35 ms, stereo (right sweep inverted)
      II    0.863 Hz triangle, 1.66 - 5.35 ms, stereo (right sweep inverted)
      I+II  9.75 Hz,           3.30 - 3.70 ms, mono  (both lines swept together: fast, shallow vibrato)
    Wet sits 1.62 dB under the dry signal; ~12 dB/oct BBD anti-alias / reconstruction filtering.
    The BBDs have no compander, so the wet path soft-clips when driven hard. */
class BbdChorus final : public Effect
{
public:
    void prepare (double sr) override
    {
        sampleRate = sr;
        for (auto& d : bbd) d.prepare ((int) (0.012 * sr));
        reset();
    }

    void reset() override
    {
        for (auto& d : bbd) d.reset();
        for (auto& f : pre) f.reset();
        for (auto& f : post) f.reset();
        for (size_t c = 0; c < 2; ++c)
        {
            pre[c].setLowpass (9000.0f, 0.707f, sampleRate);
            post[c].setLowpass (9000.0f, 0.707f, sampleRate);
        }
        phase = 0.0;
        centreSm = depthSm = -1.0f;
        invSm = 1.0f;
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        const int mode = juce::jlimit (0, 2, s.mode);
        const bool both = mode == ChorusI_II;
        const double hz = both ? 9.75 : (mode == ChorusII ? 0.863 : 0.513);
        const float minMs = both ? 3.30f : 1.66f, maxMs = both ? 3.70f : 5.35f;
        const float centre = 0.5f * (minMs + maxMs) * 0.001f * (float) sampleRate;
        const float depth  = 0.5f * (maxMs - minMs) * 0.001f * (float) sampleRate;
        const float inv    = both ? 0.0f : 1.0f;   // I+II: right line follows the left (mono)
        if (centreSm < 0.0f) { centreSm = centre; depthSm = depth; invSm = inv; }

        const double inc = hz / sampleRate;
        const float width = juce::jlimit (0.0f, 1.0f, s.p[0]);
        const float k = 1.0f - std::exp (-1.0f / (0.02f * (float) sampleRate));   // click-free mode change
        constexpr float wetGain = 0.83f;   // -1.62 dB

        for (int i = 0; i < n; ++i)
        {
            centreSm += k * (centre - centreSm);
            depthSm  += k * (depth - depthSm);
            invSm    += k * (inv - invSm);

            const float t = tri (phase);
            advance (phase, inc);
            const float dl = centreSm + depthSm * t;
            const float dr = centreSm + depthSm * t * (1.0f - 2.0f * invSm);   // invSm 1 (I / II): -t, inverted; 0 (I+II): +t, same as left
            const float d[2] { dl, dr };
            const float x[2] { inL[i], inR[i] };
            float y[2];
            for (size_t c = 0; c < 2; ++c)
            {
                bbd[c].push (pre[c].process (x[c]));
                y[c] = post[c].process (softClip (bbd[c].read (d[c])));
            }

            // Width: 1 = the two inverted lines hard left / right, 0 = both summed to the centre
            const float mid = 0.5f * (y[0] + y[1]), side = 0.5f * (y[0] - y[1]) * width;
            wetL[i] = (mid + side) * wetGain;
            wetR[i] = (mid - side) * wetGain;
        }
    }

private:
    static float softClip (float x) noexcept { return x / (1.0f + 0.15f * std::abs (x)); }   // BBD headroom

    double sampleRate = 48000.0, phase = 0.0;
    float centreSm = -1.0f, depthSm = -1.0f, invSm = 1.0f;
    std::array<FxDelayLine, 2> bbd;
    std::array<Biquad, 2> pre, post;   // BBD anti-alias / reconstruction filters (fixed)
};

//==============================================================================
class Delay final : public Effect
{
public:
    void prepare (double sr) override
    {
        sampleRate = sr;
        for (auto& d : lines) d.prepare ((int) (2.7 * sr));
        reset();
    }

    void reset() override
    {
        for (auto& d : lines) d.reset();
        for (auto& f : lp) f.reset();
        for (auto& f : hp) f.reset();
        timeSmoothed = -1.0f;
        wow = flutter = 0.0;
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double bpm) override
    {
        const int mode = juce::jlimit (0, 2, s.mode);
        const int division = fxmap::divisionIndex (s.p[3]);
        const double ms = division > 0 ? fxmap::divisions[(size_t) division].beats * 60000.0 / juce::jmax (20.0, bpm)
                                       : (double) fxmap::delayTimeMs (s.p[0]);
        const float target = (float) (juce::jlimit (1.0, 2000.0, ms) * 0.001 * sampleRate);
        if (timeSmoothed < 0.0f)
            timeSmoothed = target;

        const float fb = fxmap::delayFeedback (s.p[1]);
        const float t = s.p[2] * 2.0f - 1.0f;
        float lpHz = t < 0.0f ? 20000.0f * std::pow (1500.0f / 20000.0f, -t) : 20000.0f;
        const float hpHz = t > 0.0f ? 20.0f * std::pow (30.0f, t) : 20.0f;
        if (mode == DelayTape)
            lpHz = juce::jmin (lpHz, 6500.0f);
        for (int c = 0; c < 2; ++c)
        {
            lp[(size_t) c].set (lpHz, sampleRate);
            hp[(size_t) c].set (hpHz, sampleRate);
        }

        const float k = 1.0f - std::exp (-1.0f / (0.08f * (float) sampleRate));   // time glide
        for (int i = 0; i < n; ++i)
        {
            timeSmoothed += k * (target - timeSmoothed);
            float dl = timeSmoothed, dr = timeSmoothed;
            if (mode != DelayPingPong)
                dr *= 1.0f + 0.25f * s.p[4];
            if (mode == DelayTape)
            {
                const float w = 0.0022f * std::sin ((float) (wow * twoPi)), f = 0.0006f * std::sin ((float) (flutter * twoPi));
                dl *= 1.0f + w + f;
                dr *= 1.0f + w - f;
                advance (wow, 0.45 / sampleRate);
                advance (flutter, 6.3 / sampleRate);
            }

            const float yl = lines[0].read (dl), yr = lines[1].read (dr);
            const float fl = hp[0].hp (lp[0].lp (yl)), fr = hp[1].hp (lp[1].lp (yr));

            switch (mode)
            {
                case DelayPingPong:
                    lines[0].push (0.5f * (inL[i] + inR[i]) + fb * fr);
                    lines[1].push (fb * fl);
                    break;
                case DelayTape:
                    lines[0].push (std::tanh (inL[i] + fb * fl));
                    lines[1].push (std::tanh (inR[i] + fb * fr));
                    break;
                default:
                    lines[0].push (inL[i] + fb * fl);
                    lines[1].push (inR[i] + fb * fr);
                    break;
            }
            wetL[i] = yl;
            wetR[i] = yr;
        }
    }

private:
    double sampleRate = 48000.0, wow = 0.0, flutter = 0.0;
    std::array<FxDelayLine, 2> lines;
    std::array<OnePole, 2> lp, hp;
    float timeSmoothed = -1.0f;
};

//==============================================================================
class Phaser final : public Effect
{
public:
    void prepare (double sr) override { sampleRate = sr; reset(); }

    void reset() override
    {
        for (auto& c : x1) c.fill (0.0f);
        for (auto& c : y1) c.fill (0.0f);
        last.fill (0.0f);
        phase = 0.0;
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        static constexpr int stageCounts[4] { 4, 6, 8, 12 };
        const int stages = stageCounts[juce::jlimit (0, 3, s.mode)];
        const double inc = fxmap::modRateHz (s.p[0]) / sampleRate;
        const float depth = s.p[1], fb = s.p[2] * 0.9f, offset = s.p[3] * 0.5f;
        const float nyq = 0.45f * (float) sampleRate;

        for (int i = 0; i < n; ++i)
        {
            const float in[2] { inL[i], inR[i] };
            float out[2];
            for (size_t c = 0; c < 2; ++c)
            {
                const float lfo = std::sin ((float) ((phase + (c == 1 ? offset : 0.0f)) * twoPi));
                const float hz = juce::jlimit (20.0f, nyq, 700.0f * std::exp2 (lfo * depth * 2.5f));
                const float tn = std::tan (juce::MathConstants<float>::pi * hz / (float) sampleRate);
                const float a = (tn - 1.0f) / (tn + 1.0f);

                float x = in[c] + fb * last[c];
                for (size_t k = 0; k < (size_t) stages; ++k)
                {
                    const float y = a * x + x1[c][k] - a * y1[c][k];
                    x1[c][k] = x;
                    y1[c][k] = y;
                    x = y;
                }
                last[c] = x;
                out[c] = x;
            }
            advance (phase, inc);
            wetL[i] = out[0];
            wetR[i] = out[1];
        }
    }

private:
    double sampleRate = 48000.0, phase = 0.0;
    std::array<std::array<float, 12>, 2> x1 {}, y1 {};
    std::array<float, 2> last {};
};

//==============================================================================
class Flanger final : public Effect
{
public:
    void prepare (double sr) override
    {
        sampleRate = sr;
        for (auto& d : lines) d.prepare ((int) (0.015 * sr));
        reset();
    }

    void reset() override
    {
        for (auto& d : lines) d.reset();
        phase = 0.0;
        maxSmoothed = -1.0f;
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        const double inc = fxmap::modRateHz (s.p[0]) / sampleRate;
        const float depth = s.p[1] * 0.95f;
        const float fb = s.p[2] * 0.95f * (s.mode == FlangerNegative ? -1.0f : 1.0f);
        const float target = fxmap::flangerDelayMs (s.p[3]) * 0.001f * (float) sampleRate;
        if (maxSmoothed < 0.0f)
            maxSmoothed = target;
        const float k = 1.0f - std::exp (-1.0f / (0.03f * (float) sampleRate));

        for (int i = 0; i < n; ++i)
        {
            maxSmoothed += k * (target - maxSmoothed);
            const float in[2] { inL[i], inR[i] };
            float out[2];
            for (size_t c = 0; c < 2; ++c)
            {
                const float lfo01 = 0.5f + 0.5f * tri (phase + (c == 1 ? 0.25 : 0.0));
                const float d = maxSmoothed * (1.0f - depth * lfo01);
                const float y = lines[c].read (d);
                lines[c].push (in[c] + fb * y);
                out[c] = y;
            }
            advance (phase, inc);
            wetL[i] = out[0];
            wetR[i] = out[1];
        }
    }

private:
    double sampleRate = 48000.0, phase = 0.0;
    std::array<FxDelayLine, 2> lines;
    float maxSmoothed = -1.0f;
};

//==============================================================================
class RingMod final : public Effect
{
public:
    void prepare (double sr) override { sampleRate = sr; reset(); }
    void reset() override { carrier = { 0.0, 0.0 }; lfoPhase = 0.0; freqSmoothed = -1.0f; }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        const float target = fxmap::ringFreqHz (s.p[0]);
        if (freqSmoothed < 0.0f)
            freqSmoothed = target;
        const float spread = s.p[1];
        const double lfoInc = fxmap::ringLfoHz (s.p[2]) / sampleRate;
        const float lfoDepth = s.p[3] * 2.0f;   // octaves
        const int shape = juce::jlimit (0, 2, s.mode);
        const float k = 1.0f - std::exp (-1.0f / (0.02f * (float) sampleRate));
        const float split[2] { std::exp2 (-0.5f * spread), std::exp2 (0.5f * spread) };

        for (int i = 0; i < n; ++i)
        {
            freqSmoothed += k * (target - freqSmoothed);
            const float f = freqSmoothed * std::exp2 (std::sin ((float) (lfoPhase * twoPi)) * lfoDepth);
            advance (lfoPhase, lfoInc);

            const float in[2] { inL[i], inR[i] };
            float out[2];
            for (size_t c = 0; c < 2; ++c)
            {
                const double p = carrier[c];
                float car;
                switch (shape)
                {
                    case FxWaveTriangle: car = tri (p + 0.25); break;
                    case FxWaveSquare:   car = std::tanh (5.0f * std::sin ((float) (p * twoPi))) / std::tanh (5.0f); break;
                    default:             car = std::sin ((float) (p * twoPi)); break;
                }
                advance (carrier[c], juce::jmin (0.45, f * split[c] / sampleRate));
                out[c] = in[c] * car;
            }
            wetL[i] = out[0];
            wetR[i] = out[1];
        }
    }

private:
    double sampleRate = 48000.0, lfoPhase = 0.0;
    std::array<double, 2> carrier {};
    float freqSmoothed = -1.0f;
};

//==============================================================================
class Tremolo final : public Effect
{
public:
    void prepare (double sr) override { sampleRate = sr; reset(); }
    void reset() override { phase = 0.0; gain = { 1.0f, 1.0f }; }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double bpm) override
    {
        const int division = fxmap::divisionIndex (s.p[3]);
        const double hz = division > 0 ? syncedHz (division, bpm) : (double) fxmap::tremRateHz (s.p[0]);
        const double inc = hz / sampleRate;
        const float depth = s.p[1];
        const double offset = s.p[2] * 0.5;
        const int shape = juce::jlimit (0, 2, s.mode);
        const float k = 1.0f - std::exp (-1.0f / (0.0015f * (float) sampleRate));   // de-click

        for (int i = 0; i < n; ++i)
        {
            const float in[2] { inL[i], inR[i] };
            float out[2];
            for (size_t c = 0; c < 2; ++c)
            {
                const double p = phase + (c == 1 ? offset : 0.0);
                float u;   // 0..1
                switch (shape)
                {
                    case FxWaveTriangle: u = 0.5f + 0.5f * tri (p); break;
                    case FxWaveSquare:   u = (p - std::floor (p)) < 0.5 ? 1.0f : 0.0f; break;
                    default:             u = 0.5f + 0.5f * std::sin ((float) (p * twoPi)); break;
                }
                gain[c] += k * ((1.0f - depth * (1.0f - u)) - gain[c]);
                out[c] = in[c] * gain[c];
            }
            advance (phase, inc);
            wetL[i] = out[0];
            wetR[i] = out[1];
        }
    }

private:
    double sampleRate = 48000.0, phase = 0.0;
    std::array<float, 2> gain { 1.0f, 1.0f };
};

//==============================================================================
/** Cascade of first-order all-passes (ported from sim-u-ii's Disperser / HellKitty's BassPass). */
class Disperser final : public Effect
{
public:
    static constexpr int maxPoles = 100;

    void prepare (double sr) override { sampleRate = sr; reset(); }
    void reset() override
    {
        for (auto& c : x1) c.fill (0.0f);
        for (auto& c : y1) c.fill (0.0f);
        last = { 0.0f, 0.0f };
        intensity = -1.0f;
    }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        const float target = fxmap::disperserCoeff (s.p[0]);
        if (intensity < 0.0f)
            intensity = target;
        const float fb = fxmap::disperserFeedback (s.p[1]);
        const int poles = fxmap::disperserPoles (s.p[2]);
        const float smooth = 1.0f - std::exp (-1.0f / (0.2f * (float) sampleRate));
        const float hzPerUnit = 48000.0f / juce::MathConstants<float>::pi;
        const float* in[2] { inL, inR };
        float* out[2] { wetL, wetR };

        for (int i = 0; i < n; ++i)
        {
            intensity += (target - intensity) * smooth;
            // The corner is kept in Hz so other sample rates sound the same
            const float t = std::tan (juce::MathConstants<float>::pi
                                      * juce::jmin (std::atan (intensity) * hzPerUnit, (float) sampleRate * 0.45f) / (float) sampleRate);
            const float a = (1.0f - t) / (1.0f + t);
            for (size_t c = 0; c < 2; ++c)
            {
                float x = in[c][i] + fb * last[c];
                auto& xs = x1[c];
                auto& ys = y1[c];
                for (int k = 0; k < poles; ++k)
                {
                    const float y = a * (x + ys[(size_t) k]) - xs[(size_t) k];
                    xs[(size_t) k] = x;
                    ys[(size_t) k] = y;
                    x = y;
                }
                last[c] = x;
                out[c][i] = x;
            }
        }
    }

private:
    double sampleRate = 48000.0;
    std::array<std::array<float, maxPoles>, 2> x1 {}, y1 {};
    std::array<float, 2> last {};
    float intensity = -1.0f;
};

//==============================================================================
class Compressor final : public Effect
{
public:
    void prepare (double sr) override { comp.prepare (sr); }
    void reset() override { comp.reset(); }
    float getReductionDb() const override { return (float) comp.getBlockPeakReductionDb(); }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        using namespace fxmap;
        std::copy (inL, inL + n, wetL);
        std::copy (inR, inR + n, wetR);
        comp.setControls (compThresholdDb (s.p[0]), compRatio (s.p[1]), compAttackMs (s.p[2]),
                          compReleaseMs (s.p[3]), 6.0, 0.0, compMakeupDb (s.p[4]), s.mode == CompRms ? 1 : 0);
        float* ch[2] { wetL, wetR };
        comp.process (ch, 2, n);
    }

private:
    VcaCompressor comp;
};

//==============================================================================
/** Memoryless level-domain shaper: |x| in dB (floor..0) is mapped through the drawn curve, the sign is kept.
    Below the floor the curve's first gain continues linearly; above 0 dB it continues at unity slope. */
class Waveshaper final : public Effect
{
public:
    void prepare (double sr) override { sampleRate = sr; reset(); }
    void reset() override { dcIn = dcOut = { 0.0f, 0.0f }; builtPoints = -1; }

    void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                  const FxSlotSettings& s, double) override
    {
        using namespace fxmap;
        const float smooth = s.p[0];
        const float floorDb = shaperFloorDb (s.p[1]);
        bool changed = ! juce::exactlyEqual (smooth, builtSmooth) || s.curvePoints != builtPoints;
        for (int i = 0; i < s.curvePoints && ! changed; ++i)
            changed = ! juce::exactlyEqual (s.curve[(size_t) i].x, built[(size_t) i].x) || ! juce::exactlyEqual (s.curve[(size_t) i].y, built[(size_t) i].y);
        if (changed)
        {
            std::vector<CurvePoint> pts (s.curve.begin(), s.curve.begin() + s.curvePoints);
            if (pts.size() < 2) pts = defaultCurve();
            buildCurveTable (pts, smooth, table);
            built = s.curve;
            builtPoints = s.curvePoints;
            builtSmooth = smooth;
        }

        const float pre = juce::Decibels::decibelsToGain (shaperDriveDb (s.p[2]));
        const float post = juce::Decibels::decibelsToGain (shaperDriveDb (s.p[3]));
        const bool dcBlock = s.mode == ShaperDcBlock;
        const float range = -floorDb;
        const float floorLin = juce::Decibels::decibelsToGain (floorDb);
        const float floorGain = juce::Decibels::decibelsToGain (floorDb + table[0] * range) / floorLin;
        const float topDb = floorDb + table[curveTableSize - 1] * range;
        const float dcR = 1.0f - twoPi * 10.0f / (float) sampleRate;

        const float* in[2] { inL, inR };
        float* out[2] { wetL, wetR };
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
            {
                const float d = in[c][i] * pre;
                const float a = std::abs (d);
                float y;
                if (a <= floorLin)
                    y = d * floorGain;
                else
                {
                    const float db = 20.0f * std::log10 (a);
                    float outDb;
                    if (db >= 0.0f)
                        outDb = topDb + db;
                    else
                    {
                        const float u = (db - floorDb) / range * (float) (curveTableSize - 1);
                        const int k = juce::jlimit (0, curveTableSize - 2, (int) u);
                        const float f = u - (float) k;
                        outDb = floorDb + (table[(size_t) k] + f * (table[(size_t) k + 1] - table[(size_t) k])) * range;
                    }
                    y = std::copysign (std::pow (10.0f, outDb * 0.05f), d);
                }
                y *= post;
                if (dcBlock)
                {
                    const float o = y - dcIn[(size_t) c] + dcR * dcOut[(size_t) c];
                    dcIn[(size_t) c] = y;
                    dcOut[(size_t) c] = o;
                    y = o;
                }
                out[c][i] = y;
            }
    }

private:
    double sampleRate = 48000.0;
    std::array<float, curveTableSize> table {};
    std::array<CurvePoint, maxCurvePoints> built {};
    int builtPoints = -1;
    float builtSmooth = -1.0f;
    std::array<float, 2> dcIn {}, dcOut {};
};

//==============================================================================
std::unique_ptr<Effect> createEffect (int type)
{
    switch (type)
    {
        case FxReverb:  return std::make_unique<Reverb>();
        case FxChorus:  return std::make_unique<BbdChorus>();
        case FxDelay:   return std::make_unique<Delay>();
        case FxPhaser:  return std::make_unique<Phaser>();
        case FxFlanger: return std::make_unique<Flanger>();
        case FxRingMod: return std::make_unique<RingMod>();
        case FxTremolo: return std::make_unique<Tremolo>();
        case FxDisperser: return std::make_unique<Disperser>();
        case FxCompressor: return std::make_unique<Compressor>();
        case FxWaveshaper: return std::make_unique<Waveshaper>();
        case FxCosmos:  return std::make_unique<Cosmos>();
        case FxShimmer: return std::make_unique<Shimmer>();
        case FxSquash:  return std::make_unique<Squash>();
        default:        return nullptr;
    }
}

//==============================================================================
FxPool::FxPool (int size) : slots ((size_t) size) {}

void FxPool::prepare (double sr)
{
    const juce::ScopedLock lock (engineLock);
    sampleRate = sr;
    fadeStep = (float) (1.0 / (0.01 * sr));
    for (auto& slot : slots)
    {
        for (auto& e : slot.owned)
            e->prepare (sr);
        slot.fade = 0.0f;
        slot.mix = -1.0f;
        slot.current = FxNone;
    }
}

void FxPool::reset()
{
    for (auto& slot : slots)
    {
        for (auto& e : slot.engines)
            if (auto* engine = e.load())
                engine->reset();
        slot.fade = 0.0f;
    }
}

void FxPool::ensureEngine (int index, int type)
{
    if (index < 0 || index >= (int) slots.size() || type <= FxNone || type >= NumFxTypes)
        return;
    auto& slot = slots[(size_t) index];
    if (slot.engines[(size_t) type].load() != nullptr)
        return;
    auto engine = createEffect (type);
    if (engine == nullptr)
        return;
    const juce::ScopedLock lock (engineLock);
    if (sampleRate > 0.0)
        engine->prepare (sampleRate);
    slot.engines[(size_t) type].store (engine.get());   // ready before the audio thread can see it
    slot.owned.push_back (std::move (engine));
}

void FxPool::process (juce::AudioBuffer<float>& buffer, const int* chain, int count, const FxSlotSettings* settings, double bpm,
                      const FxModulator* mod)
{
    const int numCh = buffer.getNumChannels();
    if (numCh == 0 || count <= 0)
        return;

    for (int c = 0; c < count; ++c)
    {
        auto& slot = slots[(size_t) chain[c]];
        const auto gen = slot.generation.load (std::memory_order_relaxed);
        if (gen != slot.seenGeneration)
        {
            slot.seenGeneration = gen;
            slot.fade = 0.0f;
            slot.mix = -1.0f;
            slot.current = FxNone;
        }
    }

    float* left = buffer.getWritePointer (0);
    float* right = numCh > 1 ? buffer.getWritePointer (1) : nullptr;

    for (int start = 0; start < buffer.getNumSamples(); start += chunk)
    {
        const int n = juce::jmin (chunk, buffer.getNumSamples() - start);
        float* l = left + start;
        float* r = right != nullptr ? right + start : tmpR.data();
        if (right == nullptr)
            std::copy (l, l + n, tmpR.begin());

        for (int c = 0; c < count; ++c)
        {
            const int k = chain[c];
            if (mod != nullptr && mod->modulates (k))
            {
                auto moved = settings[k];
                mod->apply (k, start, moved);
                processSlot (slots[(size_t) k], moved, l, r, n, bpm);
            }
            else
                processSlot (slots[(size_t) k], settings[k], l, r, n, bpm);
        }

        if (right == nullptr)
            for (int i = 0; i < n; ++i)
                l[i] = 0.5f * (l[i] + tmpR[(size_t) i]);
    }
}

void FxPool::processSlot (Slot& slot, const FxSlotSettings& s, float* l, float* r, int n, double bpm)
{
    // Type change: fade the old engine out first, then switch and start the new one clean
    if (slot.current != s.type && slot.fade <= 0.0f)
        slot.current = s.type;

    auto* engine = slot.current > FxNone && slot.current < NumFxTypes ? slot.engines[(size_t) slot.current].load() : nullptr;
    const bool wanted = s.on && s.type != FxNone && slot.current == s.type && engine != nullptr;
    if ((! wanted && slot.fade <= 0.0f) || engine == nullptr)
    {
        slot.fade = 0.0f;
        slot.meter.store (0.0f, std::memory_order_relaxed);
        return;
    }
    if (slot.fade <= 0.0f)
        engine->reset();

    engine->process (l, r, wetL.data(), wetR.data(), n, s, bpm);
    slot.meter.store (engine->getReductionDb(), std::memory_order_relaxed);

    const float mixTarget = juce::jlimit (0.0f, 1.0f, s.mix);
    slot.mix = slot.mix < 0.0f ? mixTarget : slot.mix + 0.3f * (mixTarget - slot.mix);
    const float mix = slot.mix;
    const float dryGain = mix < 0.5f ? 1.0f : 2.0f * (1.0f - mix);
    const float wetGain = mix > 0.5f ? 1.0f : 2.0f * mix;
    const float norm = fxInfo (slot.current).averageMix ? 1.0f / juce::jmax (1.0f, dryGain + wetGain) : 1.0f;

    const float target = wanted ? 1.0f : 0.0f;
    for (int i = 0; i < n; ++i)
    {
        slot.fade = slot.fade < target ? juce::jmin (target, slot.fade + fadeStep) : juce::jmax (target, slot.fade - fadeStep);
        const float ol = (dryGain * l[i] + wetGain * wetL[(size_t) i]) * norm;
        const float orr = (dryGain * r[i] + wetGain * wetR[(size_t) i]) * norm;
        l[i] += slot.fade * (ol - l[i]);
        r[i] += slot.fade * (orr - r[i]);
    }
}

} // namespace moderfx
