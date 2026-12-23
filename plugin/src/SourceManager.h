#pragma once

#include "moder/Multisample.h"
#include "moder/Oscillator.h"
#include "moder/Synth.h"
#include "moder/Sculpt.h"
#include "moder/Warp.h"
#include "moder/Wavetable.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Loads waveform / wavetable files and multisamples (.sfz) for the generator slots on a background thread and hands them
// to the audio thread without locks or allocation:
//   - the audio thread reads plain pointers (get()) once per block and calls audioBlockFinished()
//     at the end of every block;
//   - a replaced table is only freed once two more blocks have finished, so a block that grabbed
//     the old pointer just before the swap is guaranteed to be done with it.
class SourceManager {
public:
    // Warped = a slot's source with its spectral stages baked in (see moder::bakeSpectral), not loaded from a file.
    // Multisample = an .sfz instrument (getMultisample); the other kinds are wavetables (get).
    enum class Kind { Waveform = 0, Wavetable = 1, Warped = 2, Custom = 3, Multisample = 4 };
    static constexpr int kNumKinds = 5;
    static constexpr int kNumSlots = moder::kNumOscillators * moder::kNumGeneratorSlots; // slot keys, see params::slotKey

    struct Status {
        std::string name;  // loaded table name, empty if none
        std::string error; // last load error, empty if fine
        int numFrames = 0;
        bool loading = false;
        // Multisamples: regions, the most layers on one key, velocity zones, and what the SFZ had that isn't supported
        int regions = 0, layers = 0, velocityZones = 0;
        std::vector<std::string> warnings;
    };

    SourceManager();
    ~SourceManager();

    // Any thread except audio. Empty path clears the slot. Not for Kind::Multisample (see requestMultisample).
    void request(int slot, Kind kind, std::filesystem::path path);

    // Any thread except audio. Decodes the map's samples (absolute paths; each file once, shared with other slots)
    // and publishes the slot's multisample. No map clears it; `error` is reported in the status.
    void requestMultisample(int slot, std::optional<moder::SampleMap> map, std::string error = {});

    // Any thread except audio. Bakes `source` with the spectral stages of `stack` in the background and publishes
    // it as the slot's Warped table; a null source clears it.
    void requestWarp(int slot, std::shared_ptr<const moder::Wavetable> source, float index, float pulseWidth,
                     const moder::WarpStack& stack);

    // Any thread except audio. Builds the slot's Custom table from a partial series in the background.
    void requestCustom(int slot, std::vector<moder::Harmonics> frames);

    // Audio thread.
    const moder::Wavetable* get(int slot, Kind kind) const noexcept {
        return published_[static_cast<size_t>(slot)][static_cast<size_t>(kind)].load(std::memory_order_acquire);
    }
    const moder::Multisample* getMultisample(int slot) const noexcept {
        return publishedMultisample_[static_cast<size_t>(slot)].load(std::memory_order_acquire);
    }
    void audioBlockFinished() noexcept { blocksFinished_.fetch_add(1, std::memory_order_acq_rel); }

    Status status(int slot, Kind kind) const;

    // Shared ownership of the current table, for displays (any thread except audio).
    std::shared_ptr<const moder::Wavetable> current(int slot, Kind kind) const;
    std::shared_ptr<const moder::Multisample> currentMultisample(int slot) const;

    // Any thread except audio: a decoded audio file (absolute path), shared with every slot using it; null + error.
    std::shared_ptr<const moder::SampleBuffer> sample(const std::string& path, std::string& error) { return loadSampleCached(path, error); }

private:
    struct Job {
        int slot;
        Kind kind;
        std::filesystem::path path;
        std::uint64_t generation;
        std::shared_ptr<const moder::Wavetable> source; // Warped jobs
        float index = 0.0f, pulseWidth = 0.0f;
        moder::WarpStack stack;
        std::vector<moder::Harmonics> frames; // Custom jobs
        std::optional<moder::SampleMap> map;  // Multisample jobs
        std::string error;
    };
    struct Retired {
        std::shared_ptr<const void> table; // a Wavetable or a Multisample
        std::uint64_t blockStamp;
    };
    struct SlotState {
        std::shared_ptr<const moder::Wavetable> current;
        std::shared_ptr<const moder::Multisample> multisample; // Kind::Multisample
        std::uint64_t latestGeneration = 0;
        Status status;
    };

    void run();
    std::shared_ptr<const moder::Wavetable> loadCached(Kind kind, const std::filesystem::path& path, std::string& error);
    std::shared_ptr<const moder::SampleBuffer> loadSampleCached(const std::string& path, std::string& error);
    void publish(const Job& job, std::shared_ptr<const moder::Wavetable> table, const std::string& error);
    void publishMultisample(const Job& job, std::shared_ptr<const moder::Multisample> ms, const std::string& error);
    void collectGarbage();

    std::array<std::array<std::atomic<const moder::Wavetable*>, kNumKinds>, kNumSlots> published_{};
    std::array<std::atomic<const moder::Multisample*>, kNumSlots> publishedMultisample_{};
    std::atomic<std::uint64_t> blocksFinished_{0};

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;
    std::array<std::array<SlotState, kNumKinds>, kNumSlots> slots_;
    std::vector<Retired> retired_;
    std::map<std::string, std::weak_ptr<const moder::Wavetable>> cache_;
    std::map<std::string, std::weak_ptr<const moder::SampleBuffer>> sampleCache_;
    bool quit_ = false;
    std::thread worker_;
};
