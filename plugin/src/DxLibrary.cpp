#include "DxLibrary.h"

#include <unordered_map>

namespace {

constexpr juce::int64 kMaxFileSize = 4 * 1024 * 1024; // banks are a few KB; anything big is not one
constexpr juce::int64 kMaxLogSize = 16 * 1024 * 1024; // register logs (.vgm / .vgz)
constexpr int kCacheMagic = 0x3758444d;               // "MDX7"
constexpr int kCacheVersion = 2; // 2: native chip patches next to the voices
constexpr int kMaxRecent = 40;

const char* const kFolderKey = "dx7Folder";
const char* const kFitKey = "dx7FitAmpEnvelope";
const char* const kAuditionKey = "dx7Audition";
const char* const kFavouritesKey = "dx7Favourites";
const char* const kRecentKey = "dx7Recent";
const char* const kSampleFolderKey = "sampleFolder";
const char* const kPdFolderKey = "pdFolder";

juce::PropertiesFile::Options settingsOptions() {
    juce::PropertiesFile::Options o;
    o.applicationName = "Moder";
    o.filenameSuffix = ".settings";
    o.folderName = "Moder";
    o.osxLibrarySubFolder = "Application Support";
    o.storageFormat = juce::PropertiesFile::storeAsXML;
    o.processLock = nullptr;
    return o;
}

juce::String hashText(std::uint64_t h) { return juce::String::toHexString(static_cast<juce::int64>(h)); }
std::uint64_t parseHash(const juce::String& s) { return static_cast<std::uint64_t>(s.getHexValue64()); }

std::vector<std::uint64_t> parseHashes(const juce::String& s) {
    std::vector<std::uint64_t> out;
    for (const auto& t : juce::StringArray::fromTokens(s, ",", {}))
        if (t.isNotEmpty())
            out.push_back(parseHash(t));
    return out;
}
juce::String joinHashes(const std::vector<std::uint64_t>& v) {
    juce::StringArray a;
    for (auto h : v)
        a.add(hashText(h));
    return a.joinIntoString(",");
}

// Keywords per category, checked in this order (the first match wins, so "STEEL DRUM" is a mallet, not a drum,
// and "BASSOON" a wind). "=XX" matches a whole word only (words split at anything but letters); others anywhere.
struct CategoryWords {
    int category;
    std::vector<const char*> words;
};
const std::vector<CategoryWords>& categoryWords() {
    using L = DxLibrary;
    static const std::vector<CategoryWords> table = {
        {L::Mallets, {"MARIMBA", "VIBE", "XYLO", "KALIMBA", "MALLET", "STEEL DR", "STEELDR", "STL DR", "BALAFON", "MBIRA", "LOG DRUM", "=VIB"}},
        {L::Percussion, {"COWBELL", "DRUM", "SNARE", "KICK", "CONGA", "BONGO", "TIMPANI", "TIMP", "PERC", "CYMBAL", "HIHAT", "HI-HAT", "HI HAT",
                         "CLAP", "TABLA", "WOODBLOCK", "WOOD BLOCK", "SHAKER", "TAMB", "CASTANET", "TOMTOM", "=TOM", "=TOMS", "=SD", "=BD", "=HH"}},
        {L::EPiano, {"E.PIANO", "E.PNO", "EPIANO", "E PIANO", "E-PIANO", "EL.PIANO", "EL PIANO", "ELEC PIANO", "ELECPIANO", "RHODES", "WURLI",
                     "FENDER", "TINE", "SUITCASE", "DYNO", "=EP", "=EPNO", "=EPIAN", "=ELP"}},
        {L::Keys, {"CLAV", "HARPSI", "HRPSCD", "CELEST", "TOY PIANO", "TOYPIANO", "ACCORD", "MUSETTE", "CEMBALO", "SPINET", "=KEYS", "=HPSCD"}},
        {L::Piano, {"PIANO", "PNO", "GRAND", "HONKY", "=PIA"}},
        {L::Organ, {"ORGAN", "HAMMOND", "DRAWBAR", "LESLIE", "FARFISA", "CHURCH", "PIPE ORG", "PIPEORG", "CALLIOPE", " B3", " B-3", "=ORG", "=ORGN"}},
        {L::Wind, {"BASSOON", "FLUTE", "FLUTES", "PICCOLO", "RECORDER", "PANFLUTE", "PAN FLUTE", "PANPIPE", "PAN PIPE", "SHAKU", "OCARINA", "WHISTLE",
                   "HARMONICA", "CLARI", "OBOE", "SAX", "BAGPIPE", "ENGLISH H", "WOODWIND", "REED", "BOTTLE", "=FLT", "=FL", "=CLA"}},
        {L::Bass, {"BASS", "SLAP", "FRETLES", "=BS", "=BAS", "=BSS", "=SYNBS", "=SUBBS"}},
        {L::Brass, {"BRASS", "TRUMPET", "TROMB", "HORN", "TUBA", "FLUGEL", "CORNET", "FANFARE", "=BRS", "=TRP", "=TPT", "=BRAS", "=BRSS"}},
        {L::Strings, {"STRING", "STRNG", "STRGS", "VIOLIN", "VIOLA", "CELLO", "ORCH", "ENSEMBLE", "PIZZ", "FIDDLE", "=STR", "=STRS", "=STRG", "=VLN"}},
        {L::Vocal, {"CHOIR", "VOCAL", "CHOIRS", "HUMAN", "AAH", "OOH", "VOICES", "=VOX", "=VOICE"}},
        {L::Bells, {"BELL", "CHIME", "GLOCK", "TUBULAR", "GONG", "CARILLON", "TINKLE", "CRYSTAL", "GLASS", "=BEL"}},
        {L::Pluck, {"GUITAR", "GUIT", "HARP", "KOTO", "SITAR", "BANJO", "MANDO", "PLUCK", "SHAMISEN", "LUTE", "DULCIMER", "ZITHER", "NYLON",
                    "CLAVINET", "=GTR", "=GT", "=EGTR"}},
        {L::Pad, {"PAD", "SWEEP", "ATMOS", "SPACE", "WARM", "HALO", "SOUNDTRACK", "DRONE", "CLOUD", "WAVES", "ANGEL", "DREAM", "MIST"}},
        {L::Lead, {"LEAD", "SOLO", "SYNTH", "SQUARE", "SAWTOOTH", "MOOG", "OBERH", "PROPHET", "=SYN", "=SAW", "=SQR", "=LD"}},
        {L::Fx, {"SFX", "EFFECT", "NOISE", "WIND", "THUNDER", "LASER", "SIREN", "BIRD", "HELICOP", "EXPLO", "ZAP", "UFO", "ALARM", "TRAIN",
                 "OCEAN", "RAIN", "SURF", "STORM", "=FX"}},
    };
    return table;
}

int matchCategory(const juce::String& text) {
    if (text.isEmpty())
        return -1;
    const auto upper = " " + text.toUpperCase() + " ";
    juce::StringArray words;
    {
        juce::String w;
        for (auto c : upper) {
            if (juce::CharacterFunctions::isLetter(c))
                w += c;
            else if (w.isNotEmpty()) {
                words.add(w);
                w.clear();
            }
        }
    }
    for (const auto& cw : categoryWords())
        for (const char* k : cw.words) {
            if (k[0] == '=') {
                if (words.contains(juce::String(k + 1)))
                    return cw.category;
            } else if (upper.contains(k)) {
                return cw.category;
            }
        }
    return -1;
}

} // namespace

