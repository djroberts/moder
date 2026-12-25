#include "SourceManager.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <chrono>
#include <limits>

namespace {

// Decodes WAV / FLAC / AIFF / Ogg with JUCE: first two channels, as floats.
bool decodeWithJuce(const std::filesystem::path& path, moder::SampleBuffer& out, std::string& error) {
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const juce::File file(juce::String(path.string()));
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr) {
        error = file.existsAsFile() ? "unsupported audio format" : "file not found";
        return false;
    }
    const auto frames = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, std::numeric_limits<int>::max()));
    const int channels = reader->numChannels >= 2 ? 2 : 1;
    juce::AudioBuffer<float> buffer(channels, frames);
    if (!reader->read(&buffer, 0, frames, 0, true, channels > 1)) {
        error = "read failed";
        return false;
    }
    out.sampleRate = reader->sampleRate;
    out.left.assign(buffer.getReadPointer(0), buffer.getReadPointer(0) + frames);
    if (channels > 1)
        out.right.assign(buffer.getReadPointer(1), buffer.getReadPointer(1) + frames);
    else
        out.right.clear();
    return true;
}

} // namespace

SourceManager::SourceManager() {
    for (auto& slot : published_)
        for (auto& p : slot)
            p.store(nullptr);
    for (auto& p : publishedMultisample_)
        p.store(nullptr);
    for (auto& p : publishedSpectral_)
        p.store(nullptr);
    for (auto& p : publishedChain_)
        p.store(nullptr);
    for (auto& p : publishedGranular_)
        p.store(nullptr);
    worker_ = std::thread([this] { run(); });
}

SourceManager::~SourceManager() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void SourceManager::request(int slot, Kind kind, std::filesystem::path path) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(kind)];
        s.status.loading = !path.empty();
        jobs_.push_back({.slot = slot, .kind = kind, .path = std::move(path), .generation = ++s.latestGeneration});
    }
    wake_.notify_all();
}

void SourceManager::requestMultisample(int slot, std::optional<moder::SampleMap> map, std::string error) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Multisample)];
        s.status.loading = map.has_value();
        Job job{.slot = slot, .kind = Kind::Multisample, .generation = ++s.latestGeneration};
        job.map = std::move(map);
        job.error = std::move(error);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void SourceManager::requestSpectral(int slot, std::optional<moder::SampleMap> map, bool single, std::string error) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Spectral)];
        s.status.loading = map.has_value();
        Job job{.slot = slot, .kind = Kind::Spectral, .generation = ++s.latestGeneration};
        job.map = std::move(map);
        job.single = single;
        job.error = std::move(error);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void SourceManager::requestGranular(int slot, std::optional<moder::SampleMap> map, bool single, std::string error) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Granular)];
        s.status.loading = map.has_value();
        Job job{.slot = slot, .kind = Kind::Granular, .generation = ++s.latestGeneration};
        job.map = std::move(map);
        job.single = single;
        job.error = std::move(error);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void SourceManager::requestWaveChain(int slot, std::vector<std::optional<moder::SampleMap>> maps, std::vector<std::string> tables,
                                     std::vector<std::string> names, std::string error) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::WaveChain)];
        s.status.loading = !maps.empty();
        Job job{.slot = slot, .kind = Kind::WaveChain, .generation = ++s.latestGeneration};
        job.maps = std::move(maps);
        job.tables = std::move(tables);
        job.names = std::move(names);
        job.error = std::move(error);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void SourceManager::requestWarp(int slot, std::shared_ptr<const moder::Wavetable> source, float index, float pulseWidth,
                                const moder::WarpStack& stack) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Warped)];
        jobs_.push_back({.slot = slot, .kind = Kind::Warped, .generation = ++s.latestGeneration, .source = std::move(source), .index = index, .pulseWidth = pulseWidth, .stack = stack});
    }
    wake_.notify_all();
}

