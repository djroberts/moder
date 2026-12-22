#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "SourceManager.h"
#include "moder/Sculpt.h"
#include "moder/Synth.h"

#include <optional>
#include <vector>

class ModerProcessor final : public juce::AudioProcessor {
public:
    using SourceKind = SourceManager::Kind;

    ModerProcessor();
    ~ModerProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& state() { return apvts_; }

    // Generator sources (message thread).
    static juce::File presetRoot();
    void setSlotSource(int slot, SourceKind kind, const juce::File& file);
    juce::File slotSource(int slot, SourceKind kind) const;
    SourceManager::Status slotStatus(int slot, SourceKind kind) const { return sources_.status(slot, kind); }

    // The spectrally baked copy of a slot's source, when it has spectral stages and the bake is ready. Message thread.
    std::shared_ptr<const moder::Wavetable> slotBakedForDisplay(int slot) const;
    // Starts any pending background bakes now (normally a 30 Hz message-thread timer does this).
    void pollBakes() { updateWarpBakes(); }

    // Custom (sculpted) waves. The stored cycle is the "base"; mood sliders are applied on top of it when
    // the table is built. All message thread.
    // The stored frames: one 2048-sample cycle each (peak 1), empty if none stored.
    std::vector<std::vector<float>> customFrames(int slot) const;
    void setCustomFrames(int slot, const std::vector<std::vector<float>>& frames);
    int customFrameCount(int slot) const { return static_cast<int>(custom_[static_cast<size_t>(slot)].base.size()); }
    // Which frame the mood sliders apply to: -1 = every frame, otherwise just that one.
    void setCustomMoodScope(int slot, int frame) { custom_[static_cast<size_t>(slot)].moodScope = frame; }
    moder::Moods customMoods(int slot) const;
    void resetCustomMoods(int slot);
    // Temporarily plays `h` instead of the slot's wave (hovering a candidate); nullptr goes back.
    void setCustomPreview(int slot, const std::vector<moder::Harmonics>* frames);
    // Turns what the slot plays now into an editable Custom wave and switches the slot to Custom.
    void sculptFromSource(int slot);

    // The table a slot currently plays (per its type parameter), for displays. Message thread.
    std::shared_ptr<const moder::Wavetable> slotTableForDisplay(int slot) const;
    // The analog model table a Basic slot plays (nullptr = ideal / not a Basic slot). Message thread.
    const moder::AnalogTable* slotAnalogForDisplay(int slot) const;

    // Per-voice amp envelope positions for the envelope display (written by the audio thread each block).
    struct UiVoices {
        static constexpr int kVoices = moder::Synth::kMaxVoices;
        std::array<std::atomic<float>, kVoices> envPos{};         // -1 idle, see Voice::envelopePosition()
        std::array<std::atomic<std::uint64_t>, kVoices> age{};    // note-on order

        // Positions of the `count` most recently started sounding voices, -1 for the rest.
        void newest(std::array<float, kVoices>& pos, int count) const;
    };
    const UiVoices& uiVoices() const noexcept { return uiVoices_; }

private:
    struct SlotParams {
        std::atomic<float>* type = nullptr;
        std::atomic<float>* shape = nullptr;
        std::atomic<float>* index = nullptr;
        std::atomic<float>* level = nullptr;
        std::atomic<float>* model = nullptr;
        std::atomic<float>* pan = nullptr;
        std::atomic<float>* octave = nullptr;
        std::atomic<float>* semitones = nullptr;
        std::atomic<float>* phase = nullptr;
        std::atomic<float>* width = nullptr;
        std::atomic<float>* unison = nullptr;
        std::atomic<float>* detune = nullptr;
        std::atomic<float>* blend = nullptr;
        std::atomic<float>* spread = nullptr;
        std::atomic<float>* stackOn = nullptr;
        std::atomic<float>* stack = nullptr;
        std::atomic<float>* stackInterval = nullptr;
        std::atomic<float>* stackDirection = nullptr;
        std::atomic<float>* stackAssign = nullptr;
        std::atomic<float>* detuneCurve = nullptr;
        std::atomic<float>* phaseRand = nullptr;
        std::array<std::atomic<float>*, moder::kNumWarpStages> warpMode{}, warpAmount{}, warpSecond{}, warpSource{};
        std::atomic<float>* oversample = nullptr;
        std::atomic<float>* noiseType = nullptr;
        std::atomic<float>* noiseTone = nullptr;
        std::atomic<float>* noiseKeyTrack = nullptr;
    };

    // Spectral stages (Hollow, Tilt, ...) are baked into a copy of the slot's source on SourceManager's
    // worker thread. This message-thread timer watches the parameters and asks for a re-bake on change.
    struct WarpPoller final : juce::Timer {
        explicit WarpPoller(ModerProcessor& p) : owner(p) {}
        void timerCallback() override { owner.updateWarpBakes(); }
        ModerProcessor& owner;
    };
    struct WarpKey {
        const moder::Wavetable* source = nullptr; // nullptr = no bake wanted
        float index = 0.0f, width = 0.0f;
        moder::WarpStack stack; // spectral stages only
        bool operator==(const WarpKey& o) const {
            return source == o.source && index == o.index && width == o.width && stack.mode == o.stack.mode
                   && stack.amount == o.stack.amount && stack.second == o.stack.second;
        }
    };
    struct CustomState {
        juce::String text;                 // the stored cycle as last read from the state
        std::vector<moder::Harmonics> base;                // one per frame, as stored
        std::optional<std::vector<moder::Harmonics>> preview;
        int moodScope = -1, sentScope = -2;
        std::uint32_t cycleVersion = 0, previewVersion = 0;
        // what was last handed to the SourceManager
        std::uint32_t sentCycle = ~0u, sentPreview = ~0u;
        moder::Moods sentMoods{};
        bool sentValid = false;
    };
    std::array<CustomState, moder::kNumGeneratorSlots> custom_{};
    void updateCustomBakes();
    moder::WarpStack readWarpStack(int slot) const;
    void updateWarpBakes();
    std::array<WarpKey, moder::kNumGeneratorSlots> warpKeys_{};
    WarpPoller warpPoller_{*this};

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void pullParameters();
    void handleMidi(const juce::MidiMessage& msg);
    void reloadAllSources();

    juce::AudioProcessorValueTreeState apvts_;
    SourceManager sources_;
    moder::Synth synth_;
    UiVoices uiVoices_;

    std::atomic<float>* octave_ = nullptr;
    std::atomic<float>* semitones_ = nullptr;
    std::atomic<float>* fine_ = nullptr;
    std::array<SlotParams, moder::kNumGeneratorSlots> slots_{};

    std::atomic<float>* attack_ = nullptr;
    std::atomic<float>* hold_ = nullptr;
    std::atomic<float>* decay_ = nullptr;
    std::atomic<float>* sustain_ = nullptr;
    std::atomic<float>* release_ = nullptr;
    std::atomic<float>* attackCurve_ = nullptr;
    std::atomic<float>* decayCurve_ = nullptr;
    std::atomic<float>* releaseCurve_ = nullptr;
    std::atomic<float>* masterDb_ = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ModerProcessor)
};
