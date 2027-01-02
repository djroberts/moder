#include "PdLibrary.h"

#include <unordered_map>

namespace {

constexpr juce::int64 kMaxFileSize = 2 * 1024 * 1024; // tone dumps are ~270 bytes; banks a few KB

// FNV-1a over the voice's values (the name is left out: the same sound saved under two names is one voice)
std::uint64_t hashOf(const moder::PdSettings& s) {
    std::uint64_t h = 1469598103934665603ULL;
    auto add = [&](int v) {
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(v));
        h *= 1099511628211ULL;
    };
    add(s.lineMode); add(s.ring); add(s.noise); add(s.octave); add(s.detuneDown); add(s.detuneOctave);
    add(s.detuneNote); add(s.detuneFine); add(s.vibWave); add(s.vibDelay); add(s.vibRate); add(s.vibDepth);
    for (const auto& l : s.lines) {
        add(l.wave1); add(l.wave2); add(l.dcwKeyFollow); add(l.dcaKeyFollow);
        for (const auto* e : {&l.dco, &l.dcw, &l.dca}) {
            add(e->sustain); add(e->end);
            for (int i = 0; i < moder::kPdSteps; ++i) {
                add(e->rate[static_cast<size_t>(i)]);
                add(e->level[static_cast<size_t>(i)]);
            }
        }
    }
    return h;
}

} // namespace

PdLibrary::PdLibrary() : juce::Thread("Moder PD library") {
    voices_ = std::make_shared<const VoiceList>();
    scanFolder_ = folder();
    if (scanFolder_.isDirectory())
        startThread(juce::Thread::Priority::low);
}

PdLibrary::~PdLibrary() {
    stopThread(-1);
    cancelPendingUpdate();
}

void PdLibrary::setFolder(const juce::File& f) {
    settings_->setPdFolder(f);
    rescan();
}

void PdLibrary::rescan() {
    stopThread(-1);
    {
        const juce::ScopedLock sl(lock_);
        scanFolder_ = folder();
        if (!scanFolder_.isDirectory())
            voices_ = std::make_shared<const VoiceList>();
    }
    numFiles_ = 0;
    numDuplicates_ = 0;
    sendChangeMessage();
    if (scanFolder_.isDirectory())
        startThread(juce::Thread::Priority::low);
}

std::shared_ptr<const PdLibrary::VoiceList> PdLibrary::voices() const {
    const juce::ScopedLock sl(lock_);
    return voices_;
}

juce::String PdLibrary::status() const {
    if (!hasFolder())
        return folder().getFullPathName().isEmpty() ? "No folder chosen" : "Folder not found";
    juce::String s;
    if (isScanning())
        s << "Scanning... " << juce::roundToInt(progress() * 100.0f) << " %  -  ";
    s << static_cast<int>(voices()->size()) << " voices in " << numFiles() << (numFiles() == 1 ? " file" : " files");
    if (numDuplicates() > 0)
        s << "  -  " << numDuplicates() << " duplicates folded";
    return s;
}

PdLibrary::VoiceList PdLibrary::readFile(const juce::File& f, const juce::File& root) {
    VoiceList out;
    if (f.getSize() > kMaxFileSize)
        return out;
    juce::MemoryBlock data;
    if (!f.loadFileAsData(data))
        return out;
    const auto dumps = moder::pd::parseSysex(static_cast<const std::uint8_t*>(data.getData()), data.getSize());
    const auto bank = f.getFileNameWithoutExtension();
    const auto rel = f.getRelativePathFrom(root);
    const auto folder = f.getParentDirectory() == root ? juce::String() : f.getParentDirectory().getRelativePathFrom(root);
    for (size_t k = 0; k < dumps.size(); ++k) {
        Voice v;
        v.name = dumps[k].name.empty() ? (dumps.size() == 1 ? bank : bank + " " + juce::String(static_cast<int>(k) + 1))
                                       : juce::String(dumps[k].name);
        v.bank = bank;
        v.folder = folder;
        v.path = rel;
        v.index = static_cast<int>(k);
        v.settings = dumps[k].settings;
        v.hash = hashOf(v.settings);
        v.searchText = (v.name + " " + bank + " " + folder).toLowerCase();
        out.push_back(std::move(v));
    }
    return out;
}

void PdLibrary::run() {
    scanning_ = true;
    progress_ = 0.0f;
    juce::File root;
    {
        const juce::ScopedLock sl(lock_);
        root = scanFolder_;
    }
    const auto files = root.findChildFiles(juce::File::findFiles, true, "*.syx;*.SYX;*.Syx");
    auto list = std::make_shared<VoiceList>();
    std::unordered_map<std::uint64_t, size_t> seen;
    int dupes = 0, withVoices = 0;
    for (int i = 0; i < files.size(); ++i) {
        if (threadShouldExit()) {
            scanning_ = false;
            return;
        }
        auto found = readFile(files[i], root);
        if (!found.empty())
            ++withVoices;
        for (auto& v : found) {
            if (auto it = seen.find(v.hash); it != seen.end()) {
                ++(*list)[it->second].copies;
                ++dupes;
                continue;
            }
            seen.emplace(v.hash, list->size());
            list->push_back(std::move(v));
        }
        progress_ = static_cast<float>(i + 1) / static_cast<float>(std::max(1, files.size()));
    }
    std::sort(list->begin(), list->end(), [](const Voice& a, const Voice& b) {
        const int c = a.path.compareNatural(b.path);
        return c != 0 ? c < 0 : a.index < b.index;
    });
    {
        const juce::ScopedLock sl(lock_);
        voices_ = std::move(list);
    }
    numFiles_ = withVoices;
    numDuplicates_ = dupes;
    scanning_ = false;
    triggerAsyncUpdate();
}
