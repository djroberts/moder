#pragma once
// Ported from the Nephilim rack (CompVCA).

#include <algorithm>
#include <array>
#include <cmath>

//==============================================================================
// CompVCA -- behavioural feedforward VCA compressor for the rack. Like
// filterStandard this is a plain DSP design, not a transcribed circuit.
//
//   stereo-linked detector (max of channels) -> optional sidechain HPF
//   (12 dB/oct matched-z, 20..500 Hz) -> peak or RMS level -> dB ->
//   quadratic soft-knee static curve -> attack/release ballistics on the
//   gain reduction (dB domain) -> smoothed gain + makeup.
//
// Why the detector never converts raw rectified samples to dB: |x| dives
// ~100 dB at every zero crossing, twice per cycle, and any per-sample dB
// conversion of that wobbles the gain at audio rate -> gross distortion.
// The peak detector therefore runs through a FIXED fast linear de-ripple
// follower (2 ms rise / 50 ms fall) that smears the dips out before the
// log. The user's attack/release knobs are NOT used here -- they act on
// the gain-reduction signal in the dB domain, one set of ballistics, which
// is what a real VCA gain computer does. This keeps the gain clean at
// the fastest attack: the de-ripple stage alone guarantees a smooth level.
class VcaCompressor
{
public:
    void prepare (double newSampleRate)
    {
        sampleRate = std::isfinite (newSampleRate) && newSampleRate > 0.0 ? newSampleRate : 48000.0;
        reset();
    }

    void reset()
    {
        rippleEnv = 0.0;
        rmsMean = 0.0;
        grDb = blockPeakGrDb = 0.0;
        makeupSmoothed = makeupDb;
        for (auto& state : hpfZ)
            state = { 0.0, 0.0 };
    }

    void setControls (double newThresholdDb, double newRatio, double newAttackMs,
                      double newReleaseMs, double newKneeDb, double newHpfHz,
                      double newMakeupDb, int newDetector)
    {
        thresholdDb = juceLikeClamp (newThresholdDb, -60.0, 0.0);
        ratio = juceLikeClamp (newRatio, 1.0, 20.0);
        attackMs = juceLikeClamp (newAttackMs, 0.1, 100.0);
        releaseMs = juceLikeClamp (newReleaseMs, 1.0, 2500.0);
        kneeDb = juceLikeClamp (newKneeDb, 0.0, 24.0);
        hpfHz = juceLikeClamp (newHpfHz, 0.0, 500.0);
        makeupDb = juceLikeClamp (newMakeupDb, 0.0, 24.0);
        detector = newDetector == 1 ? 1 : 0;
    }

