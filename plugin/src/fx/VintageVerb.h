#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace moderfx
{
/** Reverb engines ported from the Nephilim VerbAmp module (double precision, RT60 lives in the loop gain).
    - VintageSpring: input-driven dispersive waveguide with drip (Nephilim "Quad" spring).
    - VintageSpace:  8-line orthogonal FDN; plate (bare, bright) or lush modulated hall. */
namespace vintage
{
constexpr double pi = 3.14159265358979323846;

class Spring
{
public:
    static constexpr size_t sections = 48;

    void assign (double rate, double seconds)
    {
        sampleRate = rate;
        const double scale = seconds / 0.0377;
        const double reflectionSeconds = 0.033 + (seconds - 0.0377) * 0.18;
        buffer.assign (size_t (std::max (2.0, std::round (reflectionSeconds * rate))), 0.0);
        travelSamples = double (buffer.size());
        const double reference = 2.0 * pi * 900.0 / rate;
        for (size_t i = 0; i < sections; ++i)
        {
            const double corner = std::min (0.40 * rate,
                (4250.0 + 450.0 * double (i) / double (sections - 1)) / std::pow (scale, 0.12));
            const double radius = std::exp (-pi * 850.0 / rate);
            const double angle = 2.0 * pi * corner / rate;
            auto& s = wire[i];
            s.a1 = -2.0 * radius * std::cos (angle);
            s.a2 = radius * radius;
            for (double sign : { -1.0, 1.0 })
                travelSamples += (1.0 - radius * radius)
                    / (1.0 + radius * radius - 2.0 * radius * std::cos (reference + sign * angle));
        }
        lowpass = -std::expm1 (-2.0 * pi * 6200.0 / rate);
        highpass = -std::expm1 (-2.0 * pi * 120.0 / rate);
        pickupPole = -std::expm1 (-2.0 * pi * 1600.0 / rate);
    }

    void reset()
    {
        std::fill (buffer.begin(), buffer.end(), 0.0);
        position = 0; damping = dc = pickup = 0.0; cachedLength = -1.0;
        for (auto& s : wire) s.z1 = s.z2 = 0.0;
    }

    double process (double input, double rt60)
    {
        if (! juce::exactlyEqual (rt60, cachedLength))
        {
            feedback = std::pow (0.001, travelSamples / (sampleRate * rt60));
            cachedLength = rt60;
        }
        const double reflected = buffer[position];
        double wave = 0.22 * input - feedback * reflected;
        for (auto& s : wire) wave = s.process (wave);
        damping += lowpass * (wave - damping);
        dc += highpass * (damping - dc);
        const double arrival = damping - dc;
        buffer[position] = arrival;
        if (++position == buffer.size()) position = 0;
        pickup += pickupPole * (reflected - pickup);
        return 0.18 * arrival + 1.6 * reflected - 1.05 * pickup;
    }

private:
    struct Section
    {
        double a1 = 0.0, a2 = 0.0, z1 = 0.0, z2 = 0.0;
        double process (double x)
        {
            const double y = a2 * x + z1;
            z1 = a1 * (x - y) + z2;
            z2 = x - a2 * y;
            if (std::abs (z1) < 1e-30) z1 = 0.0;
            if (std::abs (z2) < 1e-30) z2 = 0.0;
            return y;
        }
    };
    std::array<Section, sections> wire;
    std::vector<double> buffer;
    size_t position = 0;
    double damping = 0.0, dc = 0.0, pickup = 0.0;
    double lowpass = 0.0, highpass = 0.0, pickupPole = 0.0;
    double sampleRate = 48000.0, travelSamples = 0.0;
    double cachedLength = -1.0, feedback = 0.0;
};

/** Three springs of unequal length per channel, plus the shared send shaping. */
class SpringTank
{
public:
    void prepare (double rate)
    {
        // Right bank uses different wire lengths so the two tails genuinely diverge (stereo width)
        constexpr std::array<std::array<double, 3>, 2> seconds {{ { 0.0311, 0.0377, 0.0439 },
                                                                  { 0.0347, 0.0419, 0.0487 } }};
        for (size_t c = 0; c < 2; ++c)
            for (size_t i = 0; i < 3; ++i)
                springs[c][i].assign (rate, seconds[c][i]);
        reset();
    }
    void reset() { for (auto& ch : springs) for (auto& s : ch) s.reset(); }
    void process (double inL, double inR, double rt60, double& wetL, double& wetR)
    {
        constexpr double g = 1.6;
        double l = 0.0, r = 0.0;
        for (auto& s : springs[0]) l += s.process (inL * g, rt60);
        for (auto& s : springs[1]) r += s.process (inR * g, rt60);
        wetL = l; wetR = r;
    }
private:
    std::array<std::array<Spring, 3>, 2> springs;
};

class Space
{
    struct Delay
    {
        std::vector<double> data;
        size_t pos = 0;
        void prepare (size_t size) { data.assign (std::max (size_t (4), size), 0.0); pos = 0; }
        void reset() { std::fill (data.begin(), data.end(), 0.0); pos = 0; }
        double read (double samples) const
        {
            double at = double (pos) - samples;
            if (at < 0.0) at += double (data.size());
            const size_t i = size_t (at);
            const double fraction = at - double (i);
            return data[i] + fraction * (data[(i + 1) % data.size()] - data[i]);
        }
        void write (double x) { data[pos] = x; if (++pos == data.size()) pos = 0; }
    };
    struct Diffuser
    {
        Delay delay;
        double process (double x, double g)
        {
            const double d = delay.data[delay.pos];
            const double y = d - g * x;
            delay.write (x + g * y);
            return y;
        }
    };

public:
    void prepare (double rate, bool isHall)
    {
        fs = rate; hall = isHall;
        constexpr std::array<double, 8> hallTimes {{ .0533, .0617, .0713, .0799, .0893, .1013, .1139, .1277 }};
        constexpr std::array<double, 8> plateTimes {{ .0193, .0239, .0293, .0317, .0371, .0419, .0473, .0539 }};
        constexpr std::array<double, 4> diffusionTimes {{ .0047, .0061, .0093, .0137 }};
        constexpr std::array<double, 8> bloomTimes {{ .0083, .0117, .0149, .0191, .0097, .0163, .0211, .0239 }};
        predelay.prepare (size_t (std::round (fs * (hall ? .038 : .008))));
        for (size_t i = 0; i < loopDiffusion.size(); ++i)
            loopDiffusion[i].delay.prepare (size_t (std::round (fs * bloomTimes[i])));
        for (size_t i = 0; i < outputDiffusion.size(); ++i)
            outputDiffusion[i].delay.prepare (size_t (std::round (fs * (.0073 + .0048 * double (i)))));
        for (size_t i = 0; i < diffusion.size(); ++i)
            diffusion[i].delay.prepare (size_t (std::round (fs * diffusionTimes[i] * (hall ? 1.0 : .57))));
        for (size_t i = 0; i < lines.size(); ++i)
        {
            base[i] = std::round (fs * (hall ? hallTimes[i] : plateTimes[i]));
            depth[i] = fs * (hall ? .00105 : .000045) * (1.0 + .07 * double (i));
            lines[i].prepare (size_t (std::ceil (base[i] + depth[i])) + 4);
            const double angle = 2.0 * pi * (.071 + .0137 * double (i)) / fs;
            rotationCos[i] = std::cos (angle); rotationSin[i] = std::sin (angle);
        }
        dampingPole = -std::expm1 (-2.0 * pi * (hall ? 3600.0 : 6800.0) / fs);
        airPole = -std::expm1 (-2.0 * pi * 5200.0 / fs);
        bassPole = -std::expm1 (-2.0 * pi * 110.0 / fs);
        reset();
    }

    void reset()
    {
        predelay.reset();
        for (auto& d : diffusion) d.delay.reset();
        for (auto& d : lines) d.reset();
        for (auto& d : loopDiffusion) d.delay.reset();
        for (auto& d : outputDiffusion) d.delay.reset();
        airL = airR = 0.0;
        low.fill (0.0); bass.fill (0.0); cachedLength = -1.0; ticks = 0;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const double angle = 2.0 * pi * double (i) / double (lines.size());
            phaseCos[i] = std::cos (angle); phaseSin[i] = std::sin (angle);
        }
    }

    void process (double input, double length, double& left, double& right)
    {
        if (! juce::exactlyEqual (length, cachedLength))
        {
            for (size_t i = 0; i < lines.size(); ++i)
            {
                const double travel = base[i] + (hall ? double (loopDiffusion[i].delay.data.size()) : 0.0);
                gain[i] = std::pow (.001, travel / (fs * length));
            }
            cachedLength = length;
        }
        const double delayed = predelay.data[predelay.pos];
        predelay.write (input);
        double diffuse = delayed;
        for (auto& d : diffusion) diffuse = d.process (diffuse, hall ? .72 : .76);
        std::array<double, 8> wave;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const double s = phaseSin[i], c = phaseCos[i];
            phaseSin[i] = s * rotationCos[i] + c * rotationSin[i];
            phaseCos[i] = c * rotationCos[i] - s * rotationSin[i];
            double tap = lines[i].read (base[i] + depth[i] * s);
            if (hall) tap = loopDiffusion[i].process (tap, .64);
            low[i] += dampingPole * (tap - low[i]);
            bass[i] += bassPole * (low[i] - bass[i]);
            wave[i] = gain[i] * (low[i] - (hall ? .05 : .16) * bass[i]);
            if (std::abs (wave[i]) < 1e-30) wave[i] = 0.0;
        }
        constexpr double norm = .3535533905932737622;
        left = norm * (wave[0] + wave[1] - wave[2] - wave[3] + wave[4] + wave[5] - wave[6] - wave[7]);
        right = norm * (wave[0] - wave[1] - wave[2] + wave[3] - wave[4] + wave[5] + wave[6] - wave[7]);
        if (hall)
        {
            left = outputDiffusion[0].process (left, .68);
            left = outputDiffusion[1].process (left, .68);
            right = outputDiffusion[2].process (right, .68);
            right = outputDiffusion[3].process (right, .68);
            airL += airPole * (left - airL); airR += airPole * (right - airR);
            left = 1.35 * airL; right = 1.35 * airR;
        }
        for (size_t stride = 1; stride < wave.size(); stride *= 2)
            for (size_t start = 0; start < wave.size(); start += 2 * stride)
                for (size_t j = 0; j < stride; ++j)
                {
                    const double a = wave[start + j], b = wave[start + j + stride];
                    wave[start + j] = a + b; wave[start + j + stride] = a - b;
                }
        constexpr std::array<double, 8> injection {{ 1, -1, 1, 1, -1, 1, -1, -1 }};
        for (size_t i = 0; i < lines.size(); ++i)
            lines[i].write (norm * (wave[i] + .6 * injection[i] * diffuse));
        if (++ticks == 4096)
        {
            ticks = 0;
            for (size_t i = 0; i < lines.size(); ++i)
            {
                const double inv = 1.0 / std::hypot (phaseSin[i], phaseCos[i]);
                phaseSin[i] *= inv; phaseCos[i] *= inv;
            }
        }
    }

private:
    double fs = 48000.0, dampingPole = 0.0, bassPole = 0.0, cachedLength = -1.0;
    bool hall = true;
    unsigned ticks = 0;
    Delay predelay;
    std::array<Diffuser, 4> diffusion;
    std::array<Diffuser, 8> loopDiffusion;
    std::array<Diffuser, 4> outputDiffusion;
    double airPole = 0.0, airL = 0.0, airR = 0.0;
    std::array<Delay, 8> lines;
    std::array<double, 8> base {}, depth {}, gain {}, low {}, bass {};
    std::array<double, 8> phaseSin {}, phaseCos {}, rotationSin {}, rotationCos {};
};
} // namespace vintage
} // namespace moderfx
