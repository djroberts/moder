#pragma once

#include "moder/Fft.h"
#include "moder/Multisample.h"
#include "moder/Unison.h"

#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace moder {

// Spectral oscillator: a sample (or every sample of a multisample) is analysed once into a spectrogram - per frame and
// bin a level and an instantaneous frequency - and played back by resynthesis: a scan head moves through the frames,
// "lenses" (rectangles on the spectrogram) reshape what passes under them, and every remaining bin is re-synthesised as
// a windowed sinusoid at its (transposed) frequency, overlap-added at 4x. Unison voices are extra copies inside the
// same inverse FFT, so a spectral slot costs one FFT per hop whatever its unison.

constexpr int kSpectralFft = 2048;                 // analysis and synthesis frame
constexpr int kSpectralBins = kSpectralFft / 2 + 1;
constexpr int kSpectralHop = kSpectralFft / 4;     // synthesis hop (overlap 4)
constexpr int kNumSpectralLenses = 6;
constexpr int kNumSpectralMacros = 4;              // the slot's four warp amounts drive them (warps don't apply here)
constexpr float kSpectralMinHz = 20.0f;            // the lens / display frequency axis: log, 20 Hz .. 20 kHz
constexpr float kSpectralMaxHz = 20000.0f;

inline float spectralYToHz(float y) noexcept { return kSpectralMinHz * std::pow(kSpectralMaxHz / kSpectralMinHz, y); }
inline float spectralHzToY(float hz) noexcept {
    return std::log(std::max(hz, 1.0f) / kSpectralMinHz) / std::log(kSpectralMaxHz / kSpectralMinHz);
}

// What a lens does to the bins under it (append only: saved in presets).
enum class LensType {
    Off = 0,
    Keep,      // everything outside the lenses of this type fades by Amount (Iris-style select)
    Cut,       // removes what's under it
    Boost,     // up to +12 dB
    Freeze,    // holds the spectrum found at the lens's left edge while the scan crosses it
    Smear,     // blurs over time: pads out of anything (Param: tail length)
    Shift,     // moves the frequencies (Param: -2 .. +2 octaves)
    Harmonize, // pulls the frequencies onto the played note's harmonics (Param: odd only < 0 < octaves + fifths)
    Comb,      // a comb tuned to the played note (Param: comb spacing -2 .. +2 octaves)
    Scatter,   // random per-bin flicker, glitter (Param: density)
    Count
};
constexpr int kNumLensTypes = static_cast<int>(LensType::Count);

struct SpectralLens {
    LensType type = LensType::Off;
    float t0 = 0.25f, t1 = 0.75f; // time span, 0..1 of the sample
    float f0 = 0.25f, f1 = 0.75f; // frequency span, 0..1 on the log axis (spectralYToHz)
    float amount = 1.0f;          // 0..1
    float param = 0.0f;           // -1..1, per type (see LensType)
    float feather = 0.3f;         // 0..1 soft edges
    float drift = 0.0f;           // 0..1 how far the lens wanders (its own slow motion, per note)
    float driftRate = 0.15f;      // Hz
    int macro = 0;                // 0 = none, 1..kNumSpectralMacros: Amount scaled by that macro (0.5 = as set)
    bool operator==(const SpectralLens&) const = default;
};

// Painted effects: per lens type a grid over the spectrogram (time across, the log frequency axis up), 0..255 = how
// strongly that effect acts there. Edited from the UI thread while the audio thread reads it (cell by cell, relaxed:
// a half-finished stroke is harmless). Freeze painted holds each bin at its level from before the paint (a
// sample-and-hold), Smear painted blurs it, the others act as their lens would.
struct SpectralPaint {
    static constexpr int kW = 256, kH = 96;
    std::array<std::array<std::atomic<std::uint8_t>, kW * kH>, kNumLensTypes> cells{};
    std::atomic<unsigned> used{0}; // bit t: type t has paint

    // Bilinear, 0..1. t, y in 0..1.
    float at(int type, float t, float y) const noexcept;
    std::uint8_t cell(int type, int x, int y) const noexcept {
        return cells[static_cast<size_t>(type)][static_cast<size_t>(y * kW + x)].load(std::memory_order_relaxed);
    }
    // One brush dab: an ellipse at (t, y) with radii rt, ry (0..1 units), `strength` 0..1, `hardness` 0 (airbrush)
    // .. 1 (solid edge). Painting raises cells towards strength (max), erasing lowers them.
    void dab(int type, float t, float y, float rt, float ry, float strength, float hardness, bool erase) noexcept;
    void clear(int type) noexcept; // -1: every type
    bool empty(int type) const noexcept;
};

