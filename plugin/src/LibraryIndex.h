#pragma once

#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <memory>
#include <vector>

// The preset / sample folders, scanned on a background thread. Menus and source stepping read a snapshot,
// so the message thread never touches the disk for them: the folders may live on a cloud drive (iCloud
// "Documents"), where a single directory listing or header read can block for seconds.
// One per process (juce::SharedResourcePointer<LibraryIndex>).
class LibraryIndex : private juce::Thread {
public:
    struct Entry {
        juce::File file;
        int frames = 0; // .wav: wavetable frame count (1 for a single cycle, 0 unreadable); other types 0
    };
    struct Node {
        juce::File dir;
        std::vector<Node> subs;     // sorted; folders are scanned kMaxDepth deep
        std::vector<Entry> files;   // sorted; audio files and .sfz only
    };
    static constexpr int kMaxDepth = 6;

    LibraryIndex();
    ~LibraryIndex() override;

    // The last scan of `root` (null until its first scan finishes). Also queues a rescan when the snapshot is
    // more than a moment old, so files added meanwhile show up on the next call.
    std::shared_ptr<const Node> get(const juce::File& root);

    // Queues a scan of `root` (e.g. when an editor opens, so its menu is ready).
    void prefetch(const juce::File& root);

private:
    void run() override;

    struct Slot {
        std::shared_ptr<const Node> tree;
        juce::uint32 scannedAt = 0; // ms counter when the last scan finished
        bool queued = false;
    };
    juce::CriticalSection lock_;
    std::map<juce::String, Slot> slots_;
    std::vector<juce::File> queue_;
};

// True for the extensions in `pattern` ("*.wav;*.sfz", as juce's wildcard lists), case-insensitively.
bool libraryMatches(const juce::File& file, const juce::String& pattern);

// Mirrors `node` into `menu`: folders (maxDepth deep, empty ones left out) as submenus, files matching `pattern`
// as items. Each item's id is baseId + its 1-based position in `targets`; stops once `targets` holds maxItems.
void addLibraryTree(juce::PopupMenu& menu, const LibraryIndex::Node& node, const juce::String& pattern,
                    std::vector<juce::File>& targets, int baseId = 0, int maxDepth = LibraryIndex::kMaxDepth,
                    size_t maxItems = 4000);
