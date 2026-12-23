#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace moder {

// A multisampled instrument read from an SFZ file: decoded samples plus the regions that map them onto
// keys and velocities. Every region matching a note's key and velocity sounds, so overlapping regions
// (e.g. one per <group>) are layers.
//
// Supported SFZ subset:
//   headers   <control> (default_path), <global>, <master>, <group>, <region>; later levels inherit from earlier ones
//   mapping   sample, lokey, hikey, key, lovel, hivel, pitch_keycenter, pitch_keytrack
//   pitch     tune (cents), transpose (semitones)
//   level     volume (dB), pan (-100..100), amp_veltrack (0..100; default 0 here: Moder routes velocity itself)
//   playback  offset, end, loop_mode (no_loop, one_shot, loop_continuous, loop_sustain), loop_start, loop_end,
//             loop_crossfade (seconds: the end of the loop fades into the audio before its start)
//   syntax    // and /* */ comments, note names (c4 = 60, c#4, db4), sample paths with spaces
// Everything else (envelopes, filters, round robins, release triggers, ...) is ignored and listed in `warnings`.

struct SampleBuffer {
    std::vector<float> left;  // -1..1
    std::vector<float> right; // empty: mono (left only)
    double sampleRate = 44100.0;
    std::string name;
    int frames() const noexcept { return static_cast<int>(left.size()); }
    bool stereo() const noexcept { return !right.empty(); }
};

enum class SampleLoop { None, OneShot, Continuous, Sustain };

// Exact comparison is meant here (has a map changed?), so the float members' defaulted == is fine.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfloat-equal"
#endif

// An editable multisample: the sample files with their play / loop points, and the zones that map them onto keys and
// velocities. SFZ files are read into one (readSfz); presets store one. Points are frames, inclusive; -1 = the sample's
// last frame. They may be out of range: buildMultisample clamps them to the decoded audio.
struct MapSample {
    std::string path; // the audio file (absolute, or as the caller stores it)
    int start = 0, end = -1;
    SampleLoop loop = SampleLoop::None;
    int loopStart = 0, loopEnd = -1;
    float crossfade = 0.0f; // seconds: the end of the loop fades into the audio before its start
    bool loops() const noexcept { return loop == SampleLoop::Continuous || loop == SampleLoop::Sustain; }
    bool operator==(const MapSample&) const = default;
};
struct MapZone {
    int sample = 0; // index into SampleMap::samples
    int keyLo = 0, keyHi = 127;
    int velLo = 1, velHi = 127;
    int root = 60;
    float keyTrack = 1.0f;  // pitch_keytrack / 100
    float tuneCents = 0.0f; // tune + 100 * transpose
    float gainDb = 0.0f;
    float pan = 0.0f;      // -1..1
    float velTrack = 0.0f; // 0..1, amp_veltrack / 100
    bool covers(int key, int velocity) const noexcept {
        return key >= keyLo && key <= keyHi && velocity >= velLo && velocity <= velHi;
    }
    bool operator==(const MapZone&) const = default;
};
struct SampleMap {
    std::string name;
    std::vector<MapSample> samples;
    std::vector<MapZone> zones;
    std::vector<std::string> warnings; // what the SFZ had that isn't supported
    bool operator==(const SampleMap&) const = default;
};

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// A built zone: the points clamped to the decoded sample, in frames.
struct SampleRegion {
    int sample = 0; // index into Multisample::samples; -1: its sample is missing (silent)
    int loKey = 0, hiKey = 127;
    int loVel = 1, hiVel = 127;
    int keyCenter = 60;
    float keyTrack = 1.0f;
    float tuneCents = 0.0f;
    float gain = 1.0f;     // linear
    float pan = 0.0f;      // -1..1
    float velTrack = 0.0f; // 0..1
    int start = 0;         // first frame played
    int end = 0;           // last frame played (inclusive)
    SampleLoop loop = SampleLoop::None;
    int loopStart = 0, loopEnd = 0; // inclusive frames, start <= loopEnd <= end
    int crossfade = 0;              // frames: the last `crossfade` frames of the loop blend into the ones before loopStart
                                    // (<= loopStart - start and <= the loop length)

    bool matches(int key, int velocity) const noexcept {
        return key >= loKey && key <= hiKey && velocity >= loVel && velocity <= hiVel;
    }
    bool loops() const noexcept { return loop == SampleLoop::Continuous || loop == SampleLoop::Sustain; }
};