void SourceManager::requestCustom(int slot, std::vector<moder::Harmonics> frames) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Custom)];
        Job job{.slot = slot, .kind = Kind::Custom, .generation = ++s.latestGeneration};
        job.frames = std::move(frames);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

SourceManager::Status SourceManager::status(int slot, Kind kind) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(kind)].status;
}

std::shared_ptr<const moder::Wavetable> SourceManager::current(int slot, Kind kind) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(kind)].current;
}

std::shared_ptr<const moder::SpectralSource> SourceManager::currentSpectral(int slot) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Spectral)].spectral;
}

std::shared_ptr<const moder::GranularSource> SourceManager::currentGranular(int slot) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Granular)].granular;
}

std::shared_ptr<const moder::WaveChain> SourceManager::currentWaveChain(int slot) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::WaveChain)].chain;
}

std::shared_ptr<const moder::Multisample> SourceManager::currentMultisample(int slot) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Multisample)].multisample;
}

void SourceManager::run() {
    using namespace std::chrono_literals;
    std::unique_lock lock(mutex_);
    while (!quit_) {
        wake_.wait_for(lock, 250ms, [this] { return quit_ || !jobs_.empty(); });
        if (quit_)
            break;

        collectGarbage();

        while (!jobs_.empty() && !quit_) {
            Job job = std::move(jobs_.front());
            jobs_.pop_front();

            // Superseded by a newer request for the same slot: skip the work.
            if (job.generation != slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(job.kind)].latestGeneration)
                continue;

            std::shared_ptr<const moder::Wavetable> table;
            std::string error;
            if (job.kind == Kind::Multisample) {
                std::shared_ptr<const moder::Multisample> ms;
                error = job.error;
                if (job.map) {
                    lock.unlock();
                    ms = moder::buildMultisample(*job.map, [this](const std::string& path, std::string& e) { return loadSampleCached(path, e); });
                    lock.lock();
                }
                publishMultisample(job, std::move(ms), error);
                continue;
            }
            if (job.kind == Kind::Spectral) {
                std::shared_ptr<const moder::SpectralSource> src;
                error = job.error;
                if (job.map) {
                    lock.unlock();
                    std::string e;
                    if (const auto ms = moder::buildMultisample(*job.map, [this](const std::string& path, std::string& err) { return loadSampleCached(path, err); }, &e)) {
                        if (std::none_of(ms->samples.begin(), ms->samples.end(), [](const auto& b) { return b != nullptr; }))
                            error = e.empty() ? "no readable samples" : e;
                        else
                            src = moder::analyzeSpectral(*ms, job.single);
                    } else {
                        error = e;
                    }
                    lock.lock();
                }
                publishSpectral(job, std::move(src), error);
                continue;
            }
            if (job.kind == Kind::Granular) {
                std::shared_ptr<moder::GranularSource> src;
                error = job.error;
                if (job.map) {
                    lock.unlock();
                    std::string e;
                    if (auto ms = moder::buildMultisample(*job.map, [this](const std::string& path, std::string& err) { return loadSampleCached(path, err); }, &e)) {
                        if (std::none_of(ms->samples.begin(), ms->samples.end(), [](const auto& b) { return b != nullptr; })) {
                            error = e.empty() ? "no readable samples" : e;
                        } else {
                            src = std::make_shared<moder::GranularSource>();
                            src->name = job.map->name;
                            src->single = job.single;
                            src->ms = std::move(ms);
                        }
                    } else {
                        error = e;
                    }
                    lock.lock();
                }
                publishGranular(job, std::move(src), error);
                continue;
            }
            if (job.kind == Kind::WaveChain) {
                std::shared_ptr<moder::WaveChain> chain;
                error = job.error;
                if (!job.maps.empty()) {
                    lock.unlock();
                    chain = std::make_shared<moder::WaveChain>();
                    for (size_t i = 0; i < job.maps.size(); ++i) {
                        std::shared_ptr<const moder::Multisample> ms;
                        std::shared_ptr<const moder::Wavetable> osc;
                        std::string e;
                        const std::string tablePath = i < job.tables.size() ? job.tables[i] : std::string{};
                        if (!tablePath.empty()) {
                            // An oscillator source: a folder or multi-frame .wav is a wavetable, else a single cycle
                            const std::filesystem::path tableFile(tablePath);
                            const bool multi = std::filesystem::is_directory(tableFile) || moder::wavetableFrameCount(tableFile) > 1;
                            osc = loadCached(multi ? Kind::Wavetable : Kind::Waveform, tableFile, e);
                        } else if (job.maps[i]) {
                            ms = moder::buildMultisample(*job.maps[i], [this](const std::string& path, std::string& err) { return loadSampleCached(path, err); }, &e, true);
                        }
                        const std::string name = i < job.names.size() ? job.names[i] : std::string{};
                        if (ms == nullptr && osc == nullptr && error.empty())
                            error = name + ": " + (e.empty() ? std::string("not found") : e);
                        chain->sources.push_back(std::move(ms));
                        chain->tables.push_back(std::move(osc));
                        chain->names.push_back(name);
                    }
                    lock.lock();
                }
                publishWaveChain(job, std::move(chain), error);
                continue;
            }
            if (job.kind == Kind::Warped) {
                if (job.source) {
                    lock.unlock();
                    table = moder::bakeSpectral(*job.source, job.index, job.pulseWidth, job.stack);
                    lock.lock();
                }
            } else if (job.kind == Kind::Custom) {
                lock.unlock();
                table = moder::buildCustomTable(job.frames);
                lock.lock();
            } else if (!job.path.empty()) {
                lock.unlock();
                table = loadCached(job.kind, job.path, error);
                lock.lock();
            }
            publish(job, std::move(table), error);
        }
    }
}

