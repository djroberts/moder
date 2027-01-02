#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include "moder/Dx7.h"
#include "moder/FmImport.h"

#include <atomic>
#include <memory>
#include <vector>

/** The FM library: every voice in the folder chosen in Settings (6-op sysex banks .syx / .dx7, and 4-op patch
    files .opm / .tfi / .vgi converted by moder::fmimport), scanned on a background thread
    and cached (so the next start only rereads files that changed). Shared by every plugin instance in the
    process (juce::SharedResourcePointer<DxLibrary>); settings, favourites and the cache live in the user's
    application data folder (Moder/), shared across processes too.

    Voices are deduplicated by their data (collections repeat the classic banks many times over) and given a
    category guessed from their name, their bank's name and folder names. Message-thread API, except where noted. */
class DxLibrary final : public juce::ChangeBroadcaster, private juce::Thread, private juce::AsyncUpdater {
public:
    enum Category {
        Piano = 0, EPiano, Organ, Keys, Bells, Mallets, Bass, Brass, Strings, Pad, Lead, Pluck, Wind, Vocal, Percussion, Fx, Other,
        kNumCategories
    };
    static juce::String categoryName(int c);
    static juce::Colour categoryColour(int c);
    // A category from a voice name and its context (bank file name, folder names): Other if nothing matches.
    static int guessCategory(const juce::String& name, const juce::String& bank, const juce::String& folders);

    struct Voice {
        juce::String name;      // as on the DX7's display
        juce::String bank;      // file name without extension
        juce::String folder;    // the file's folder, relative to the library folder ("" = top)
        juce::String path;      // the file, relative to the library folder
        int index = 0;          // in the file (0-based)
        int category = Other;
        int copies = 1;         // how often the same voice appears in the library
        std::uint64_t hash = 0;
        moder::dx7::VoiceData data{};   // 6-op voice (for chip patches: their classic approximation)
        bool isChip = false;             // a 4-op / 2-op chip patch (chip below), played on its chip model
        moder::fmimport::ChipPatch chip;
        juce::String searchText; // lower case: name, bank, folder, category
    };
    using VoiceList = std::vector<Voice>;

    DxLibrary();
    ~DxLibrary() override;

    juce::File folder() const;
    bool hasFolder() const { return folder().isDirectory(); }
    void setFolder(const juce::File&); // forgets the old library and scans the new folder
    void rescan();                     // rereads changed files (force: every file)
    void rescanAll();

    bool fitAmpEnvelope() const;
    void setFitAmpEnvelope(bool);
    bool auditionOnSelect() const;
    void setAuditionOnSelect(bool);

    // An extra folder of samples (.wav etc., and .sfz) offered by the granular and spectral load menus
    // (not scanned; "" = none). Stored in the same settings file.
    juce::File sampleFolder() const;
    void setSampleFolder(const juce::File&); // juce::File() clears it
    // The phase distortion library's folder (scanned by PdLibrary; stored here so both share one settings file).
    juce::File pdFolder() const;
    void setPdFolder(const juce::File&); // juce::File() clears it

    // A snapshot of the library (cheap to copy, never changes; a new one replaces it after a scan). Any thread.
    std::shared_ptr<const VoiceList> voices() const;
    int numFiles() const { return numFiles_.load(); }
    int numDuplicates() const { return numDuplicates_.load(); }
    bool isScanning() const { return scanning_.load(); }
    float progress() const { return progress_.load(); } // 0..1 while scanning
    juce::String status() const;

    bool isFavourite(std::uint64_t hash) const;
    void setFavourite(std::uint64_t hash, bool);
    std::vector<std::uint64_t> recent() const; // most recent first
    void addRecent(std::uint64_t hash);

    // Reads a voice's data from its file (or the cache); false if it is gone.
    // `chips` (optional): per voice, the native chip patch (packed; all zero for 6-op sysex voices).
    static bool readFile(const juce::File&, std::vector<moder::dx7::VoiceData>& out,
                         std::vector<moder::fmimport::Packed>* chips = nullptr);

private:
    void run() override;
    void handleAsyncUpdate() override;
    // Scan-thread steps; each stops early (returning false) when the thread is asked to exit, so
    // stopThread never has to kill it by force (a big library takes seconds to load / publish).
    bool loadCache();
    bool saveCache();
    bool publish();
    juce::File cacheFile() const;

    struct FileRecord {
        juce::String path; // relative
        juce::int64 modified = 0, size = 0;
        std::vector<moder::dx7::VoiceData> voices;
        std::vector<moder::fmimport::Packed> chips; // empty, or one per voice
    };

    std::unique_ptr<juce::PropertiesFile> props_;
    mutable juce::CriticalSection lock_;
    std::shared_ptr<const VoiceList> voices_;
    std::vector<FileRecord> files_; // the scan thread's (and loadCache's) view
    juce::File scanFolder_;
    std::atomic<bool> scanning_{false}, forceAll_{false}, cacheLoaded_{false};
    std::atomic<float> progress_{0.0f};
    std::atomic<int> numFiles_{0}, numDuplicates_{0};
    juce::String lastError_;
    std::vector<std::uint64_t> favourites_, recent_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DxLibrary)
};
