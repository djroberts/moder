#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace moder {

struct WavData {
    std::vector<float> samples; // mono (channels averaged), -1..1
    double sampleRate = 0.0;
    int numChannels = 0;
    int clmFrameSize = 0; // frame size from a Serum-style 'clm ' chunk ("<!>2048 ..."), 0 if absent
};

// Minimal RIFF/WAVE reader: PCM 8/16/24/32-bit, IEEE float 32/64, WAVE_FORMAT_EXTENSIBLE.
std::optional<WavData> readWav(const std::filesystem::path& path, std::string* error = nullptr);

// Header only (no sample decoding): the sample-frame count and 'clm ' frame size, for cheap listing.
struct WavInfo {
    size_t numFrames = 0;
    int clmFrameSize = 0;
};
std::optional<WavInfo> readWavInfo(const std::filesystem::path& path);

} // namespace moder