// How the scan head moves (append only).
enum class SpectralPlay { Loop = 0, Once, PingPong, Freeze, Count };

struct SpectralSettings {
    SpectralPlay play = SpectralPlay::Loop;
    float speed = 1.0f;      // -4..4, 1 = the sample's own pace (Freeze: ignored, the slot's Position scrubs)
    float loopLength = 1.0f; // 0.01..1 of the sample, from Position (Loop / PingPong)
    float loopFade = 0.1f;   // 0..1 of the loop (Loop mode): its end crossfades into the audio before Position
    float jitter = 0.0f;     // 0..1 random position jumps per hop (grainy)
    float diffuse = 0.0f;    // 0..1 random phase: 0 = coherent tone, 1 = washed-out texture
    float contrast = 0.0f;   // -1..1 flattens (noisier) .. sharpens (only the strongest bins survive)
    float tilt = 0.0f;       // -1..1 dark .. bright, 6 dB / octave at the ends
    float keyTrack = 1.0f;   // 0..1 follows the keyboard from the root
    int root = 60;           // single samples: the note the sample plays at its own pitch (multisamples use their roots)
    float stereo = 0.5f;     // 0..1 decorrelates left / right (more so with Diffuse)
    std::array<SpectralLens, kNumSpectralLenses> lenses{};
    const SpectralPaint* paint = nullptr;             // painted effects (null: none)
    std::array<float, kNumLensTypes> paintParam{};    // each painted type's Param (as SpectralLens::param)
    bool operator==(const SpectralSettings&) const = default;
};

// One analysed sample.
struct SpectralFrames {
    int frames = 0;
    double sampleRate = 44100.0; // the sample's
    double hopSeconds = 0.0;     // analysis hop
    std::string name;
    std::vector<std::uint16_t> level; // [frame * kSpectralBins + bin]: 0 = silent, else dB = q / 200 - 140 (sine amplitude)
    std::vector<std::int16_t> freq;   // instantaneous frequency - bin, in 1/1024 bins
    float peakDb = -140.0f;           // loudest bin (display scaling)

    static float decode(std::uint16_t q) noexcept {
        return q == 0 ? 0.0f : std::exp2((static_cast<float>(q) * (1.0f / 200.0f) - 140.0f) * 0.16609640474f); // dB/20 * log2(10)
    }
    float amp(int frame, int bin) const noexcept { return decode(level[static_cast<size_t>(frame) * kSpectralBins + static_cast<size_t>(bin)]); }
    float db(int frame, int bin) const noexcept {
        const auto q = level[static_cast<size_t>(frame) * kSpectralBins + static_cast<size_t>(bin)];
        return q == 0 ? -140.0f : static_cast<float>(q) / 200.0f - 140.0f;
    }
    float bin(int frame, int b) const noexcept { // instantaneous frequency in (analysis) bins
        return static_cast<float>(b) + static_cast<float>(freq[static_cast<size_t>(frame) * kSpectralBins + static_cast<size_t>(b)]) * (1.0f / 1024.0f);
    }
    double binHz() const noexcept { return sampleRate / kSpectralFft; }
    double seconds() const noexcept { return frames * hopSeconds; }
};

struct SpectralRegion {
    int loKey = 0, hiKey = 127, loVel = 1, hiVel = 127;
    int keyCenter = 60;
    float keyTrack = 1.0f;
    float tuneCents = 0.0f;
    float gain = 1.0f;
    int frames = -1; // index into SpectralSource::frames
};

struct SpectralSource {
    std::string name;
    bool single = true; // one plain sample: SpectralSettings::root is its pitch
    std::vector<std::shared_ptr<const SpectralFrames>> frames;
    std::vector<SpectralRegion> regions;
    // The region a note plays: the first that covers key and velocity, else the one with the nearest root. -1: none.
    int pick(int key, int velocity) const noexcept;
};