    // Process one stereo block in place; stereo-linked gain applies to both
    // channels. Returns nothing; read the meter via getBlockPeakReductionDb().
    void process (float* const* channels, int numChannels, int numSamples)
    {
        blockPeakGrDb = 0.0;
        if (channels == nullptr || numChannels <= 0 || numSamples <= 0) return;
        const int nChannels = std::min (2, numChannels);

        // Sidechain HPF (12 dB/oct matched-z) coefficient, recomputed per block.
        const double hpPole = hpfHz > 0.0 ? std::exp (-2.0 * kPi * juceLikeClamp (hpfHz, 1.0, 0.45 * sampleRate) / sampleRate) : 0.0;
        // Fixed linear de-ripple for the peak detector: fast enough to track
        // musical peaks, slow enough that |x|'s zero-crossing dips never reach
        // the log. Independent of the user's attack control on purpose.
        const double rippleAttack  = 1.0 - std::exp (-1.0 / (0.002 * sampleRate));
        const double rippleRelease = 1.0 - std::exp (-1.0 / (0.050 * sampleRate));
        // User ballistics, applied in the dB domain to the gain reduction.
        const double attackStep  = 1.0 - std::exp (-1.0 / (std::max (attackMs, 0.1) * 0.001 * sampleRate));
        const double releaseStep = 1.0 - std::exp (-1.0 / (std::max (releaseMs, 1.0) * 0.001 * sampleRate));
        const double rmsCoef = std::exp (-1.0 / (0.03 * sampleRate)); // ~30 ms RMS window
        const double makeupCoef = std::exp (-1.0 / (0.005 * sampleRate));

        for (int i = 0; i < numSamples; ++i)
        {
            // ---- detector: stereo-linked rectified level after the HPF ----
            double linked = 0.0;
            for (int ch = 0; ch < nChannels; ++ch)
            {
                if (auto* data = channels[ch])
                {
                    double x = (double) data[i];
                    if (hpPole > 0.0)
                        x = sidechainHpf (x, hpfZ[(size_t) ch], hpPole);
                    linked = std::max (linked, std::abs (x));
                }
            }

            // ---- level detection, THEN a single dB conversion ----
            double levelTargetDb;
            if (detector == 1)
            {
                rmsMean = rmsCoef * rmsMean + (1.0 - rmsCoef) * linked * linked;
                levelTargetDb = 10.0 * std::log10 (std::max (rmsMean, 1.0e-12));
            }
            else
            {
                rippleEnv += (linked > rippleEnv ? rippleAttack : rippleRelease) * (linked - rippleEnv);
                levelTargetDb = 20.0 * std::log10 (std::max (rippleEnv, 1.0e-6));
            }

            // ---- static curve with soft knee ----
            const double targetGrDb = gainReductionAt (levelTargetDb);

            // ---- ballistics on the gain reduction, in the dB domain ----
            grDb += (targetGrDb > grDb ? attackStep : releaseStep) * (targetGrDb - grDb);
            blockPeakGrDb = std::max (blockPeakGrDb, grDb);

            makeupSmoothed += makeupCoef * (makeupDb - makeupSmoothed);
            // GR is attenuation: negative dB, makeup adds back on top.
            const double gain = std::pow (10.0, (makeupSmoothed - grDb) / 20.0);

            for (int ch = 0; ch < nChannels; ++ch)
                if (auto* data = channels[ch])
                    data[i] = (float) ((double) data[i] * gain);
        }
    }

    double getBlockPeakReductionDb() const { return blockPeakGrDb; }
    double getGainReductionDb() const { return grDb; }

    // Static curve: output dB for input dB at the current threshold/ratio/knee.
    // Public + static so tests can verify knee continuity and slopes directly.
    static double outputLevelDb (double inputDb, double thresholdDb, double ratio, double kneeDb)
    {
        if (ratio <= 1.0)
            return inputDb;
        const double half = 0.5 * std::max (kneeDb, 0.0);
        if (half <= 0.0)
            return inputDb <= thresholdDb ? inputDb : thresholdDb + (inputDb - thresholdDb) / ratio;
        if (inputDb <= thresholdDb - half)
            return inputDb;
        if (inputDb < thresholdDb + half)
        {
            const double d = inputDb - (thresholdDb - half); // 0..knee
            return inputDb - (1.0 - 1.0 / ratio) * d * d / (2.0 * half * 2.0);
        }
        return thresholdDb + (inputDb - thresholdDb) / ratio;
    }

    double gainReductionAt (double inputDb) const
    {
        return std::max (0.0, inputDb - outputLevelDb (inputDb, thresholdDb, ratio, kneeDb));
    }

private:
    // Two cascaded one-pole highpasses (12 dB/oct total) on the detector path.
    static double sidechainHpf (double x, std::array<double, 2>& z, double pole)
    {
        const double a = 0.5 * (1.0 + pole); // unity-gain HP normalisation
        for (auto& z1 : z)
        {
            const double hp = a * (x - z1);
            z1 = x - hp;
            x = hp;
        }
        return x;
    }

    static double juceLikeClamp (double v, double lo, double hi)
    {
        return std::isfinite (v) ? std::min (std::max (v, lo), hi) : 0.5 * (lo + hi);
    }

    static constexpr double kPi = 3.14159265358979323846;

    double sampleRate = 48000.0;
    double thresholdDb = -18.0, ratio = 2.0, attackMs = 5.0, releaseMs = 300.0;
    double kneeDb = 6.0, hpfHz = 0.0, makeupDb = 0.0;
    int detector = 0; // 0 = peak, 1 = RMS

    double rippleEnv = 0.0, grDb = 0.0, blockPeakGrDb = 0.0, rmsMean = 0.0;
    double makeupSmoothed = 0.0;
    std::array<std::array<double, 2>, 2> hpfZ {}; // per-channel HPF state
};
