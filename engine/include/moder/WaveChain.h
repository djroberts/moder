#pragma once

#include "moder/Multisample.h"
#include "moder/Unison.h"
#include "moder/Wavetable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace moder {

// WaveChain: a slot that plays a chain of steps, one after another, each a sample (or a whole multisample) with its
// own length, crossfade, level and tuning. A step either follows the keyboard or plays at a fixed pitch whatever key
// is held, so tonal steps and fixed-pitch hits (clicks, drums, noises) can alternate inside one note: rhythmic,
// percussive textures that move with the chord.
//
// The chain restarts on every note (per voice, no global clock), from the step the slot's Index picks. Loop / Ping-Pong
// cycle the loop range while the key is held and play on to the end after release.

constexpr int kMaxWaveChainSteps = 32;
constexpr int kMaxWaveChainSources = 16;

// What the steps play, built off the audio thread. A source is either sampled (a multisample; an audio file becomes a
// one-zone one) or an oscillator (a wavetable or single cycle, played by a phase accumulator for as long as the step
// lasts; the step's Start is its frame position).
struct WaveChain {
    std::vector<std::shared_ptr<const Multisample>> sources; // per source; null for oscillator sources and failed loads
    std::vector<std::shared_ptr<const Wavetable>> tables;    // per source (may be shorter); non-null: an oscillator source
    std::vector<std::string> names;                          // per source

    const Wavetable* table(int source) const noexcept {
        return source >= 0 && static_cast<size_t>(source) < tables.size() ? tables[static_cast<size_t>(source)].get() : nullptr;
    }
    const Multisample* sampled(int source) const noexcept {
        return source >= 0 && static_cast<size_t>(source) < sources.size() ? sources[static_cast<size_t>(source)].get() : nullptr;
    }
};

struct WaveChainStep {
    int source = 0;          // index into WaveChain::sources; < 0 = a rest
    float seconds = 0.25f;   // length, free running
    float sixteenths = 4.0f; // length, tempo synced (1/16 notes)
    float fade = 0.0f;       // 0..1: crossfade from the previous step, as a fraction of this step's length
    float level = 1.0f;      // linear
    float pan = 0.0f;        // -1..1
    int semitones = 0;       // transposition
    float cents = 0.0f;
    bool keyTrack = true;    // false: plays as if `fixedKey` were held (the zone and pitch don't follow the keyboard)
    int fixedKey = 60;
    float start = 0.0f;      // 0..1 into the sample: where the step starts playing
};

enum class WaveChainPlay { Once = 0, Loop, PingPong, Count };

struct WaveChainSettings {
    std::array<WaveChainStep, kMaxWaveChainSteps> steps{};
    int numSteps = 1;
    WaveChainPlay play = WaveChainPlay::Loop;
    int loopStart = 0, loopEnd = 0; // inclusive step range Loop / Ping-Pong cycle while the key is held
    bool sync = false;              // lengths in sixteenths at `bpm`
    double bpm = 120.0;
    float rate = 1.0f;              // speed multiplier on every step length

    // The length of step `k` in seconds (at the current rate and tempo), at least a millisecond.
    double stepSeconds(int k) const noexcept;
};

// One render chunk of a WaveChain slot.
struct WaveChainChunk {
    double playedNote = 60.0;       // the slot's fractional MIDI note (oscillator and slot transposition included)
    double sampleRate = 48000.0;
    float velocity = 1.0f;
    float levelStart = 0.0f, levelEnd = 0.0f;
    float panStart = 0.0f, panEnd = 0.0f;
    float position = 0.0f;          // the slot's Index: the start step (read at note start)
    int voices = 1;                 // unison / stack copies
    const UnisonVoice* layout = nullptr;
    // The slot's four macros (its Warp amounts, mod destinations), each 0..1 with 0.5 = as the steps set it:
    // Rate (x 1/4 .. x 4 on every step length), Wave (shifts every oscillator step's frame, -1 .. +1; live),
    // Start (shifts every sample step's start, -1 .. +1, at the step's start), X-Fade (0 = none, 1 = every step
    // fully crossfaded).
    std::array<float, 4> macros{0.5f, 0.5f, 0.5f, 0.5f};
};
enum WaveChainMacro { ChainMacroRate = 0, ChainMacroWave, ChainMacroStart, ChainMacroFade };
// A macro (0..1, 0.5 neutral) as a speed factor / a signed offset / a crossfade amount from the step's own one.
inline double chainMacroRate(float m) noexcept { return std::exp2(4.0 * (std::clamp(m, 0.0f, 1.0f) - 0.5)); }
inline float chainMacroOffset(float m) noexcept { return 2.0f * (std::clamp(m, 0.0f, 1.0f) - 0.5f); }
inline float chainMacroFade(float fade, float m) noexcept {
    const float f = std::clamp(fade, 0.0f, 1.0f), v = std::clamp(m, 0.0f, 1.0f);
    return v < 0.5f ? f * 2.0f * v : f + (1.0f - f) * (2.0f * v - 1.0f);
}

