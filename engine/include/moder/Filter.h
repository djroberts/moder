#pragma once

#include "moder/Halfband.h"

#include <array>
#include <cstdint>

namespace moder {

// Filter types (from aptum). Parameter choice order: append only, indices are saved in state.
enum FilterType : int {
    FilterJunoLp = 0, // Juno IR3109 4-pole ladder, resonant to self-oscillation
    FilterJunoHp,     // Juno 1-pole HPF (continuous) + resonance bump
    FilterLp12, FilterLp18, FilterLp24,
    FilterBp12, FilterBp18, FilterBp24,
    FilterHp12, FilterHp18, FilterHp24,
    FilterJp4Lp,      // Jupiter-4 OTA 4-pole ladder, gritty, screams into self-oscillation
    FilterJp6Lp,      // Jupiter-6: two resonant 2-pole SVF sections (IR3109), LP+LP
    FilterJp6Bp,      //   LP section into HP section
    FilterJp6Hp,      //   HP+HP
    FilterJp8Lp12,    // Jupiter-8 IR3109 ladder, output from pole 2 (feedback still from pole 4)
    FilterJp8Lp24,    // Jupiter-8 IR3109 ladder, output from pole 4; resonance stops short of oscillation
    FilterSemLp,      // Oberheim SEM: 2-pole OTA state-variable, resonance = less damping (never oscillates)
    FilterSemBp,
    FilterSemNotch,   //   LP + HP (the mode knob's centre)
    FilterSemHp,
    FilterMs20Lp,     // Korg MS-20 (Korg35): 2-pole Sallen-Key, diode-clipped feedback, screams into oscillation
    FilterMs20Hp,     //   the matching high-pass (same loop, mirrored one-poles)
    FilterMoogLp24,   // Moog transistor ladder, Newton-solved ZDF, self-oscillates at full resonance
    FilterMoogLp12,   //   output from pole 2 (feedback still from pole 4)
    FilterMoogBp,     //   pole mix: 2-pole HP x 2-pole LP
    FilterMoogHp,     //   pole mix: 4-pole HP
    FilterSteinerLp,  // Steiner-Parker Synthacon: 12 dB diode-bridge multimode, diode-clipped feedback, screams
    FilterSteinerBp,  //   same core, band-pass node
    FilterSteinerHp,  //   same core, high-pass node
    FilterDisperser,  // Misc: cascade of first-order all-passes (cutoff = corner, res = feedback)
    FilterCombPos,    // Misc: feedback comb, pitch = cutoff, res = feedback (positive)
    FilterCombNeg,    //   feedback comb, inverted feedback (hollow, odd harmonics)
    FilterCombFf,     //   feed-forward comb (notches), res = depth
    FilterDistComb,   //   feedback comb with a damped tanh in the loop (res = feedback / drive)
    FilterNotch,      //   12 dB band-reject, res = narrower
    FilterDualBp,     //   two band-passes an octave apart around the cutoff
    FilterDualNotch,  //   two notches an octave apart around the cutoff
    FilterFormantA,   //   two-band vowel formant filter "ah"; cutoff shifts the formants (1 kHz = natural)
    FilterFormantI,   //   vowel "ee"
    FilterFormantU,   //   vowel "oo"
    FilterSampleHold, //   sample-and-hold decimator, cutoff = hold rate
    FilterSid6581Lp,  // Vintage: the C64 chip's filter (hellkitty Filter64 / reDIP-SID): a 2-integrator state variable
    FilterSid6581Bp,  //   stepped at the chip's 1 MHz clock; 6581 = its uneven cutoff DAC + tanh curve (a floor
    FilterSid6581Hp,  //   near 100 Hz, small glitches), soft resonance, output clipping
    FilterSid8580Lp,  //   8580: linear cutoff (to ~12 kHz), its resonance curve
    FilterSid8580Bp,
    FilterSid8580Hp,
    kNumFilterTypes
};

constexpr bool isCombFilter(int type) noexcept { return type >= FilterCombPos && type <= FilterDistComb; }

struct FilterSettings {
    int type = FilterLp24;
    float cutoff = 1000.0f; // Hz
    float res = 0.0f;       // 0..1
    float drive = 0.0f;     // 0..1
    float keyTrack = 0.0f;  // 0..1 (1 = cutoff follows the keyboard 1:1, around C4)
    float cutoffModOct = 0.0f; // modulation, octaves on top of cutoff: ramped across the block, not glided
};

// One stereo filter, ported from aptum's FilterSlot. All topologies are zero-delay-feedback (TPT):
//   Juno LP  4 trapezoidal one-poles in a ladder with tanh-limited feedback (IR3109 style)
//   Juno HP  the Juno-106 HPF's 1-pole high-pass, made continuous, plus a resonant bump
//   LP/BP/HP 12 = one state-variable filter (SVF), 18 = SVF + one-pole, 24 = two SVFs
//   JP-4/JP-8    OTA ladder: 4 tanh-saturating stages + feedback, solved implicitly each sample
//   SEM          2-pole state-variable with saturating OTA integrators; never self-oscillates
//   JP-6         two resonant 2-pole SVF sections in series, OTA-limited inputs
//   Moog         transistor ladder, Newton-Raphson on all four stage voltages (exact ZDF)
//   MS-20        Korg35 Sallen-Key 2-pole with a diode-clipped feedback path
//   Steiner      Steiner-Parker 12 dB multimode, Newton-solved 2x2 nonlinear system
// Nonlinear types and any filter with drive run at 2x through a polyphase IIR halfband, so the
// saturation doesn't alias; the linear types stay at the base rate. Once a filter goes 2x it stays
// there until reset() so a drive sweep through 0 can't click.
//
// The comb types need a delay line per channel. They are big, so the filter doesn't own them: the
// owner lends two (setCombLines); without them a comb type passes the signal through.
class FilterSlot {
public:
    static constexpr int kControlInterval = 16;
    static constexpr int kMaxDisperserPoles = 100;
    static constexpr double kParamSmoothingSeconds = 0.003;
    static constexpr double kCutoffSmoothingSeconds = 0.03; // knob glide: host / UI updates arrive once per block
                                                            // (modulation bypasses it, see cutoffModOct)