//==============================================================================
juce::String DxLibrary::categoryName(int c) {
    static const char* const names[kNumCategories] = {"Piano", "E.Piano", "Organ", "Keys", "Bells", "Mallets", "Bass", "Brass",
                                                      "Strings", "Pads", "Leads", "Plucked", "Winds", "Vocal", "Percussion", "FX", "Other"};
    return names[juce::jlimit(0, kNumCategories - 1, c)];
}

juce::Colour DxLibrary::categoryColour(int c) {
    static const juce::uint32 colours[kNumCategories] = {
        0xff5b7cfa, 0xff2f9bff, 0xffb4690e, 0xff8b5cf6, 0xff00b4d8, 0xff14b8a6, 0xffe11d48, 0xfff59e0b,
        0xffd946ef, 0xff6366f1, 0xffff4f6d, 0xff22c55e, 0xff0ea5e9, 0xffec4899, 0xffef6c00, 0xff64748b, 0xff94a3b8};
    return juce::Colour(colours[juce::jlimit(0, kNumCategories - 1, c)]);
}

int DxLibrary::guessCategory(const juce::String& name, const juce::String& bank, const juce::String& folders) {
    if (name.trim().equalsIgnoreCase("INIT VOICE") || name.trim().isEmpty())
        return Other;
    for (const auto* t : {&name, &bank, &folders}) {
        const int c = matchCategory(*t);
        if (c >= 0)
            return c;
    }
    return Other;
}