// A voice's place in a chain, and the steps it is sounding (the current one plus those still fading out).
class WaveChainVoice {
public:
    static constexpr int kPlayers = 3; // a step and two fading out (older ones are cut when a third overlaps)
    static constexpr int kLayers = 4;  // regions per step (multisample layers)

    void noteOn() noexcept { start_ = true; released_ = false; }
    void noteOff() noexcept { released_ = true; }

    // Adds the slot's output to left / right [0..n); with `mono`, its unpanned output there too.
    void render(const WaveChain& chain, const WaveChainSettings& set, const WaveChainChunk& c, float* left, float* right,
                float* mono, int n) noexcept;

    int step() const noexcept { return step_; }                // -1 before the first render
    float stepPosition() const noexcept { return static_cast<float>(stepTime_ / std::max(stepLength_, 1.0e-6)); } // 0..1
    double stepLength() const noexcept { return stepLength_; } // seconds
    // Nothing sounding (after a render): every step has played out.
    bool idle() const noexcept {
        for (const auto& p : players_)
            if (p.active)
                return false;
        return step_ >= 0;
    }

private:
    struct Layer {
        int region = -1;
        std::array<double, kMaxUnison> pos{};
        std::array<bool, kMaxUnison> done{};
        float gainL = 1.0f, gainR = 1.0f;
    };
    struct Player {
        bool active = false;
        int source = -1;
        const Multisample* set = nullptr;
        const Wavetable* table = nullptr;          // an oscillator source (then `set` is null and `layers` unused)
        std::array<double, kMaxUnison> phase{};    // oscillator phase per unison voice, 0..1
        float frame = 0.0f;                        // oscillator frame position 0..1
        std::array<Layer, kLayers> layers{};
        int count = 0;
        bool keyTrack = true;
        double offset = 0.0; // semitones on top of the played note (key track) or absolute note (fixed)
        float level = 1.0f, panL = 1.0f, panR = 1.0f;
        float fade = 1.0f, fadeStep = 0.0f; // envelope 0..1 and its per-sample change
        int voices = 0;
    };

    void begin(const WaveChain& chain, const WaveChainSettings& set, const WaveChainChunk& c, int step) noexcept;
    int nextStep(const WaveChainSettings& set) noexcept; // -1: the chain has ended (Once): the last step plays out
    void renderPlayer(Player& p, const WaveChainChunk& c, float* left, float* right, float* mono, int from, int to,
                      const float* panL, const float* panR) noexcept;

    std::array<Player, kPlayers> players_{};
    const WaveChain* chain_ = nullptr; // what the players point into (a new chain: they re-resolve, see render)
    int current_ = -1;    // index into players_
    int step_ = -1;
    int direction_ = 1;   // Ping-Pong
    double stepTime_ = 0.0, stepLength_ = 0.25;
    bool start_ = true, released_ = false, ended_ = false;
    std::array<float, 64> panL_{}, panR_{};
};

// Per-voice storage for the WaveChain slots that play at once (shared by the voice's oscillators). Audio thread.
class WaveChainPool {
public:
    static constexpr int kVoices = 8; // WaveChain slots one synth voice can play at once (more stay silent)
    // A fresh chain state (it starts from the top at its first render), or null if all are taken.
    WaveChainVoice* claim() noexcept {
        for (size_t k = 0; k < voices_.size(); ++k)
            if (!used_[k]) {
                used_[k] = true;
                voices_[k] = WaveChainVoice{};
                return &voices_[k];
            }
        return nullptr;
    }
    void release(WaveChainVoice* v) noexcept {
        for (size_t k = 0; k < voices_.size(); ++k)
            if (&voices_[k] == v)
                used_[k] = false;
    }
    int inUse() const noexcept {
        int n = 0;
        for (const bool u : used_)
            n += u ? 1 : 0;
        return n;
    }

private:
    std::array<WaveChainVoice, kVoices> voices_{};
    std::array<bool, kVoices> used_{};
};

} // namespace moder