std::shared_ptr<const moder::Wavetable> SourceManager::loadCached(Kind kind, const std::filesystem::path& path,
                                                                  std::string& error) {
    const std::string key = std::to_string(static_cast<int>(kind)) + "|" + path.string();
    {
        std::lock_guard lock(mutex_);
        if (auto it = cache_.find(key); it != cache_.end())
            if (auto hit = it->second.lock())
                return hit;
    }

    std::shared_ptr<const moder::Wavetable> table;
    try {
        table = kind == Kind::Waveform ? moder::loadSingleCycle(path, &error) : moder::loadWavetable(path, &error);
    } catch (const std::exception& e) {
        error = path.filename().string() + ": " + e.what();
    }

    if (table) {
        std::lock_guard lock(mutex_);
        cache_[key] = table;
    }
    return table;
}

std::shared_ptr<const moder::SampleBuffer> SourceManager::loadSampleCached(const std::string& path, std::string& error) {
    {
        std::lock_guard lock(mutex_);
        if (auto it = sampleCache_.find(path); it != sampleCache_.end())
            if (auto hit = it->second.lock())
                return hit;
    }
    auto buf = std::make_shared<moder::SampleBuffer>();
    try {
        if (!decodeWithJuce(path, *buf, error))
            return nullptr;
    } catch (const std::exception& e) {
        error = e.what();
        return nullptr;
    }
    buf->name = std::filesystem::path(path).filename().string();
    std::shared_ptr<const moder::SampleBuffer> shared = std::move(buf);
    std::lock_guard lock(mutex_);
    sampleCache_[path] = shared;
    return shared;
}