//==============================================================================
DxLibrary::DxLibrary() : juce::Thread("Moder FM library") {
    // MODER_SETTINGS_DIR (tests) keeps the settings, favourites and cache away from the user's own
    const auto dir = juce::SystemStats::getEnvironmentVariable("MODER_SETTINGS_DIR", {});
    if (dir.isNotEmpty())
        props_ = std::make_unique<juce::PropertiesFile>(juce::File(dir).getChildFile("Moder.settings"), settingsOptions());
    else
        props_ = std::make_unique<juce::PropertiesFile>(settingsOptions());
    favourites_ = parseHashes(props_->getValue(kFavouritesKey));
    recent_ = parseHashes(props_->getValue(kRecentKey));
    voices_ = std::make_shared<const VoiceList>();
    scanFolder_ = folder();
    if (scanFolder_.isDirectory())
        startThread(juce::Thread::Priority::low);
}

// The scan checks threadShouldExit often, so waiting for it is short; a timeout would kill the thread by
// force mid-allocation / mid-lock and crash later.
DxLibrary::~DxLibrary() {
    stopThread(-1);
    cancelPendingUpdate();
}

juce::File DxLibrary::folder() const {
    const auto path = props_->getValue(kFolderKey);
    return path.isEmpty() ? juce::File() : juce::File(path);
}

void DxLibrary::setFolder(const juce::File& f) {
    stopThread(-1);
    props_->setValue(kFolderKey, f.getFullPathName());
    props_->saveIfNeeded();
    {
        const juce::ScopedLock sl(lock_);
        scanFolder_ = f;
        files_.clear();
        voices_ = std::make_shared<const VoiceList>();
        lastError_.clear();
    }
    numFiles_ = 0;
    numDuplicates_ = 0;
    cacheLoaded_ = true; // a new folder: nothing cached for it
    forceAll_ = false;
    sendChangeMessage();
    if (f.isDirectory())
        startThread(juce::Thread::Priority::low);
}

void DxLibrary::rescan() {
    stopThread(-1);
    {
        const juce::ScopedLock sl(lock_);
        scanFolder_ = folder();
    }
    if (scanFolder_.isDirectory())
        startThread(juce::Thread::Priority::low);
}

void DxLibrary::rescanAll() {
    forceAll_ = true;
    rescan();
}

bool DxLibrary::fitAmpEnvelope() const { return props_->getBoolValue(kFitKey, true); }
void DxLibrary::setFitAmpEnvelope(bool b) {
    props_->setValue(kFitKey, b);
    props_->saveIfNeeded();
}
bool DxLibrary::auditionOnSelect() const { return props_->getBoolValue(kAuditionKey, true); }
void DxLibrary::setAuditionOnSelect(bool b) {
    props_->setValue(kAuditionKey, b);
    props_->saveIfNeeded();
}

juce::File DxLibrary::sampleFolder() const {
    const auto path = props_->getValue(kSampleFolderKey);
    return path.isEmpty() ? juce::File() : juce::File(path);
}
void DxLibrary::setSampleFolder(const juce::File& f) {
    props_->setValue(kSampleFolderKey, f == juce::File() ? juce::String() : f.getFullPathName());
    props_->saveIfNeeded();
    sendChangeMessage();
}