    void prepare(double sampleRate);
    void reset() noexcept;

    // Delay lines for the comb types: `mask + 1` floats each (a power of two), or nullptr.
    void setCombLines(float* left, float* right, int mask) noexcept;

    // In place on l / r (r may be nullptr). Applies drive. midiNote drives the key tracking.
    void process(const FilterSettings&, float* l, float* r, int numSamples, float midiNote) noexcept;

    // A/B switch for tests: false keeps every type at the base rate.
    void setOversamplingAllowed(bool allowed) noexcept { oversamplingAllowed_ = allowed; }

    // For displays: the small-signal impulse response of a fresh filter (mono, no noise, key tracking off),
    // with the resonance held just short of self-oscillation so the drawn curve stays finite.
    // Not real-time safe (allocates the comb lines).
    static void impulseResponse(const FilterSettings&, double sampleRate, float* out, int numSamples);

private:
    struct Svf {
        double k = 1.414, a1 = 0, a2 = 0, a3 = 0;
    };
    struct Chan {
        std::array<double, 4> ladder{};
        double sidLp = 0, sidBp = 0, sidHp = 0, sidClock = 0; // chip filter: integrators, 1 MHz clock remainder
        std::array<double, 5> otaEst{}; // OTA ladder: last input + stage outputs, for the tanh linearisation
        double svf1a = 0, svf2a = 0, svf1b = 0, svf2b = 0, onePole = 0;
        std::array<double, kMaxDisperserPoles> dispX{}, dispY{}; // Disperser all-pass states
        double dispLast = 0;
        int wpos = 0;
        double lpState = 0, shPhase = 0, shHold = 0;
    };

    void updateCoefficients(int type, double cutoffHz, double res) noexcept;
    double tick(Chan&, int channel, double x, int type) noexcept;