// What the oscillator plays: decoded samples (one per SampleMap sample, null if it couldn't be read) and one region
// per zone, in the map's order.
struct Multisample {
    std::string name;
    std::vector<std::shared_ptr<const SampleBuffer>> samples;
    std::vector<SampleRegion> regions;
    std::vector<std::string> warnings; // unsupported SFZ, missing samples: one line each
    int layers = 0;                    // the most regions any key / velocity plays at once
    int velocityZones = 0;             // the most distinct velocity ranges on any key
};

// Where the voices are in their samples, for displays: the audio thread reports (lock-free, no allocation), the UI reads
// the entries stamped with the last two blocks.
struct SamplePlayheads {
    static constexpr int kMax = 32;
    struct Entry {
        std::atomic<int> sample{-1};   // index into Multisample::samples
        std::atomic<float> position{0}; // frames
        std::atomic<float> speed{0};    // frames per second (to move the display on between blocks)
        std::atomic<std::uint32_t> stamp{0};
    };
    std::array<Entry, kMax> entries;
    std::atomic<std::uint32_t> block{1};
    int count = 0; // audio thread only

    void beginBlock() noexcept {
        block.fetch_add(1, std::memory_order_relaxed);
        count = 0;
    }
    void report(int sample, double position, double speed) noexcept {
        if (count >= kMax)
            return;
        auto& e = entries[static_cast<size_t>(count++)];
        e.sample.store(sample, std::memory_order_relaxed);
        e.position.store(static_cast<float>(position), std::memory_order_relaxed);
        e.speed.store(static_cast<float>(speed), std::memory_order_relaxed);
        e.stamp.store(block.load(std::memory_order_relaxed), std::memory_order_release);
    }
    struct Head {
        float position, speed;
    };
    // Any thread: the voices in `sample` reported in the last two blocks (one per voice: the latest).
    std::vector<Head> heads(int sample) const {
        std::vector<Head> out;
        const auto now = block.load(std::memory_order_relaxed);
        for (const auto& e : entries)
            if (now - e.stamp.load(std::memory_order_acquire) <= 1 && e.sample.load(std::memory_order_relaxed) == sample)
                out.push_back({e.position.load(std::memory_order_relaxed), e.speed.load(std::memory_order_relaxed)});
        return out;
    }
    std::vector<float> positions(int sample) const {
        std::vector<float> out;
        for (const auto& h : heads(sample))
            out.push_back(h.position);
        return out;
    }
};

// One region of a parsed SFZ file: its opcodes with everything inherited from the headers above it.
struct SfzRegion {
    std::map<std::string, std::string> opcodes;
};
struct SfzFile {
    std::string defaultPath; // <control> default_path, '/' separated
    std::vector<SfzRegion> regions;
    std::vector<std::string> warnings;
};

// Parses SFZ text. Errors (a header that doesn't close, a region without a sample) fail the parse.
std::optional<SfzFile> parseSfz(std::string_view text, std::string* error = nullptr);

// "c4" = 60, "c#4" / "db4" = 61, or a plain number. -1 if it's neither.
int parseSfzNote(std::string_view value);

// The zones of a parsed file. Sample paths are default_path + sample, '/' separated. Regions using one file with the
// same points share a sample; different points make another sample entry for the same file.
SampleMap sfzToMap(const SfzFile& file);

// Reads an SFZ file into a map (name = the file's stem, sample paths absolute). Doesn't decode audio.
std::optional<SampleMap> readSfz(const std::filesystem::path& sfz, std::string* error = nullptr);

// Decodes an audio file into a buffer (sampleRate, left, and right if it's stereo). Returns false and sets
// `error` on failure. The plugin supplies one that reads WAV / FLAC / AIFF; readWavDecoder() reads WAV only.
using SampleDecoder = std::function<bool(const std::filesystem::path& path, SampleBuffer& out, std::string& error)>;
SampleDecoder readWavDecoder();

// The decoded audio of a map sample's path (shared: a cache may hand out one buffer for many samples), or null with
// `error` set.
using SampleSource = std::function<std::shared_ptr<const SampleBuffer>(const std::string& path, std::string& error)>;

// Builds what the oscillator plays from a map. A sample that can't be read leaves its zones silent and adds a warning;
// with `requireAll` it fails the build instead.
std::shared_ptr<const Multisample> buildMultisample(const SampleMap& map, const SampleSource& source,
                                                    std::string* error = nullptr, bool requireAll = false);

// The sounding regions summary of `ms` (layers, velocityZones), recomputed from its regions.
void countLayers(Multisample& ms);

// readSfz + buildMultisample (every sample must decode).
std::shared_ptr<const Multisample> loadMultisample(const std::filesystem::path& sfz, const SampleDecoder& decode,
                                                   std::string* error = nullptr);

} // namespace moder
