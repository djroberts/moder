#pragma once

#include "moder/Wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace moder {

// Oscillator character models for the basic shapes (ported from aptum). Order is saved in state: append only.
enum class AnalogModel : int {
    Ideal = 0, // textbook band-limited shapes (the built-in tables)
    MiniD,     // Moog Model D-style discrete ramp core
    Curtis,    // Curtis CEM3340-style chip VCO (Prophet-5 rev3 era)
    SSM,       // SSM2030-style chip VCO (Prophet-5 rev2 era)
    SEM,       // Oberheim SEM-style discrete VCO
    Juno,      // Roland Juno-style DCO
    Count
};

// Shapes an analog model provides. PulseSaw is a linear ramp through the model's filters:
// pulse = PulseSaw(p) - PulseSaw(p + width) (the filters are linear, so this is the filtered pulse).
enum class AnalogShape : int { Saw = 0, PulseSaw, Triangle, Sine, Count };

// Physical-ish description of an oscillator's waveform character. Times in microseconds and filters in Hz,
// so the resulting shape depends on the note frequency - like the hardware. Values are informed estimates.
struct ShapeModel {
    const char* name;
    float rampCurve;  // exponential-charge curvature of the saw ramp at kModelRefHz (0 = linear)
    float curveTrack; // curvature scales with (refHz / f)^curveTrack (0 = constant, e.g. DCO)
    float resetUs;    // saw flyback (capacitor discharge) time
    float spike;      // overshoot below the floor right after reset (fraction of full scale)
    float spikeUs;    // decay time of that overshoot
    float triSkew;    // triangle rise/fall asymmetry (-0.2 .. 0.2)
    float triRound;   // triangle peak rounding, static (0 .. 1)
    float triNotch;   // depth of the reset glitch at the triangle peak (saw-core chips); width = resetUs
    float triSlewUs;  // shaper slew: peaks rounded over this time, so rounding grows with pitch
    float sineShape;  // 0 = ideal tri->sine shaper, 1 = diff-pair tanh shaper (more THD)
    float drive;      // output stage soft saturation (0 = none)
    float couplingHz; // AC-coupling high-pass: droop / tilt (0 = DC coupled)
    float bufferLpHz; // output buffer low-pass: edge rounding (0 = none)
};

inline constexpr double kModelRefHz = 110.0;

inline constexpr std::array<ShapeModel, static_cast<size_t>(AnalogModel::Count)> kShapeModels{{
    //  name           curve  track  resetUs spike  spikeUs triSkew triRound notch  slewUs sineShp drive  coupHz  lpHz
    {"Ideal",          0.0f,  0.0f,  0.0f,   0.0f,  0.0f,   0.0f,   0.0f,    0.0f,  0.0f,  0.0f,   0.0f,  0.0f,   0.0f},
    {"Mini D",         0.9f,  0.5f,  6.0f,   0.0f,  0.0f,   0.03f,  0.35f,   0.25f, 25.0f, 0.7f,   0.35f, 8.0f,   14000.0f},
    {"Curtis 3340",    0.08f, 0.5f,  2.5f,   0.10f, 4.0f,   0.0f,   0.08f,   0.35f, 6.0f,  0.25f,  0.0f,  4.0f,   28000.0f},
    {"SSM 2030",       0.2f,  0.5f,  4.0f,   0.04f, 6.0f,   0.01f,  0.18f,   0.3f,  12.0f, 0.45f,  0.2f,  6.0f,   18000.0f},
    {"OB SEM",         0.4f,  0.5f,  8.0f,   0.0f,  0.0f,  -0.02f,  0.22f,   0.15f, 20.0f, 0.5f,   0.25f, 12.0f,  12000.0f},
    {"Juno DCO",       0.3f,  0.0f,  1.5f,   0.05f, 2.0f,   0.0f,   0.05f,   0.1f,  6.0f,  0.3f,   0.0f,  12.0f,  20000.0f},
}};

// One model + shape: a band-limited table per half-octave pitch band (16 Hz .. 32 kHz), each drawn *at
// that band's frequency* (reset time, slew, curvature and coupling droop are right for that pitch) and
// stored as mip levels like any other table. The oscillator crossfades the two bands around its pitch.
// Independent of the sample rate: the mip levels take care of aliasing.
struct AnalogTable {
    static constexpr int kBands = 23;
    static constexpr double kBaseHz = 16.0; // band b is drawn at 16 Hz * 2^(b/2)

    struct BandPos {
        int index = 0;
        float frac = 0.0f; // crossfade towards index + 1
    };

    static double bandHz(int b) noexcept { return kBaseHz * std::exp2(0.5 * b); }

    static BandPos bandFor(double hz) noexcept {
        const double x = 2.0 * std::log2(std::max(hz, 1.0) / kBaseHz);
        if (x <= 0.0)
            return {0, 0.0f};
        const int b = static_cast<int>(x);
        if (b >= kBands - 1)
            return {kBands - 1, 0.0f};
        return {b, static_cast<float>(x - b)};
    }

    // Full-band value at a pitch (for displays).
    float readFullBand(double hz, double phase) const noexcept {
        const auto p = bandFor(hz);
        const float a = bands[static_cast<size_t>(p.index)].level(0).read(phase);
        if (p.frac <= 0.0f)
            return a;
        const float b = bands[static_cast<size_t>(std::min(p.index + 1, kBands - 1))].level(0).read(phase);
        return a + (b - a) * p.frac;
    }

    std::string name;
    std::vector<BandlimitedTable> bands; // kBands entries
};

// The table for a model and shape; nullptr for AnalogModel::Ideal (use builtinWavetable()).
// All tables are built on first use (~ a few hundred ms, on several threads): call warmAnalogTables()
// off the audio thread first.
const AnalogTable* analogTable(AnalogModel model, AnalogShape shape);
void warmAnalogTables();

} // namespace moder