    static void setSvf(Svf&, double g, double k) noexcept;
    static double svfTick(const Svf&, double x, double& ic1, double& ic2, double& bp, double& hp) noexcept;
    double onePoleLp(double x, double& z) const noexcept;
    double otaLadderTick(Chan&, double x, bool tapPole2) noexcept;
    double semTick(Chan&, double x, int type) noexcept;
    double moogTick(Chan&, double x, int type) noexcept;
    static bool isMoog(int type) noexcept { return type >= FilterMoogLp24 && type <= FilterMoogHp; }
    double ms20Tick(Chan&, double x, bool highpass) noexcept;
    double steinerTick(Chan&, double x, int type) noexcept;
    static bool isSteiner(int type) noexcept { return type >= FilterSteinerLp && type <= FilterSteinerHp; }
    double oversampledTick(int channel, float x, int type) noexcept; // drive + tick at 2x
    double disperserTick(Chan&, double x) noexcept;
    double combTick(Chan&, int channel, double x, int type) noexcept;
    double miscTick(Chan&, double x, int type) noexcept;
    double nextNoise() noexcept;

    // Feedback gain at full resonance for the ladder types (0 for the others).
    static double ladderMaxK(int type) noexcept;
    // Types that saturate inside the loop (and so need oversampling even without drive).
    static bool isNonlinear(int type) noexcept;

    double fs_ = 48000.0;
    double rate_ = 48000.0; // rate the filter core runs at: fs, or 2 fs when oversampling
    bool oversampling_ = false;
    bool oversamplingAllowed_ = true;
    std::array<Halfband2x, 2> halfbands_{};
    double g_ = 0.0, G_ = 0.0;         // prewarped cutoff, one-pole gain g/(1+g)
    double ladderK_ = 0.0;             // Juno LP / JP ladder feedback
    double ladderComp_ = 1.0;          // JP ladder input gain (passband loss compensation)
    double ladderInvSat_ = 1.0;        // JP ladder: 1 / OTA stage clip level
    double jp6InvSat_ = 1.0;           // JP-6: 1 / section input clip level
    double semK_ = 1.6;                // SEM damping (2 / Q)
    double moogK_ = 0.0;               // Moog ladder feedback (4 = linear self-oscillation)
    double moogComp_ = 1.0;            // Moog ladder input gain (partial bass compensation)
    double ms20K_ = 0.0;               // MS-20 feedback gain (2 = oscillation edge)
    double steinerK_ = 0.0;            // Steiner-Parker feedback gain (2 = oscillation edge)
    int dispPoles_ = 48;
    double combDelay_ = 100.0, combFb_ = 0.0, shInc_ = 1.0; // comb delay (samples), feedback; sample-hold increment
    double dispA_ = 0.0, dispFb_ = 0.0;                      // Disperser all-pass coefficient and feedback
    double humpGain_ = 0.0;                                  // Juno HP resonance bump
    double sidW0_ = 0.0, sidInvQ_ = 1.0;                     // chip filter: integrator gain per 1 MHz cycle, 1 / Q
    double sidTick(Chan&, double x, int type) noexcept;
    static bool isSid(int type) noexcept { return type >= FilterSid6581Lp && type <= FilterSid8580Hp; }
    Svf svfA_, svfB_;

    std::array<Chan, 2> chans_{};
    std::array<float*, 2> combLine_{};
    int combMask_ = 0;
    double modOct_ = 0.0; // cutoff modulation reached at the end of the last block
    double smoothedLog2Hz_ = 0.0, smoothedRes_ = 0.0, smoothCoeff_ = 0.1, cutoffCoeff_ = 0.02;
    float smoothedDrive_ = 0.0f;
    float driveGain_ = 1.0f, makeup_ = 1.0f; // from smoothedDrive_, refreshed per control tick
    bool primed_ = false;                    // first block jumps straight to the target (no glide on note start)
    int controlCountdown_ = 0;
    std::uint32_t noiseState_ = 0x1234567;
    double noiseAmount_ = 2.0e-6; // seeds self-oscillation
};

} // namespace moder
