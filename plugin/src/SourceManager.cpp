#include "SourceManager.h"

#include <juce_audio_formats/juce_audio_formats.h>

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
