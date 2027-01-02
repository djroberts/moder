#pragma once

#include "DxLibrary.h"

#include "moder/PhaseDist.h"

#include <atomic>
#include <memory>
#include <vector>

/** The phase distortion library: every tone dump in the folder chosen in Settings (.syx files, sub-folders included),
    indexed on a background thread. Shared by every plugin instance (juce::SharedResourcePointer<PdLibrary>); the folder
    is kept in the FM library's settings file (DxLibrary::pdFolder). Voices that appear more than once (collections
    repeat banks) are folded into one. Message-thread API, except where noted. */
class PdLibrary final : public juce::ChangeBroadcaster, private juce::Thread, private juce::AsyncUpdater {
public:
    struct Voice {
        juce::String name;   // the dump's own name, else "<bank> <n>"
        juce::String bank;   // file name without extension
        juce::String folder; // relative to the library folder ("" = top)
        juce::String path;   // the file, relative to the library folder
        int index = 0;       // in the file (0-based)
        int copies = 1;
        std::uint64_t hash = 0;
        moder::PdSettings settings;
        juce::String searchText; // lower case: name, bank, folder
    };
    using VoiceList = std::vector<Voice>;

    PdLibrary();
    ~PdLibrary() override;

    juce::File folder() const { return settings_->pdFolder(); }
    bool hasFolder() const { return folder().isDirectory(); }
    void setFolder(const juce::File&); // juce::File() clears it; scans the new folder
    void rescan();

    std::shared_ptr<const VoiceList> voices() const; // a snapshot (any thread)
    bool isScanning() const { return scanning_.load(); }
    float progress() const { return progress_.load(); }
    int numFiles() const { return numFiles_.load(); }
    int numDuplicates() const { return numDuplicates_.load(); }
    juce::String status() const;
    bool fitAmpEnvelope() const { return settings_->fitAmpEnvelope(); } // (the FM library's setting)

    // Every voice in a file's tone dumps, named as the library names them.
    static VoiceList readFile(const juce::File&, const juce::File& root);

private:
    void run() override;
    void handleAsyncUpdate() override { sendChangeMessage(); }

    juce::SharedResourcePointer<DxLibrary> settings_;
    mutable juce::CriticalSection lock_;
    std::shared_ptr<const VoiceList> voices_;
    juce::File scanFolder_;
    std::atomic<bool> scanning_{false};
    std::atomic<float> progress_{0.0f};
    std::atomic<int> numFiles_{0}, numDuplicates_{0};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PdLibrary)
};
