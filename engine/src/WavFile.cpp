#include "moder/WavFile.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>

namespace moder {

namespace {

std::uint16_t u16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool fail(std::string* error, const char* msg) {
    if (error != nullptr)
        *error = msg;
    return false;
}

constexpr std::uint16_t kFormatPcm = 1;
constexpr std::uint16_t kFormatFloat = 3;
constexpr std::uint16_t kFormatExtensible = 0xFFFE;

} // namespace

std::optional<WavData> readWav(const std::filesystem::path& path, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        fail(error, "cannot open file");
        return std::nullopt;
    }
    in.seekg(0, std::ios::end);
    const auto fileSize = static_cast<std::streamoff>(in.tellg());
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(fileSize > 0 ? static_cast<std::size_t>(fileSize) : 0);
    if (!bytes.empty())
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));

    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        fail(error, "not a RIFF/WAVE file");
        return std::nullopt;
    }

    std::uint16_t format = 0, channels = 0, bits = 0;
    std::uint32_t rate = 0;
    const std::uint8_t* data = nullptr;
    std::size_t dataSize = 0;
    int clm = 0;

    std::size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const std::uint8_t* chunk = bytes.data() + pos;
        const std::size_t size = u32(chunk + 4);
        const std::size_t avail = std::min(size, bytes.size() - (pos + 8));
        const std::uint8_t* body = chunk + 8;

        if (std::memcmp(chunk, "fmt ", 4) == 0 && avail >= 16) {
            format = u16(body);
            channels = u16(body + 2);
            rate = u32(body + 4);
            bits = u16(body + 14);
            if (format == kFormatExtensible && avail >= 26)
                format = u16(body + 24); // first two bytes of the SubFormat GUID
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data = body;
            dataSize = avail;
        } else if (std::memcmp(chunk, "clm ", 4) == 0) {
            const std::string text(reinterpret_cast<const char*>(body), avail);
            const auto marker = text.find("<!>");
            if (marker != std::string::npos)
                clm = std::atoi(text.c_str() + marker + 3);
        }
        pos += 8 + size + (size & 1);
    }

    if (data == nullptr || channels == 0) {
        fail(error, "missing fmt or data chunk");
        return std::nullopt;
    }

    const bool isFloat = format == kFormatFloat;
    if (!(format == kFormatPcm && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) &&
        !(isFloat && (bits == 32 || bits == 64))) {
        fail(error, "unsupported sample format");
        return std::nullopt;
    }

    const std::size_t bytesPerSample = bits / 8;
    const std::size_t frameBytes = bytesPerSample * channels;
    const std::size_t numFrames = dataSize / frameBytes;

    WavData out;
    out.sampleRate = rate;
    out.numChannels = channels;
    out.clmFrameSize = clm > 0 ? clm : 0;
    out.samples.resize(numFrames);

    for (std::size_t f = 0; f < numFrames; ++f) {
        double sum = 0.0;
        for (std::size_t c = 0; c < channels; ++c) {
            const std::uint8_t* s = data + f * frameBytes + c * bytesPerSample;
            double v = 0.0;
            if (isFloat) {
                if (bits == 32) {
                    float x;
                    std::memcpy(&x, s, 4);
                    v = x;
                } else {
                    double x;
                    std::memcpy(&x, s, 8);
                    v = x;
                }
            } else {
                switch (bits) {
                case 8: v = (s[0] - 128) / 128.0; break;
                case 16: v = static_cast<std::int16_t>(u16(s)) / 32768.0; break;
                case 24: {
                    std::int32_t x = static_cast<std::int32_t>(s[0] | (s[1] << 8) | (s[2] << 16));
                    if (x & 0x800000)
                        x -= 0x1000000;
                    v = x / 8388608.0;
                    break;
                }
                case 32: v = static_cast<std::int32_t>(u32(s)) / 2147483648.0; break;
                default: break;
                }
            }
            sum += v;
        }
        out.samples[f] = static_cast<float>(sum / channels);
    }
    return out;
}

std::optional<WavInfo> readWavInfo(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    in.seekg(0, std::ios::end);
    const auto fileSize = static_cast<std::size_t>(std::max<std::streamoff>(in.tellg(), 0));
    in.seekg(0, std::ios::beg);

    std::uint8_t head[12];
    if (!in.read(reinterpret_cast<char*>(head), 12) || std::memcmp(head, "RIFF", 4) != 0 || std::memcmp(head + 8, "WAVE", 4) != 0)
        return std::nullopt;

    std::uint16_t format = 0, channels = 0, bits = 0;
    std::size_t dataSize = 0;
    bool hasData = false;
    int clm = 0;

    std::size_t pos = 12;
    while (pos + 8 <= fileSize) {
        std::uint8_t chunk[8];
        in.seekg(static_cast<std::streamoff>(pos));
        if (!in.read(reinterpret_cast<char*>(chunk), 8))
            break;
        const std::size_t size = u32(chunk + 4);
        const std::size_t avail = std::min(size, fileSize - (pos + 8));

        if (std::memcmp(chunk, "fmt ", 4) == 0 && avail >= 16) {
            std::uint8_t body[26] = {};
            in.read(reinterpret_cast<char*>(body), static_cast<std::streamsize>(std::min<std::size_t>(avail, 26)));
            format = u16(body);
            channels = u16(body + 2);
            bits = u16(body + 14);
            if (format == kFormatExtensible && avail >= 26)
                format = u16(body + 24);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            dataSize = avail;
            hasData = true;
        } else if (std::memcmp(chunk, "clm ", 4) == 0) {
            std::string text(std::min<std::size_t>(avail, 256), '\0');
            in.read(text.data(), static_cast<std::streamsize>(text.size()));
            const auto marker = text.find("<!>");
            if (marker != std::string::npos)
                clm = std::atoi(text.c_str() + marker + 3);
        }
        pos += 8 + size + (size & 1);
    }

    const bool isFloat = format == kFormatFloat;
    if (!hasData || channels == 0 ||
        (!(format == kFormatPcm && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(isFloat && (bits == 32 || bits == 64))))
        return std::nullopt;

    WavInfo info;
    info.numFrames = dataSize / (static_cast<std::size_t>(bits / 8) * channels);
    info.clmFrameSize = clm > 0 ? clm : 0;
    return info;
}

} // namespace moder
