#pragma once

#include <complex>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace moder {

enum class Waveform { Sine = 0, Saw, Square, Triangle, Count };

// Partial coefficients of a single-cycle waveform.
// harmonics[h] is the complex coefficient c_h of partial h (index 0 / DC is ignored), such that
//     x(t) = sum_h 2 * Re(c_h * e^{j 2π h t}),   t in [0, 1)
// A pure sine partial of amplitude a is c_h = -j*a/2.
using Harmonics = std::vector<std::complex<double>>;

// Analytic partial series for the basic shapes, up to maxHarmonic.
Harmonics basicShapeHarmonics(Waveform shape, int maxHarmonic);

// Partials of one cycle of arbitrary length (FFT for powers of two, direct DFT otherwise),
// limited to maxHarmonic and to what the cycle length can represent (Nyquist excluded).
Harmonics analyseCycle(const float* samples, int numSamples, int maxHarmonic);

// A single-cycle waveform stored as a set of band-limited mip levels.
//
// Level k contains H_k = floor(M * 2^(-k / kLevelsPerOctave)) partials (M = partials of level 0),
// rendered by inverse FFT so each level is a perfectly band-limited copy of the source spectrum.
// At playback the oscillator picks the richest level whose top partial stays below
// maxPartialRatio * fs (see aliasFreeRatio()), so nothing folds back into the audible band.
class BandlimitedTable {
public:
    static constexpr int kLevelsPerOctave = 4;
    // Table samples per cycle of the highest partial. Cubic-interpolation error drops ~19 dB per
    // doubling: 8 -> worst spur ~-82 dB, 16 -> ~-101 dB, 32 -> ~-120 dB (see EngineTests).
    // TODO: for big multi-frame wavetables use a better interpolator instead of spending memory here.
    static constexpr int kSamplesPerTopPartial = 16;
    static constexpr int kMinTableSize = 512;

    struct Level {
        int harmonics = 0;
        int size = 0;            // power of two
        std::vector<float> data; // size + 3: one guard sample before, two after (for cubic interp)

        // phase in [0, 1). 4-point cubic Hermite (Catmull-Rom) interpolation.
        float read(double phase) const noexcept {
            const double pos = phase * size;
            int i = static_cast<int>(pos);
            const float t = static_cast<float>(pos - i);
            if (i >= size)
                i -= size;
            const float* p = data.data() + i; // p[0] = x[i-1]
            const float xm1 = p[0], x0 = p[1], x1 = p[2], x2 = p[3];
            const float c1 = 0.5f * (x1 - xm1);
            const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
            const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            return ((c3 * t + c2) * t + c1) * t + x0;
        }
    };

    // Build from a partial spectrum (see Harmonics). Each level is scaled by `gain`
    // (pass 0 to normalise this table on its own to peak 1).
    void build(const Harmonics& harmonics, float gain = 0.0f);

    float peak() const noexcept;         // abs peak of level 0
    void scale(float gain) noexcept;     // multiply every level

    int numLevels() const noexcept { return static_cast<int>(levels_.size()); }
    int maxHarmonics() const noexcept { return maxHarmonics_; }
    const Level& level(int index) const noexcept { return levels_[static_cast<size_t>(index)]; }

    // Richest level whose top partial satisfies H * phaseIncrement <= maxPartialRatio.
    int levelFor(double phaseIncrement, double maxPartialRatio) const noexcept;

    // Highest partial frequency (as a fraction of fs) we allow. A partial at f > fs/2 folds to fs - f;
    // as long as that lands above ~20 kHz it is inaudible, so we can go past Nyquist and keep more
    // top end than a strict fs/2 limit would.
    static double aliasFreeRatio(double sampleRate) noexcept;

private:
    std::vector<Level> levels_;
    int maxHarmonics_ = 0;
};

// One generator source: one or more frames (single cycles), all with the same partial count, so the
// same mip level index is valid for every frame and frames can be morphed sample by sample.
struct Wavetable {
    static constexpr int kMaxHarmonics = 1023; // a 2048-sample frame
    static constexpr int kMaxFrames = 256;

    std::string name;
    std::vector<BandlimitedTable> frames;

    int numFrames() const noexcept { return static_cast<int>(frames.size()); }
};

// Built-in basic shapes (built once on first use; call once off the audio thread to warm up).
const Wavetable& builtinWavetable(Waveform shape);

// Frames from consecutive cycles. All frames share one normalisation gain (relative levels preserved).
std::shared_ptr<Wavetable> makeWavetable(std::string name, const std::vector<std::vector<float>>& cycles);

// The whole file is one cycle (e.g. the single cycles in Wavetables/Moder/Cycles).
std::shared_ptr<Wavetable> loadSingleCycle(const std::filesystem::path& file, std::string* error = nullptr);

// How many frames loadWavetable() would split a .wav file into (1 = it is a single cycle).
int wavetableFrameCount(const std::filesystem::path& file);

// A multi-frame wavetable: either
//   - a .wav file, split into frames by its 'clm ' chunk, else into 2048-sample frames when the
//     length is a multiple of 2048, else treated as a single cycle; or
//   - a directory, one frame per .wav file (sorted by name), e.g. a folder of single cycles.
std::shared_ptr<Wavetable> loadWavetable(const std::filesystem::path& fileOrDirectory, std::string* error = nullptr);

} // namespace moder