void SourceManager::publishMultisample(const Job& job, std::shared_ptr<const moder::Multisample> ms, const std::string& error) {
    auto& s = slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(Kind::Multisample)];
    if (job.generation != s.latestGeneration)
        return;
    s.status.loading = false;
    s.status.error = error;
    s.status.name = ms ? ms->name : std::string{};
    s.status.regions = ms ? static_cast<int>(ms->regions.size()) : 0;
    s.status.layers = ms ? ms->layers : 0;
    s.status.velocityZones = ms ? ms->velocityZones : 0;
    s.status.warnings = ms ? ms->warnings : std::vector<std::string>{};
    publishedMultisample_[static_cast<size_t>(job.slot)].store(ms.get(), std::memory_order_release);
    if (s.multisample)
        retired_.push_back({std::move(s.multisample), blocksFinished_.load(std::memory_order_acquire)});
    s.multisample = std::move(ms);
}

void SourceManager::publishSpectral(const Job& job, std::shared_ptr<const moder::SpectralSource> src, const std::string& error) {
    auto& s = slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(Kind::Spectral)];
    if (job.generation != s.latestGeneration)
        return;
    s.status.loading = false;
    s.status.error = error;
    s.status.name = src ? src->name : std::string{};
    s.status.regions = src ? static_cast<int>(src->regions.size()) : 0;
    s.status.numFrames = src && !src->frames.empty() ? src->frames.front()->frames : 0;
    publishedSpectral_[static_cast<size_t>(job.slot)].store(src.get(), std::memory_order_release);
    if (s.spectral)
        retired_.push_back({std::move(s.spectral), blocksFinished_.load(std::memory_order_acquire)});
    s.spectral = std::move(src);
}

void SourceManager::publishGranular(const Job& job, std::shared_ptr<const moder::GranularSource> src, const std::string& error) {
    auto& s = slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(Kind::Granular)];
    if (job.generation != s.latestGeneration)
        return;
    s.status.loading = false;
    s.status.error = error;
    s.status.name = src ? src->name : std::string{};
    s.status.regions = src && src->ms ? static_cast<int>(src->ms->regions.size()) : 0;
    publishedGranular_[static_cast<size_t>(job.slot)].store(src.get(), std::memory_order_release);
    if (s.granular)
        retired_.push_back({std::move(s.granular), blocksFinished_.load(std::memory_order_acquire)});
    s.granular = std::move(src);
}

void SourceManager::publishWaveChain(const Job& job, std::shared_ptr<const moder::WaveChain> chain, const std::string& error) {
    auto& s = slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(Kind::WaveChain)];
    if (job.generation != s.latestGeneration)
        return;
    s.status.loading = false;
    s.status.error = error;
    s.status.name = chain && !chain->names.empty() ? chain->names.front() : std::string{};
    s.status.regions = chain ? static_cast<int>(chain->sources.size()) : 0;
    publishedChain_[static_cast<size_t>(job.slot)].store(chain.get(), std::memory_order_release);
    if (s.chain)
        retired_.push_back({std::move(s.chain), blocksFinished_.load(std::memory_order_acquire)});
    s.chain = std::move(chain);
}

void SourceManager::publish(const Job& job, std::shared_ptr<const moder::Wavetable> table, const std::string& error) {
    auto& s = slots_[static_cast<size_t>(job.slot)][static_cast<size_t>(job.kind)];
    if (job.generation != s.latestGeneration)
        return; // a newer request arrived while loading

    s.status.loading = false;
    s.status.error = error;
    s.status.name = table ? table->name : std::string{};
    s.status.numFrames = table ? table->numFrames() : 0;

    published_[static_cast<size_t>(job.slot)][static_cast<size_t>(job.kind)].store(table.get(), std::memory_order_release);
    if (s.current)
        retired_.push_back({std::move(s.current), blocksFinished_.load(std::memory_order_acquire)});
    s.current = std::move(table);
}

void SourceManager::collectGarbage() {
    const auto now = blocksFinished_.load(std::memory_order_acquire);
    std::erase_if(retired_, [now](const Retired& r) { return now >= r.blockStamp + 2; });
    std::erase_if(cache_, [](const auto& entry) { return entry.second.expired(); });
    std::erase_if(sampleCache_, [](const auto& entry) { return entry.second.expired(); });
}