juce::File DxLibrary::pdFolder() const {
    const auto path = props_->getValue(kPdFolderKey);
    return path.isEmpty() ? juce::File() : juce::File(path);
}
void DxLibrary::setPdFolder(const juce::File& f) {
    props_->setValue(kPdFolderKey, f == juce::File() ? juce::String() : f.getFullPathName());
    props_->saveIfNeeded();
    sendChangeMessage();
}

std::shared_ptr<const DxLibrary::VoiceList> DxLibrary::voices() const {
    const juce::ScopedLock sl(lock_);
    return voices_;
}

juce::String DxLibrary::status() const {
    if (!hasFolder())
        return folder().getFullPathName().isEmpty() ? "No folder chosen" : "Folder not found";
    const auto v = voices();
    juce::String s;
    if (isScanning())
        s << "Scanning... " << juce::roundToInt(progress() * 100.0f) << " %  -  ";
    s << juce::String(static_cast<int>(v->size())) << " voices in " << numFiles() << (numFiles() == 1 ? " file" : " files");
    if (numDuplicates() > 0)
        s << "  -  " << numDuplicates() << " duplicates folded";
    return s;
}

bool DxLibrary::isFavourite(std::uint64_t hash) const {
    return std::find(favourites_.begin(), favourites_.end(), hash) != favourites_.end();
}

void DxLibrary::setFavourite(std::uint64_t hash, bool on) {
    favourites_.erase(std::remove(favourites_.begin(), favourites_.end(), hash), favourites_.end());
    if (on)
        favourites_.push_back(hash);
    props_->setValue(kFavouritesKey, joinHashes(favourites_));
    props_->saveIfNeeded();
    sendChangeMessage();
}

std::vector<std::uint64_t> DxLibrary::recent() const { return recent_; }

void DxLibrary::addRecent(std::uint64_t hash) {
    recent_.erase(std::remove(recent_.begin(), recent_.end(), hash), recent_.end());
    recent_.insert(recent_.begin(), hash);
    if (recent_.size() > static_cast<size_t>(kMaxRecent))
        recent_.resize(static_cast<size_t>(kMaxRecent));
    props_->setValue(kRecentKey, joinHashes(recent_));
    props_->saveIfNeeded();
}

bool DxLibrary::readFile(const juce::File& f, std::vector<moder::dx7::VoiceData>& out, std::vector<moder::fmimport::Packed>* chips) {
    out.clear();
    if (chips != nullptr)
        chips->clear();
    auto ext = f.getFileExtension().toLowerCase().toStdString();
    const bool log = ext == ".vgm" || ext == ".vgz";
    if (!f.existsAsFile() || f.getSize() > (log ? kMaxLogSize : kMaxFileSize))
        return false;
    juce::MemoryBlock mb;
    if (!f.loadFileAsData(mb))
        return false;
    if (ext == ".vgz" || (ext == ".vgm" && mb.getSize() > 2 && static_cast<const std::uint8_t*>(mb.getData())[0] == 0x1f)) {
        juce::MemoryInputStream raw(mb, false);
        juce::GZIPDecompressorInputStream gz(&raw, false, juce::GZIPDecompressorInputStream::gzipFormat);
        juce::MemoryBlock plain;
        juce::MemoryOutputStream o(plain, false);
        o.writeFromInputStream(gz, kMaxLogSize * 4);
        o.flush();
        mb = plain;
        ext = ".vgm";
    }
    const auto* bytes = static_cast<const std::uint8_t*>(mb.getData());
    if (moder::fmimport::isPatchExtension(ext)) {
        const auto base = f.getFileNameWithoutExtension().toUpperCase().toStdString();
        for (const auto& p : moder::fmimport::parseFile(ext, bytes, mb.getSize(), log ? base.substr(0, 6) : base)) {
            out.push_back(moder::fmimport::toClassic(p));
            if (chips != nullptr)
                chips->push_back(moder::fmimport::pack(p));
        }
    } else {
        out = moder::dx7::parseSysex(bytes, mb.getSize());
    }
    return true;
}

//==============================================================================
juce::File DxLibrary::cacheFile() const {
    return props_->getFile().getSiblingFile("dx7-library.cache");
}

