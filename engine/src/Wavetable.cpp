#include "moder/Wavetable.h"

#include "moder/Fft.h"
#include "moder/WavFile.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>

namespace moder {

namespace {

std::complex<double> sinePartial(double amplitude) { return {0.0, -amplitude * 0.5}; }

const Fft& fftOfSize(int size) {
    thread_local std::map<int, std::unique_ptr<Fft>> cache;
    auto& slot = cache[size];
    if (!slot)
        slot = std::make_unique<Fft>(size);
    return *slot;
}

int naturalHarmonics(int cycleLength) { return std::min(Wavetable::kMaxHarmonics, (cycleLength - 1) / 2); }

// Frame length of a wavetable file: its 'clm ' chunk, else 2048 when the length is a multiple of it,
// else the whole file (a single cycle).
size_t frameSizeOf(size_t total, int clmFrameSize) {
    if (clmFrameSize >= 3 && total >= static_cast<size_t>(clmFrameSize))
        return static_cast<size_t>(clmFrameSize);
    if (total >= 2048 && total % 2048 == 0)
        return 2048;
    return total;
}

size_t frameSizeOf(const WavData& wav) { return frameSizeOf(wav.samples.size(), wav.clmFrameSize); }

bool setError(std::string* error, std::string msg) {
    if (error != nullptr)
        *error = std::move(msg);
    return false;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Spectra

Harmonics basicShapeHarmonics(Waveform shape, int maxHarmonic) {
    constexpr double pi = std::numbers::pi;
    Harmonics c(static_cast<size_t>(maxHarmonic) + 1, {0.0, 0.0});

    for (int h = 1; h <= maxHarmonic; ++h) {
        double a = 0.0;
        switch (shape) {
        case Waveform::Sine:
            a = h == 1 ? 1.0 : 0.0;
            break;
        case Waveform::Saw: // rising ramp, -1 -> 1
            a = -2.0 / (pi * h);
            break;
        case Waveform::Square:
            a = (h % 2 == 1) ? 4.0 / (pi * h) : 0.0;
            break;
        case Waveform::Triangle:
            a = (h % 2 == 1) ? (8.0 / (pi * pi)) * (((h - 1) / 2) % 2 == 0 ? 1.0 : -1.0) / (double(h) * h)
                             : 0.0;
            break;
        case Waveform::Count:
            break;
        }
        c[static_cast<size_t>(h)] = sinePartial(a);
    }
    return c;
}

Harmonics analyseCycle(const float* samples, int numSamples, int maxHarmonic) {
    if (numSamples < 3)
        throw std::invalid_argument("cycle too short");
    const int M = std::min(maxHarmonic, naturalHarmonics(numSamples));
    Harmonics c(static_cast<size_t>(M) + 1, {0.0, 0.0});
    const double norm = 1.0 / numSamples;

    if (std::has_single_bit(static_cast<unsigned>(numSamples))) {
        std::vector<std::complex<double>> bins(samples, samples + numSamples);
        fftOfSize(numSamples).forward(bins.data());
        for (int h = 1; h <= M; ++h)
            c[static_cast<size_t>(h)] = bins[static_cast<size_t>(h)] * norm;
        return c;
    }

    // Direct DFT for arbitrary lengths (e.g. 600-sample single cycles): O(N * M), offline only.
    std::vector<std::complex<double>> twiddle(static_cast<size_t>(numSamples));
    for (int k = 0; k < numSamples; ++k)
        twiddle[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * std::numbers::pi * k / numSamples);
    for (int h = 1; h <= M; ++h) {
        std::complex<double> sum{0.0, 0.0};
        long long idx = 0;
        for (int k = 0; k < numSamples; ++k) {
            sum += static_cast<double>(samples[k]) * twiddle[static_cast<size_t>(idx)];
            idx += h;
            if (idx >= numSamples)
                idx -= numSamples;
        }
        c[static_cast<size_t>(h)] = sum * norm;
    }
    return c;
}

// ---------------------------------------------------------------------------------------------
// BandlimitedTable

void BandlimitedTable::build(const Harmonics& harmonics, float gain) {
    const int M = static_cast<int>(harmonics.size()) - 1;
    if (M < 1)
        throw std::invalid_argument("BandlimitedTable needs at least one partial");

    levels_.clear();
    maxHarmonics_ = M;

    std::vector<std::complex<double>> bins;
    for (int k = 0;; ++k) {
        const int H = std::max(1, static_cast<int>(std::floor(M * std::exp2(-double(k) / kLevelsPerOctave))));

        Level lvl;
        lvl.harmonics = H;
        lvl.size = std::max(kMinTableSize, static_cast<int>(std::bit_ceil(static_cast<unsigned>(H * kSamplesPerTopPartial))));

        bins.assign(static_cast<size_t>(lvl.size), {0.0, 0.0});
        for (int h = 1; h <= H; ++h) {
            bins[static_cast<size_t>(h)] = harmonics[static_cast<size_t>(h)];
            bins[static_cast<size_t>(lvl.size - h)] = std::conj(harmonics[static_cast<size_t>(h)]);
        }
        fftOfSize(lvl.size).inverse(bins.data());

        lvl.data.resize(static_cast<size_t>(lvl.size) + 3);
        for (int i = 0; i < lvl.size; ++i)
            lvl.data[static_cast<size_t>(i) + 1] = static_cast<float>(bins[static_cast<size_t>(i)].real());

        levels_.push_back(std::move(lvl));
        if (H == 1)
            break;
    }

    if (gain <= 0.0f) {
        const float p = peak();
        gain = p > 0.0f ? 1.0f / p : 1.0f;
    }
    scale(gain); // also fills the guard samples
}

float BandlimitedTable::peak() const noexcept {
    float p = 0.0f;
    if (!levels_.empty())
        for (float v : levels_.front().data)
            p = std::max(p, std::abs(v));
    return p;
}

void BandlimitedTable::scale(float gain) noexcept {
    for (auto& lvl : levels_) {
        for (auto& v : lvl.data)
            v *= gain;
        const auto n = static_cast<size_t>(lvl.size);
        lvl.data[0] = lvl.data[n];     // x[-1]
        lvl.data[n + 1] = lvl.data[1]; // x[N]
        lvl.data[n + 2] = lvl.data[2]; // x[N+1]
    }
}

int BandlimitedTable::levelFor(double phaseIncrement, double maxPartialRatio) const noexcept {
    const double x = maxHarmonics_ * std::abs(phaseIncrement) / maxPartialRatio;
    if (x <= 1.0)
        return 0;
    const int k = static_cast<int>(std::ceil(kLevelsPerOctave * std::log2(x)));
    return std::clamp(k, 0, numLevels() - 1);
}

double BandlimitedTable::aliasFreeRatio(double sampleRate) noexcept {
    constexpr double audibleLimitHz = 20000.0;
    return std::max(0.5, 1.0 - audibleLimitHz / sampleRate);
}

// ---------------------------------------------------------------------------------------------
// Wavetable

const Wavetable& builtinWavetable(Waveform shape) {
    static const auto tables = [] {
        std::array<Wavetable, static_cast<size_t>(Waveform::Count)> t;
        static constexpr const char* names[] = {"Sine", "Saw", "Square", "Triangle"};
        for (size_t i = 0; i < t.size(); ++i) {
            t[i].name = names[i];
            t[i].frames.resize(1);
            t[i].frames[0].build(basicShapeHarmonics(static_cast<Waveform>(i), Wavetable::kMaxHarmonics));
        }
        return t;
    }();
    return tables[static_cast<size_t>(std::clamp(static_cast<int>(shape), 0, static_cast<int>(Waveform::Count) - 1))];
}

std::shared_ptr<Wavetable> makeWavetable(std::string name, const std::vector<std::vector<float>>& cycles) {
    if (cycles.empty())
        throw std::invalid_argument("no frames");

    // One partial count for all frames, so a single mip level index is valid across a morph.
    int M = Wavetable::kMaxHarmonics;
    for (const auto& c : cycles) {
        if (c.size() < 3)
            throw std::invalid_argument("frame too short");
        M = std::min(M, naturalHarmonics(static_cast<int>(c.size())));
    }

    auto table = std::make_shared<Wavetable>();
    table->name = std::move(name);
    table->frames.resize(std::min(cycles.size(), static_cast<size_t>(Wavetable::kMaxFrames)));

    float peak = 0.0f;
    for (size_t i = 0; i < table->frames.size(); ++i) {
        table->frames[i].build(analyseCycle(cycles[i].data(), static_cast<int>(cycles[i].size()), M), 1.0f);
        peak = std::max(peak, table->frames[i].peak());
    }
    if (peak > 0.0f)
        for (auto& f : table->frames)
            f.scale(1.0f / peak);
    return table;
}

std::shared_ptr<Wavetable> loadSingleCycle(const std::filesystem::path& path, std::string* error) {
    // "<table>.wav#N": frame N (1-based) of a multi-frame wavetable file, as a single cycle.
    auto file = path;
    int frame = 0;
    if (const auto s = path.string(); s.find('#') != std::string::npos) {
        const auto hash = s.rfind('#');
        const auto digits = s.substr(hash + 1);
        if (!digits.empty() && std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            file = s.substr(0, hash);
            frame = std::atoi(digits.c_str());
        }
    }
    if (frame > 0) {
        std::string err;
        auto wav = readWav(file, &err);
        if (!wav) {
            setError(error, file.filename().string() + ": " + err);
            return nullptr;
        }
        const auto frameSize = frameSizeOf(*wav);
        const auto start = static_cast<size_t>(frame - 1) * frameSize;
        if (frameSize < 3 || start + frameSize > wav->samples.size()) {
            setError(error, file.filename().string() + ": no frame " + std::to_string(frame));
            return nullptr;
        }
        std::vector<float> cycle(wav->samples.begin() + static_cast<std::ptrdiff_t>(start),
                                 wav->samples.begin() + static_cast<std::ptrdiff_t>(start + frameSize));
        return makeWavetable(file.stem().string() + " " + std::to_string(frame), {std::move(cycle)});
    }

    std::string err;
    auto wav = readWav(file, &err);
    if (!wav) {
        setError(error, file.filename().string() + ": " + err);
        return nullptr;
    }
    if (wav->samples.size() < 3) {
        setError(error, file.filename().string() + ": too short");
        return nullptr;
    }
    return makeWavetable(file.stem().string(), {std::move(wav->samples)});
}

int wavetableFrameCount(const std::filesystem::path& file) {
    const auto info = readWavInfo(file); // header only: listing many files must stay cheap
    if (!info || info->numFrames < 3)
        return 0;
    const auto frameSize = frameSizeOf(info->numFrames, info->clmFrameSize);
    return static_cast<int>(std::min(info->numFrames / frameSize, static_cast<size_t>(Wavetable::kMaxFrames)));
}

std::shared_ptr<Wavetable> loadWavetable(const std::filesystem::path& path, std::string* error) {
    namespace fs = std::filesystem;
    std::error_code ec;

    if (fs::is_directory(path, ec)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(path, ec)) {
            auto ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (entry.is_regular_file(ec) && ext == ".wav")
                files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        if (files.size() > static_cast<size_t>(Wavetable::kMaxFrames))
            files.resize(static_cast<size_t>(Wavetable::kMaxFrames));

        std::vector<std::vector<float>> cycles;
        for (const auto& f : files)
            if (auto wav = readWav(f); wav && wav->samples.size() >= 3)
                cycles.push_back(std::move(wav->samples));
        if (cycles.empty()) {
            setError(error, path.filename().string() + ": no readable .wav files");
            return nullptr;
        }
        return makeWavetable(path.filename().string(), cycles);
    }

    std::string err;
    auto wav = readWav(path, &err);
    if (!wav) {
        setError(error, path.filename().string() + ": " + err);
        return nullptr;
    }

    const auto total = wav->samples.size();
    const size_t frameSize = frameSizeOf(*wav);

    if (frameSize < 3) {
        setError(error, path.filename().string() + ": too short");
        return nullptr;
    }

    std::vector<std::vector<float>> cycles;
    for (size_t start = 0; start + frameSize <= total && cycles.size() < static_cast<size_t>(Wavetable::kMaxFrames); start += frameSize)
        cycles.emplace_back(wav->samples.begin() + static_cast<std::ptrdiff_t>(start),
                            wav->samples.begin() + static_cast<std::ptrdiff_t>(start + frameSize));
    return makeWavetable(path.stem().string(), cycles);
}

} // namespace moder