// Analyses `samples` (each region's play range of its sample; the same sample analysed once). Slow: a worker thread.
// The frame budget is shared, so long or many samples get a coarser time grid.
std::shared_ptr<const SpectralSource> analyzeSpectral(const Multisample& ms, bool single);
// One mono buffer (tests, previews).
std::shared_ptr<const SpectralFrames> analyzeSpectralBuffer(const float* mono, int length, double sampleRate, int maxFrames);

// A lens's rectangle where it is now (drift included), clamped to 0..1. `seconds`: time since the note started.
struct LensRect {
    float t0, t1, f0, f1;
};
LensRect lensRectAt(const SpectralLens& lens, int index, double seconds) noexcept;

// ---------------------------------------------------------------------------------------------
// Playback

// What one chunk of a spectral slot gets (see SlotOscillator::renderSpectral).
struct SpectralChunk {
    double playedHz = 261.63;   // the slot's pitch (oscillator + slot transposition)
    double sampleRate = 48000.0;
    float velocity = 1.0f;
    const UnisonVoice* layout = nullptr;
    int voices = 1;
    float posStart = 0.0f, posEnd = 0.0f;     // the slot's Position (its index), ramped
    float levelStart = 0.0f, levelEnd = 0.0f;
    float panStart = 0.0f, panEnd = 0.0f;
    std::array<float, kNumSpectralMacros> macros{0.5f, 0.5f, 0.5f, 0.5f};
};

class SpectralPool;

// A spectral slot's per-note state (taken from the voice's SpectralPool).
class SpectralVoice {
public:
    void prepare();
    void noteOn() noexcept { start_ = true; }
    // Adds n samples to left / right (and their unpanned mix to mono, if set).
    void render(const SpectralSource& src, const SpectralSettings& set, const SpectralChunk& c, SpectralPool& pool,
                float* left, float* right, float* mono, int n) noexcept;
    // For displays: the region and the scan position (0..1) of the last hop; -1 before the first.
    int region() const noexcept { return region_; }
    float position() const noexcept { return shownPos_; }
    double positionSpeed() const noexcept { return shownSpeed_; } // position per second

private:
    void synthHop(const SpectralSource& src, const SpectralSettings& set, const SpectralChunk& c, SpectralPool& pool, float posParam) noexcept;
    double nextRandom() noexcept {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<double>(rng_ >> 11) * (1.0 / 9007199254740992.0);
    }

    std::vector<float> olaL_, olaR_;  // overlap-add, kSpectralFft
    std::vector<float> phase_;        // per synthesis bin, turns
    std::vector<float> stereoPhase_;  // per synthesis bin: fixed random offset of the right channel, turns
    std::vector<std::uint32_t> touched_; // per synthesis bin: the hop that last advanced its phase
    std::vector<float> smear_;        // per analysis bin, smeared level
    std::vector<float> held_;         // per analysis bin, the level painted Freeze holds
    int ready_ = 0;                   // samples left in olaL_/olaR_ [0..kSpectralHop) before the next hop
    std::uint32_t hop_ = 0;
    bool start_ = true;
    bool smearPrimed_ = false;
    int region_ = -1;
    double travel_ = 0.0;             // scan distance moved since the note started (0..1 units of the sample)
    double seconds_ = 0.0;            // since the note started (lens drift)
    float shownPos_ = 0.0f;
    double shownSpeed_ = 0.0;
    std::uint64_t rng_ = 0x2545F4914F6CDD1DULL;
    friend class SpectralPool;
};

// Per-voice storage for the spectral slots that play at once (allocated in prepare, never on the audio thread), and the
// scratch they share. Audio thread only once prepared.
class SpectralPool {
public:
    static constexpr int kVoices = 4; // spectral slots one synth voice can play at once (more stay silent)
    void prepare();
    SpectralVoice* claim() noexcept;
    void release(SpectralVoice* v) noexcept;
    int inUse() const noexcept;

private:
    friend class SpectralVoice;
    std::array<SpectralVoice, kVoices> voices_{};
    std::array<bool, kVoices> used_{};
    std::vector<std::complex<float>> xl_, xr_; // kSpectralBins + kernel margin
    std::vector<std::complex<double>> fft_;    // kSpectralFft
    std::vector<float> amp_, hz_;              // kSpectralBins: the hop's levels / frequencies after the lenses
    std::vector<std::uint8_t> keep_;
    const Fft* transform_ = nullptr;
    bool prepared_ = false;
};

} // namespace moder
