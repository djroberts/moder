#pragma once

#include "moder/Envelope.h"
#include "moder/Oscillator.h"
#include "moder/Wavetable.h"

#include <array>
#include <cstdint>
#include <vector>

namespace moder {

struct OscillatorParameters {
    int octave = 0;         // -4..4
    int semitones = 0;      // -12..12 ("step")
    float fineCents = 0.0f; // -100..100
    GeneratorSlots slots{};

    double pitchOffsetSemitones() const noexcept { return 12.0 * octave + semitones + fineCents / 100.0; }
};

struct SynthParameters {
    OscillatorParameters osc1;
    AhdsrEnvelope::Parameters env1; // amp envelope
    float gain = 0.5f;              // linear master

    SynthParameters() {
        osc1.slots[0].table = &builtinWavetable(Waveform::Saw);
        osc1.slots[0].level = 1.0f;
    }
};

class Voice {
public:
    void prepare(double sampleRate, int maxBlockSize) {
        osc_.prepare(sampleRate, maxBlockSize);
        env_.prepare(sampleRate);
        bufferL_.assign(static_cast<size_t>(maxBlockSize > 0 ? maxBlockSize : 1), 0.0f);
        bufferR_.assign(bufferL_.size(), 0.0f);
    }
    void setEnvelope(const AhdsrEnvelope::Parameters& p) noexcept { env_.setParameters(p); }
    void setNoiseSeed(std::uint32_t seed) noexcept { osc_.setNoiseSeed(seed); }

    void start(int note, float velocity, std::uint64_t age, bool resetPhase) noexcept;
    void release() noexcept {
        released_ = true;
        env_.noteOff();
    }
    void kill() noexcept {
        env_.reset();
        released_ = false;
        note_ = -1;
    }

    // Adds this voice's stereo output to left/right [0..n), n <= the prepared max block size.
    void render(float* left, float* right, int n, const SlotRamps& slots, double pitchOffsetSemitones) noexcept;

    bool isActive() const noexcept { return env_.isActive(); }
    bool isReleased() const noexcept { return released_; }
    int note() const noexcept { return note_; }
    std::uint64_t age() const noexcept { return age_; }
    float envelopeLevel() const noexcept { return env_.level(); }

    // For displays: -1 idle; 0..1 attack, 1..2 hold, 2..3 decay, 3 sustain, 4..5 release.
    float envelopePosition() const noexcept {
        using Stage = AhdsrEnvelope::Stage;
        switch (env_.stage()) {
        case Stage::Attack: return env_.stageProgress();
        case Stage::Hold: return 1.0f + env_.stageProgress();
        case Stage::Decay: return 2.0f + env_.stageProgress();
        case Stage::Sustain: return 3.0f;
        case Stage::Release: return 4.0f + env_.stageProgress();
        case Stage::Idle: break;
        }
        return -1.0f;
    }

private:
    SlotOscillator osc_;
    AhdsrEnvelope env_;
    std::vector<float> bufferL_, bufferR_;
    int note_ = -1;
    float velocity_ = 0.0f;
    bool released_ = false;
    std::uint64_t age_ = 0;
};

// Polyphonic synth: one 8-slot oscillator + one amp AHDSR per voice.
// Not thread-safe: call everything from the audio thread (construction and prepare excepted).
// Wavetables referenced by the parameters must stay alive while the synth may still read them.
class Synth {
public:
    static constexpr int kMaxVoices = 16;

    Synth();

    void prepare(double sampleRate, int maxBlockSize);
    void reset() noexcept;

    void setParameters(const SynthParameters& p) noexcept;

    void noteOn(int note, float velocity) noexcept; // velocity 0..1
    void noteOff(int note) noexcept;
    void allNotesOff() noexcept;

    // Writes (overwrites) the stereo synth output: channel 0 = L, 1 = R, further channels repeat L/R;
    // a single channel gets (L + R) / 2. Samples [start, start + n).
    void render(float* const* channels, int numChannels, int startSample, int numSamples) noexcept;

    int activeVoiceCount() const noexcept;
    const Voice& voice(int index) const noexcept { return voices_[static_cast<size_t>(index)]; }

private:
    Voice* findVoiceForNote(int note) noexcept;

    std::array<Voice, kMaxVoices> voices_;
    std::vector<float> scratchL_, scratchR_;

    SynthParameters params_;
    double sampleRate_ = 48000.0;
    float currentGain_ = 0.0f;
    float gainSmoothCoef_ = 0.0f;
    float slotSmoothCoef_ = 0.0f;
    std::array<float, kNumGeneratorSlots> slotLevel_{};
    std::array<float, kNumGeneratorSlots> slotIndex_{};
    std::array<float, kNumGeneratorSlots> slotPhase_{};
    std::array<float, kNumGeneratorSlots> slotPan_{};
    std::array<float, kNumGeneratorSlots> slotWidth_{};
    std::array<std::array<float, kNumWarpStages>, kNumGeneratorSlots> slotWarp_{};
    std::array<const Wavetable*, kNumGeneratorSlots> slotTable_{};
    std::uint64_t noteCounter_ = 0;
};

} // namespace moder
