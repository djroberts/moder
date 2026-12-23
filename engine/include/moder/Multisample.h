#pragma once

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

struct SampleRegion {
    int sample = 0; // index into Multisample::samples
    int loKey = 0, hiKey = 127;
    int loVel = 1, hiVel = 127;
    int keyCenter = 60;
    float keyTrack = 1.0f;   // pitch_keytrack / 100
    float tuneCents = 0.0f;  // tune + 100 * transpose
    float gain = 1.0f;       // from volume (dB)
    float pan = 0.0f;        // -1..1
    float velTrack = 0.0f;   // 0..1, amp_veltrack / 100
    int start = 0;           // first frame played (offset)
    int end = 0;             // last frame played (inclusive)
    SampleLoop loop = SampleLoop::None;
    int loopStart = 0, loopEnd = 0; // inclusive frames, start <= loopEnd <= end
    int crossfade = 0;              // frames: the last `crossfade` frames of the loop blend into the ones before loopStart
                                    // (<= loopStart - start and <= the loop length)

    bool matches(int key, int velocity) const noexcept {
        return key >= loKey && key <= hiKey && velocity >= loVel && velocity <= hiVel;
    }
    bool loops() const noexcept { return loop == SampleLoop::Continuous || loop == SampleLoop::Sustain; }
};

struct Multisample {
    std::string name;
    std::vector<SampleBuffer> samples;
    std::vector<SampleRegion> regions;
    std::vector<std::string> warnings; // ignored opcodes / headers, one line each
    int layers = 0;                    // the most regions any key / velocity plays at once
    int velocityZones = 0;             // the most distinct velocity ranges on any key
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

// Decodes an audio file into a buffer (sampleRate, left, and right if it's stereo). Returns false and sets
// `error` on failure. The plugin supplies one that reads WAV / FLAC / AIFF; readWavDecoder() reads WAV only.
using SampleDecoder = std::function<bool(const std::filesystem::path& path, SampleBuffer& out, std::string& error)>;
SampleDecoder readWavDecoder();

// Reads an SFZ file and decodes every sample it uses (each file once). Sample paths are relative to the SFZ
// file's folder (plus default_path). Region positions are clamped to their sample.
std::shared_ptr<const Multisample> loadMultisample(const std::filesystem::path& sfz, const SampleDecoder& decode,
                                                   std::string* error = nullptr);

// Builds the regions of an already parsed file whose samples are given by name (tests, and loadMultisample).
// `sampleIndex` maps a region's resolved sample path to an index into `ms.samples`.
bool buildRegions(const SfzFile& file, Multisample& ms, const std::function<int(const std::string& samplePath)>& sampleIndex,
                  std::string* error = nullptr);

} // namespace moder
