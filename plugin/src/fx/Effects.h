#pragma once

#include "FxTypes.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace moderfx
{

//==============================================================================
/** Circular delay line with fractional (Hermite) reads. Capacity rounded up to a power of two. */
class FxDelayLine
{
public:
    void prepare (int maxSamples);
    void reset();
    void push (float x) noexcept { buf[(size_t) write] = x; write = (write + 1) & mask; }
    /** Delay in samples (>= 1 after push; 0 = the sample just pushed). */
    float read (float delay) const noexcept;
    float readInt (int delay) const noexcept { return buf[(size_t) ((write - 1 - delay) & mask)]; }
    int capacity() const noexcept { return mask + 1; }

private:
    std::vector<float> buf;
    int mask = 0, write = 0;
};

/** Base for one effect engine. process() writes the wet signal only; the rack does dry / wet. */
class Effect
{
public:
    virtual ~Effect() = default;
    virtual void prepare (double sampleRate) = 0;
    virtual void reset() = 0;
    virtual void process (const float* inL, const float* inR, float* wetL, float* wetR, int n,
                          const FxSlotSettings&, double bpm) = 0;
    /** Gain reduction in dB (>= 0) for effects with a meter, else 0. Read from the UI thread. */
    virtual float getReductionDb() const { return 0.0f; }
};

std::unique_ptr<Effect> createEffect (int type);

//==============================================================================
/** Moves slot settings while a chain runs (the global mod routes): asked per chunk of FxPool::chunk samples. */
struct FxModulator
{
    virtual ~FxModulator() = default;
    virtual bool modulates (int slot) const noexcept = 0;
    /** `settings` arrives as the slot's own; `sample` is the chunk's first sample in the processed buffer. */
    virtual void apply (int slot, int sample, FxSlotSettings& settings) const noexcept = 0;
};

//==============================================================================
/** A pool of effect slots shared by all buses. A slot keeps its engines (and so its tail) while it is moved;
    the chains are lists of pool slots run in series. Engines are created on the message thread, only for the
    types a slot has used (ensureEngine), so empty slots cost nothing; on / off and type changes cross-fade
    over 10 ms. */
class FxPool
{
public:
    explicit FxPool (int size);

    /** Message thread (audio stopped, or not running yet). */
    void prepare (double sampleRate);
    void reset();

    /** Message thread: creates (and prepares) the slot's engine for `type` if it has none yet. */
    void ensureEngine (int slot, int type);
    /** Message thread: the slot starts fresh (its next use resets the engine instead of fading in a stale tail). */
    void restart (int slot) noexcept { slots[(size_t) slot].generation.fetch_add (1, std::memory_order_relaxed); }

    /** Audio thread: runs `count` pool slots in order, in place on a mono or stereo buffer. `settings` is
        indexed by pool slot; `mod` (optional) moves them per chunk. */
    void process (juce::AudioBuffer<float>&, const int* chain, int count, const FxSlotSettings* settings, double bpm,
                  const FxModulator* mod = nullptr);

    /** Current gain reduction (dB) of a pool slot; 0 when it has no meter or is off. */
    float getSlotReductionDb (int slot) const noexcept { return slots[(size_t) slot].meter.load (std::memory_order_relaxed); }
    int size() const noexcept { return (int) slots.size(); }

private:
    static constexpr int chunk = 64;

    struct Slot
    {
        std::array<std::atomic<Effect*>, NumFxTypes> engines {};
        std::vector<std::unique_ptr<Effect>> owned;   // message thread
        std::atomic<std::uint32_t> generation { 0 };
        std::uint32_t seenGeneration = 0;              // audio thread
        int current = FxNone;
        float fade = 0.0f;   // 0 = bypassed, 1 = fully on
        float mix = -1.0f;   // smoothed per chunk
        std::atomic<float> meter { 0.0f };
    };

    void processSlot (Slot&, const FxSlotSettings&, float* l, float* r, int n, double bpm);

    std::vector<Slot> slots;
    juce::CriticalSection engineLock;   // message thread: creation vs prepare
    std::array<float, chunk> wetL {}, wetR {}, tmpR {};
    double sampleRate = 0.0;
    float fadeStep = 0.002f;
};

} // namespace moderfx