bool DxLibrary::loadCache() {
    juce::FileInputStream in(cacheFile());
    cacheLoaded_ = true;
    if (!in.openedOk() || in.readInt() != kCacheMagic || in.readInt() != kCacheVersion)
        return true;
    juce::File dir;
    {
        const juce::ScopedLock sl(lock_);
        dir = scanFolder_;
    }
    if (in.readString() != dir.getFullPathName())
        return true;
    const int n = in.readInt();
    std::vector<FileRecord> files;
    for (int i = 0; i < n && !in.isExhausted(); ++i) {
        if ((i & 63) == 0 && threadShouldExit()) {
            cacheLoaded_ = false; // the next scan loads it again
            return false;
        }
        FileRecord r;
        r.path = in.readString();
        r.modified = in.readInt64();
        r.size = in.readInt64();
        const int count = in.readInt();
        if (count < 0 || count > 4096)
            return true; // corrupt
        r.voices.resize(static_cast<size_t>(count));
        for (auto& v : r.voices)
            if (in.read(v.data(), moder::dx7::kVoiceSize) != moder::dx7::kVoiceSize)
                return true;
        const int chips = in.readInt();
        if (chips != 0 && chips != count)
            return true;
        r.chips.resize(static_cast<size_t>(chips));
        for (auto& c : r.chips)
            if (in.read(c.data(), moder::fmimport::kPackedSize) != moder::fmimport::kPackedSize)
                return true;
        files.push_back(std::move(r));
    }
    const juce::ScopedLock sl(lock_);
    files_ = std::move(files);
    return true;
}

bool DxLibrary::saveCache() {
    juce::File dir;
    std::vector<FileRecord> files;
    {
        const juce::ScopedLock sl(lock_);
        dir = scanFolder_;
        files = files_;
    }
    const auto target = cacheFile();
    target.getParentDirectory().createDirectory();
    juce::TemporaryFile temp(target);
    {
        juce::FileOutputStream out(temp.getFile());
        if (!out.openedOk())
            return true;
        out.writeInt(kCacheMagic);
        out.writeInt(kCacheVersion);
        out.writeString(dir.getFullPathName());
        out.writeInt(static_cast<int>(files.size()));
        for (size_t i = 0; i < files.size(); ++i) {
            if ((i & 63) == 0 && threadShouldExit())
                return false; // (the temporary file is dropped; the old cache stays)
            const auto& r = files[i];
            out.writeString(r.path);
            out.writeInt64(r.modified);
            out.writeInt64(r.size);
            out.writeInt(static_cast<int>(r.voices.size()));
            for (const auto& v : r.voices)
                out.write(v.data(), moder::dx7::kVoiceSize);
            out.writeInt(static_cast<int>(r.chips.size()));
            for (const auto& c : r.chips)
                out.write(c.data(), moder::fmimport::kPackedSize);
        }
        out.flush();
        if (out.getStatus().failed())
            return true;
    }
    temp.overwriteTargetFileWithTemporary();
    return true;
}

bool DxLibrary::publish() {
    std::vector<FileRecord> files;
    {
        const juce::ScopedLock sl(lock_);
        files = files_;
    }
    auto list = std::make_shared<VoiceList>();
    std::unordered_map<std::uint64_t, size_t> seen;
    int duplicates = 0, withVoices = 0;
    for (size_t f = 0; f < files.size(); ++f) {
        if ((f & 63) == 0 && threadShouldExit())
            return false; // (keeps the previous list)
        const auto& r = files[f];
        if (r.voices.empty())
            continue;
        ++withVoices;
        const auto rel = r.path.replaceCharacter('\\', '/');
        const auto bank = rel.fromLastOccurrenceOf("/", false, false).upToLastOccurrenceOf(".", false, false);
        const auto folder = rel.containsChar('/') ? rel.upToLastOccurrenceOf("/", false, false) : juce::String();
        const auto folderWords = folder.replaceCharacter('/', ' ').replaceCharacter('_', ' ');
        for (size_t i = 0; i < r.voices.size(); ++i) {
            const auto& d = r.voices[i];
            moder::fmimport::ChipPatch chip;
            const bool isChip = i < r.chips.size() && moder::fmimport::unpack(r.chips[i], chip);
            auto h = moder::dx7::voiceHash(d);
            if (isChip) // (the chip data decides: patches can share a classic approximation)
                for (auto b : r.chips[i]) {
                    h ^= b;
                    h *= 0x100000001b3ULL;
                }
            if (auto it = seen.find(h); it != seen.end()) {
                ++(*list)[it->second].copies;
                ++duplicates;
                continue;
            }
            Voice v;
            v.data = d;
            v.hash = h;
            v.isChip = isChip;
            if (isChip)
                v.chip = chip;
            v.name = juce::String(moder::dx7::voiceName(d));
            if (v.name.isEmpty())
                v.name = "(unnamed)";
            v.bank = bank;
            v.folder = folder;
            v.path = r.path;
            v.index = static_cast<int>(i);
            v.category = guessCategory(v.name, bank.replaceCharacter('_', ' '), folderWords);
            v.searchText = (v.name + " " + bank + " " + folder + " " + categoryName(v.category)).toLowerCase();
            seen.emplace(h, list->size());
            list->push_back(std::move(v));
        }
    }
    numFiles_ = withVoices;
    numDuplicates_ = duplicates;
    const juce::ScopedLock sl(lock_);
    voices_ = std::move(list);
    return true;
}

