#pragma once

#include "moder/Multisample.h"
#include "moder/Unison.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace moder {

// Granular oscillator: a sample (or the zone of an .sfz a note picks) is played as a cloud of short, windowed grains.
// A scan head moves through the sample (Loop / Once / Ping-Pong over a region starting at the slot's Position, or
// Freeze: it holds at Position); grains are emitted around it - at a density (overlap), on a tempo grid, or at the
// played pitch (pulsar / formant style) - each with its own randomised position (Spray), pitch (optionally
// quantised), pan, level, length and direction, and an optional pitch glide over its life. Unison voices are shared
// out between the grains (each grain plays one voice's detune and pan).
//
// Per voice, no global clock: the cloud restarts on every note (from Position, or a random point with Start Rand).

constexpr int kMaxGrains = 64;
constexpr int kNumGranularMacros = 4; // the slot's four warp amounts: Size, Density, Spray, Chaos (0.5 = as set)
// Playheads tag: the scan head reports as its region, each grain as kGrainHeadTag + region (position 0..1 in the
// region, `speed` = the grain's window phase 0..1). See GranularVoice / SlotOscillator::renderGranular.
constexpr int kGrainHeadTag = 1 << 16;

// What a granular slot plays (built off the audio thread).
struct GranularSource {
    std::string name;
    bool single = true; // one plain sample: GranularSettings::root is its pitch (else each zone's root)
    std::shared_ptr<const Multisample> ms;
    // The region a note plays: the first that covers key and velocity, else the one with the nearest root. -1: none.
    int pick(int key, int velocity) const noexcept;
    // Region `r`'s playable length in seconds (0 if it has no audio).
    double seconds(int r) const noexcept;
};

// Enum orders are saved in presets: append only.
enum class GrainScan { Loop = 0, Once, PingPong, Freeze, Count };
enum class GrainEmit { Density = 0, Sync, Pitch, Count };
enum class GrainWindow { Hann = 0, Gauss, Triangle, Tukey, Perc, Swell, Rect, Count };
enum class GrainQuant { Off = 0, Semitones, Octaves, Fifths, Major, Minor, Count };

struct GranularSettings {
    // Scan
    GrainScan scan = GrainScan::Loop;
    float speed = 1.0f;       // -4..4: the head's pace, 1 = the sample's own (Freeze: ignored, Position scrubs)
    float loopLength = 1.0f;  // 0.01..1 of the sample, from Position (Loop / Ping-Pong)
    float startRand = 0.0f;   // 0..1: each note starts this far (at random) into the loop
    float seamFade = 0.05f;   // 0..0.5 of the sample (Loop mode): the sample's end crossfades into its start, so grains
                              // wrap round seamlessly (0: no wrap, grains fade out at the ends as in the other modes)
    // Grains
    float sizeMs = 80.0f;     // 2..2000
    bool sizeSync = false;    // size in sixteenths at `bpm`
    float sizeSixteenths = 1.0f;
    GrainEmit emit = GrainEmit::Density;
    float density = 4.0f;     // 0.25..32 grains overlapping (Density mode)
    float rateSixteenths = 1.0f; // one grain per this many sixteenths (Sync mode)
    float jitter = 0.1f;      // 0..1 random timing
    int maxGrains = 32;       // 1..kMaxGrains sounding at once (more are skipped)
    // Randomness (per grain)
    float spray = 0.02f;      // 0..1 of the sample around the head
    float pitchRand = 0.0f;   // 0..24 semitones
    GrainQuant quant = GrainQuant::Off;
    float panRand = 0.5f;     // 0..1
    float levelRand = 0.0f;   // 0..1
    float sizeRand = 0.0f;    // 0..1
    float reverse = 0.0f;     // 0..1 chance a grain plays backwards
    // Grain shape and pitch
    GrainWindow window = GrainWindow::Hann;
    float skew = 0.0f;        // -1..1 moves the window's peak earlier .. later
    float glide = 0.0f;       // -24..24 semitones each grain bends over its life
    float pitch = 0.0f;       // -24..24 semitones transposes the grains' content (not the Pitch-mode emission rate)
    float keyTrack = 1.0f;    // 0..1 the content follows the keyboard
    int root = 60;            // single samples: the note the sample plays at its own pitch
    double bpm = 120.0;       // Sync size and rate

    double sizeSeconds() const noexcept;
};

// The window value at phase x (0..1) for a shape and skew. 0 outside.
float grainWindow(GrainWindow w, float skew, float x) noexcept;
// A random offset (semitones) snapped to the quantise mode.
float quantiseGrainPitch(GrainQuant q, float semitones) noexcept;

