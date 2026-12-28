#include "LibraryIndex.h"

#include <moder/Wavetable.h>

namespace {

constexpr juce::uint32 kStaleMs = 2000;
constexpr size_t kMaxEntries = 50'000; // a huge user folder: stop listing (Browse... reaches the rest)
const juce::String kPattern = "*.wav;*.wave;*.aif;*.aiff;*.flac;*.ogg;*.sfz";

int frameCountOf(const juce::File& f) {
    if (!f.hasFileExtension("wav"))
        return 0;
    constexpr juce::int64 singleCycleMaxBytes = 2048 * 4 * 2 + 4096; // < two 2048-sample frames of stereo 16-bit (+ chunks)
    return f.getSize() > singleCycleMaxBytes ? moder::wavetableFrameCount(f.getFullPathName().toStdString()) : 1;
}

void scan(LibraryIndex::Node& node, int depth, size_t& entries, juce::Thread& thread) {
    if (thread.threadShouldExit() || entries >= kMaxEntries)
        return;
    if (depth < LibraryIndex::kMaxDepth) {
        auto dirs = node.dir.findChildFiles(juce::File::findDirectories, false);
        dirs.sort();
        for (const auto& d : dirs) {
            auto& sub = node.subs.emplace_back();
            sub.dir = d;
            scan(sub, depth + 1, entries, thread);
        }
    }
    auto files = node.dir.findChildFiles(juce::File::findFiles, false, kPattern);
    files.sort();
    for (const auto& f : files) {
        if (thread.threadShouldExit() || entries >= kMaxEntries)
            return;
        node.files.push_back({f, frameCountOf(f)});
        ++entries;
    }
}

} // namespace

bool libraryMatches(const juce::File& file, const juce::String& pattern) {
    for (const auto& p : juce::StringArray::fromTokens(pattern, ";", ""))
        if (file.getFileName().matchesWildcard(p.trim(), true))
            return true;
    return false;
}

void addLibraryTree(juce::PopupMenu& menu, const LibraryIndex::Node& node, const juce::String& pattern,
                    std::vector<juce::File>& targets, int baseId, int maxDepth, size_t maxItems) {
    if (maxDepth > 0)
        for (const auto& sub : node.subs) {
            juce::PopupMenu subMenu;
            addLibraryTree(subMenu, sub, pattern, targets, baseId, maxDepth - 1, maxItems);
            if (subMenu.getNumItems() > 0)
                menu.addSubMenu(sub.dir.getFileName(), subMenu);
        }
    for (const auto& e : node.files) {
        if (targets.size() >= maxItems)
            return;
        if (!libraryMatches(e.file, pattern))
            continue;
        targets.push_back(e.file);
        menu.addItem(baseId + static_cast<int>(targets.size()), e.file.getFileNameWithoutExtension());
    }
}

LibraryIndex::LibraryIndex() : juce::Thread("Moder library") { startThread(juce::Thread::Priority::low); }

LibraryIndex::~LibraryIndex() { stopThread(4000); }

std::shared_ptr<const LibraryIndex::Node> LibraryIndex::get(const juce::File& root) {
    const juce::ScopedLock sl(lock_);
    auto& slot = slots_[root.getFullPathName()];
    if (!slot.queued && (slot.tree == nullptr || juce::Time::getMillisecondCounter() - slot.scannedAt > kStaleMs)) {
        slot.queued = true;
        queue_.push_back(root);
        notify();
    }
    return slot.tree;
}

void LibraryIndex::prefetch(const juce::File& root) { get(root); }

void LibraryIndex::run() {
    while (!threadShouldExit()) {
        juce::File root;
        {
            const juce::ScopedLock sl(lock_);
            if (!queue_.empty()) {
                root = queue_.front();
                queue_.erase(queue_.begin());
            }
        }
        if (root == juce::File{}) {
            wait(-1);
            continue;
        }

        auto tree = std::make_shared<Node>();
        tree->dir = root;
        size_t entries = 0;
        if (root.isDirectory())
            scan(*tree, 0, entries, *this);
        if (threadShouldExit())
            break;

        const juce::ScopedLock sl(lock_);
        auto& slot = slots_[root.getFullPathName()];
        slot.tree = std::move(tree);
        slot.scannedAt = juce::Time::getMillisecondCounter();
        slot.queued = false;
    }
}
