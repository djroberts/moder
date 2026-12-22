#include "SourceManager.h"

#include <chrono>

SourceManager::SourceManager() {
    for (auto& slot : published_)
        for (auto& p : slot)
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
        jobs_.push_back({slot, kind, std::move(path), ++s.latestGeneration});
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
        jobs_.push_back({slot, Kind::Warped, {}, ++s.latestGeneration, std::move(source), index, pulseWidth, stack});
    }
    wake_.notify_all();
}

void SourceManager::requestCustom(int slot, std::vector<moder::Harmonics> frames) {
    if (slot < 0 || slot >= kNumSlots)
        return;
    {
        std::lock_guard lock(mutex_);
        auto& s = slots_[static_cast<size_t>(slot)][static_cast<size_t>(Kind::Custom)];
        Job job{slot, Kind::Custom, {}, ++s.latestGeneration};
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
}