// One render chunk of a granular slot.
struct GranularChunk {
    double playedNote = 60.0;   // the slot's fractional MIDI note (oscillator and slot transposition included)
    double sampleRate = 48000.0;
    float velocity = 1.0f;
    float posStart = 0.0f, posEnd = 0.0f; // the slot's Position (its Index), ramped
    float levelStart = 0.0f, levelEnd = 0.0f;
    float panStart = 0.0f, panEnd = 0.0f;
    int voices = 1;             // unison / stack copies
    const UnisonVoice* layout = nullptr;
    std::array<float, kNumGranularMacros> macros{0.5f, 0.5f, 0.5f, 0.5f};
};

class GranularVoice {
public:
    void noteOn() noexcept { start_ = true; }

    // Adds the slot's output to left / right [0..n); with `mono`, its unpanned output there too.
    void render(const GranularSource& src, const GranularSettings& set, const GranularChunk& c, float* left, float* right,
                float* mono, int n) noexcept;

    int region() const noexcept { return region_; }              // -1 before the first render
    float position() const noexcept { return head_; }            // the scan head, 0..1 of the region
    double positionSpeed() const noexcept { return headSpeed_; } // per second
    int activeGrains() const noexcept;
    struct GrainView {
        float position; // 0..1 of the region, where it reads now
        float phase;    // 0..1 through its window
    };
    // The sounding grains (for displays); returns how many were written (at most `max`).
    int grains(GrainView* out, int max) const noexcept;

private:
    struct Grain {
        bool active = false;
        const SampleBuffer* buf = nullptr; // what it reads (its zone's sample when it was born)
        int lo = 0, hi = 0;    // the zone's frames
        double cycle = 0.0;    // > 0: reads circularly over [lo, lo + cycle), the seam crossfaded over `seam` frames
        double seam = 0.0;
        double pos = 0.0;      // frames in the sample
        float fade = 1.0f, fadeStep = 0.0f; // a quick fade out (a retriggered note's old grains)
        double age = 0.0, life = 1.0; // samples
        float dir = 1.0f;      // -1: reversed
        float semis = 0.0f;    // random offset
        float gainL = 1.0f, gainR = 1.0f;
        int voice = 0;         // unison voice
    };
    void spawn(const GranularSource& src, const GranularSettings& set, const GranularChunk& c, float pos, double sizeSec,
               float chaos, float spray, double gain) noexcept;
    double nextRandom() noexcept {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<double>(rng_ >> 11) * (1.0 / 9007199254740992.0);
    }
    float bipolar() noexcept { return static_cast<float>(nextRandom() * 2.0 - 1.0); }

    std::array<Grain, kMaxGrains> grains_{};
    const GranularSource* src_ = nullptr; // what region_ was picked from (a new source re-picks)
    int region_ = -1;
    double travel_ = 0.0;   // the head's distance from Position (0..1 units)
    int pingDir_ = 1;
    double toNext_ = 0.0;   // samples until the next grain
    float head_ = 0.0f;
    double headSpeed_ = 0.0;
    double normGain_ = 1.0; // overlap normalisation, smoothed
    unsigned spawned_ = 0;
    bool start_ = true;
    std::uint64_t rng_ = 0x9E3779B97F4A7C15ULL;
    static inline std::uint64_t seedCounter_ = 0; // (only perturbs seeds: a race is harmless)
};

// Per-voice storage for the granular slots that play at once (shared by the voice's oscillators). Audio thread.
class GranularPool {
public:
    static constexpr int kVoices = 4; // granular slots one synth voice can play at once (more stay silent)
    // The states live on the heap (allocated here, off the audio thread): voices are kept inside large objects
    GranularPool() : voices_(std::make_unique<std::array<GranularVoice, kVoices>>()) {}
    GranularVoice* claim() noexcept {
        for (size_t k = 0; k < kVoices; ++k)
            if (!used_[k]) {
                used_[k] = true;
                (*voices_)[k] = GranularVoice{};
                return &(*voices_)[k];
            }
        return nullptr;
    }
    void release(GranularVoice* v) noexcept {
        for (size_t k = 0; k < kVoices; ++k)
            if (&(*voices_)[k] == v)
                used_[k] = false;
    }
    int inUse() const noexcept {
        int n = 0;
        for (const bool u : used_)
            n += u ? 1 : 0;
        return n;
    }

private:
    std::unique_ptr<std::array<GranularVoice, kVoices>> voices_;
    std::array<bool, kVoices> used_{};
};

} // namespace moder