void DxLibrary::run() {
    scanning_ = true;
    progress_ = 0.0f;
    const auto stopped = [this] { scanning_ = false; }; // asked to exit (a new scan replaces this one)
    if (!cacheLoaded_) {
        if (!loadCache() || !publish())
            return stopped();
        triggerAsyncUpdate();
    }
    juce::File dir;
    std::unordered_map<juce::String, const FileRecord*> old;
    std::vector<FileRecord> previous;
    {
        const juce::ScopedLock sl(lock_);
        dir = scanFolder_;
        previous = files_;
    }
    for (const auto& r : previous)
        old.emplace(r.path, &r);
    const bool force = forceAll_.exchange(false);

    std::vector<FileRecord> files;
    if (dir.isDirectory()) {
        juce::Array<juce::File> found;
        for (const auto& entry : juce::RangedDirectoryIterator(dir, true, "*.syx;*.dx7;*.opm;*.tfi;*.vgi;*.sbi;*.y12;*.dmp;*.op2;*.vgm;*.vgz;"
                                                                     "*.SYX;*.DX7;*.OPM;*.TFI;*.VGI;*.SBI;*.Y12;*.DMP;*.OP2;*.VGM;*.VGZ",
                                                               juce::File::findFiles, juce::File::FollowSymlinks::noCycles)) {
            if ((found.size() & 255) == 0 && threadShouldExit())
                return stopped();
            found.add(entry.getFile());
        }
        found.sort();
        for (int i = 0; i < found.size(); ++i) {
            if (threadShouldExit())
                return stopped();
            progress_ = static_cast<float>(i) / static_cast<float>(std::max(1, found.size()));
            const auto& f = found.getReference(i);
            FileRecord r;
            r.path = f.getRelativePathFrom(dir);
            r.modified = f.getLastModificationTime().toMilliseconds();
            r.size = f.getSize();
            if (auto it = old.find(r.path); !force && it != old.end() && it->second->modified == r.modified && it->second->size == r.size) {
                files.push_back(*it->second);
                continue;
            }
            readFile(f, r.voices, &r.chips);
            files.push_back(std::move(r));
            if (i % 64 == 63) { // show progress: publish what is known so far
                {
                    const juce::ScopedLock sl(lock_);
                    auto partial = files;
                    for (int j = i + 1; j < found.size(); ++j)
                        if (auto it = old.find(found.getReference(j).getRelativePathFrom(dir)); it != old.end())
                            partial.push_back(*it->second);
                    files_ = std::move(partial);
                }
                if (!publish())
                    return stopped();
                triggerAsyncUpdate();
            }
        }
    }
    {
        const juce::ScopedLock sl(lock_);
        files_ = std::move(files);
    }
    if (!publish() || !saveCache())
        return stopped();
    progress_ = 1.0f;
    scanning_ = false;
    triggerAsyncUpdate();
}

void DxLibrary::handleAsyncUpdate() { sendChangeMessage(); }
