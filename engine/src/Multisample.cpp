#include "moder/Multisample.h"

#include "moder/WavFile.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>

namespace moder {

namespace {

bool fail(std::string* error, const std::string& msg) {
    if (error != nullptr)
        *error = msg;
    return false;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

// Text with comments blanked out (kept as spaces / newlines, so line numbers stay right).
std::string stripComments(std::string_view text) {
    std::string out(text);
    for (size_t i = 0; i + 1 < out.size(); ++i) {
        if (out[i] == '/' && out[i + 1] == '/') {
            while (i < out.size() && out[i] != '\n')
                out[i++] = ' ';
        } else if (out[i] == '/' && out[i + 1] == '*') {
            while (i < out.size() && !(out[i] == '*' && i + 1 < out.size() && out[i + 1] == '/')) {
                if (out[i] != '\n')
                    out[i] = ' ';
                ++i;
            }
            if (i + 1 < out.size()) {
                out[i] = out[i + 1] = ' ';
                ++i;
            }
        }
    }
    return out;
}

bool isOpcodeChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// The opcodes in one stretch of text: "name=value" pairs, a value running up to the next "name=" (so sample
// paths may contain spaces).
void readOpcodes(std::string_view text, std::map<std::string, std::string>& into) {
    struct Hit {
        size_t nameStart, valueStart;
    };
    std::vector<Hit> hits;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '=' || i == 0 || !isOpcodeChar(text[i - 1]))
            continue;
        size_t b = i;
        while (b > 0 && isOpcodeChar(text[b - 1]))
            --b;
        if (b > 0 && !std::isspace(static_cast<unsigned char>(text[b - 1])))
            continue; // inside a value (e.g. a path containing '=')
        hits.push_back({b, i + 1});
    }
    for (size_t h = 0; h < hits.size(); ++h) {
        const size_t valueEnd = h + 1 < hits.size() ? hits[h + 1].nameStart : text.size();
        const auto name = std::string(text.substr(hits[h].nameStart, hits[h].valueStart - 1 - hits[h].nameStart));
        into[name] = std::string(trim(text.substr(hits[h].valueStart, valueEnd - hits[h].valueStart)));
    }
}

bool parseInt(const std::map<std::string, std::string>& op, const char* name, int& out) {
    const auto it = op.find(name);
    if (it == op.end())
        return false;
    try {
        out = static_cast<int>(std::lround(std::stod(it->second)));
        return true;
    } catch (...) {
        return false;
    }
}
bool parseFloat(const std::map<std::string, std::string>& op, const char* name, float& out) {
    const auto it = op.find(name);
    if (it == op.end())
        return false;
    try {
        out = std::stof(it->second);
        return true;
    } catch (...) {
        return false;
    }
}
bool parseKey(const std::map<std::string, std::string>& op, const char* name, int& out) {
    const auto it = op.find(name);
    if (it == op.end())
        return false;
    const int k = parseSfzNote(it->second);
    if (k < 0)
        return false;
    out = k;
    return true;
}

const std::set<std::string>& supportedOpcodes() {
    static const std::set<std::string> s{"sample", "lokey", "hikey", "key", "lovel", "hivel", "pitch_keycenter",
                                         "pitch_keytrack", "tune", "transpose", "volume", "pan", "amp_veltrack", "offset",
                                         "end", "loop_mode", "loopmode", "loop_start", "loopstart", "loop_end", "loopend",
                                         "loop_crossfade", "default_path"};
    return s;
}

} // namespace

int parseSfzNote(std::string_view value) {
    value = trim(value);
    if (value.empty())
        return -1;
    if (std::isdigit(static_cast<unsigned char>(value[0])) || value[0] == '-') {
        try {
            const int k = std::stoi(std::string(value));
            return k >= 0 && k <= 127 ? k : -1;
        } catch (...) {
            return -1;
        }
    }
    static constexpr std::array<int, 7> kSteps{9, 11, 0, 2, 4, 5, 7}; // a b c d e f g
    const char letter = static_cast<char>(std::tolower(static_cast<unsigned char>(value[0])));
    if (letter < 'a' || letter > 'g')
        return -1;
    int semis = kSteps[static_cast<size_t>(letter - 'a')];
    size_t i = 1;
    if (i < value.size() && value[i] == '#') {
        ++semis;
        ++i;
    } else if (i < value.size() && value[i] == 'b' && i + 1 < value.size() && (std::isdigit(static_cast<unsigned char>(value[i + 1])) || value[i + 1] == '-')) {
        --semis;
        ++i;
    }
    try {
        const int octave = std::stoi(std::string(value.substr(i)));
        const int k = (octave + 1) * 12 + semis;
        return k >= 0 && k <= 127 ? k : -1;
    } catch (...) {
        return -1;
    }
}

std::optional<SfzFile> parseSfz(std::string_view text, std::string* error) {
    const std::string clean = stripComments(text);
    SfzFile file;
    // Inheritance levels: control, global, master, group, then the region itself
    std::map<std::string, std::string> control, global, master, group;
    std::set<std::string> ignored;
    enum class Level { None, Control, Global, Master, Group, Region, Other } level = Level::None;
    std::map<std::string, std::string> current;

    auto flush = [&] {
        for (const auto& [k, v] : current)
            if (!supportedOpcodes().contains(k))
                ignored.insert(k);
        switch (level) {
        case Level::Control: control = current; break;
        case Level::Global: global = current; break;
        case Level::Master: master = current; break;
        case Level::Group: group = current; break;
        case Level::Region: {
            SfzRegion r;
            for (const auto* m : {&global, &master, &group, &current})
                for (const auto& [k, v] : *m)
                    r.opcodes[k] = v;
            file.regions.push_back(std::move(r));
            break;
        }
        default: break;
        }
        current.clear();
    };

    size_t pos = 0;
    auto lineAt = [&](size_t p) { return 1 + static_cast<int>(std::count(clean.begin(), clean.begin() + static_cast<long>(p), '\n')); };
    while (pos < clean.size()) {
        const size_t open = clean.find('<', pos);
        const size_t chunkEnd = open == std::string::npos ? clean.size() : open;
        std::string_view chunk(clean.data() + pos, chunkEnd - pos);
        // Preprocessor lines (#define, #include) aren't supported: drop them
        std::string kept;
        {
            std::istringstream lines{std::string(chunk)};
            std::string l;
            while (std::getline(lines, l)) {
                if (!trim(l).empty() && trim(l).front() == '#')
                    ignored.insert(std::string(trim(l).substr(0, trim(l).find(' '))));
                else
                    kept += l + '\n';
            }
        }
        readOpcodes(kept, current);
        if (open == std::string::npos)
            break;
        const size_t close = clean.find('>', open);
        if (close == std::string::npos) {
            fail(error, "line " + std::to_string(lineAt(open)) + ": header is not closed");
            return std::nullopt;
        }
        flush();
        const std::string header(trim(std::string_view(clean.data() + open + 1, close - open - 1)));
        if (header == "control") {
            level = Level::Control;
        } else if (header == "global") {
            level = Level::Global;
            master.clear();
            group.clear();
        } else if (header == "master") {
            level = Level::Master;
            group.clear();
        } else if (header == "group") {
            level = Level::Group;
        } else if (header == "region") {
            level = Level::Region;
        } else {
            level = Level::Other; // <curve>, <effect>, <midi>, <sample>: skipped
            ignored.insert("<" + header + ">");
        }
        pos = close + 1;
    }
    flush();

    if (const auto it = control.find("default_path"); it != control.end()) {
        file.defaultPath = it->second;
        std::replace(file.defaultPath.begin(), file.defaultPath.end(), '\\', '/');
    }
    for (auto& r : file.regions) {
        const auto it = r.opcodes.find("sample");
        if (it == r.opcodes.end() || it->second.empty()) {
            fail(error, "a region has no sample");
            return std::nullopt;
        }
        std::replace(it->second.begin(), it->second.end(), '\\', '/');
    }
    for (const auto& name : ignored)
        file.warnings.push_back("ignored: " + name);
    return file;
}

bool buildRegions(const SfzFile& file, Multisample& ms, const std::function<int(const std::string&)>& sampleIndex,
                  std::string* error) {
    ms.regions.clear();
    for (const auto& def : file.regions) {
        const auto& op = def.opcodes;
        SampleRegion r;
        const int index = sampleIndex(file.defaultPath + op.at("sample"));
        if (index < 0 || static_cast<size_t>(index) >= ms.samples.size())
            return fail(error, "missing sample: " + op.at("sample"));
        r.sample = index;
        const auto& buf = ms.samples[static_cast<size_t>(index)];
        const int last = std::max(0, buf.frames() - 1);

        int key = -1;
        if (parseKey(op, "key", key)) {
            r.loKey = r.hiKey = r.keyCenter = key;
        }
        parseKey(op, "lokey", r.loKey);
        parseKey(op, "hikey", r.hiKey);
        parseKey(op, "pitch_keycenter", r.keyCenter);
        parseInt(op, "lovel", r.loVel);
        parseInt(op, "hivel", r.hiVel);
        r.loVel = std::clamp(r.loVel, 1, 127);
        r.hiVel = std::clamp(r.hiVel, 1, 127);
        float f = 0.0f;
        if (parseFloat(op, "pitch_keytrack", f))
            r.keyTrack = f / 100.0f;
        if (parseFloat(op, "tune", f))
            r.tuneCents += f;
        if (parseFloat(op, "transpose", f))
            r.tuneCents += 100.0f * f;
        if (parseFloat(op, "volume", f))
            r.gain = std::pow(10.0f, f / 20.0f);
        if (parseFloat(op, "pan", f))
            r.pan = std::clamp(f / 100.0f, -1.0f, 1.0f);
        if (parseFloat(op, "amp_veltrack", f))
            r.velTrack = std::clamp(f / 100.0f, 0.0f, 1.0f);

        parseInt(op, "offset", r.start);
        r.end = last;
        parseInt(op, "end", r.end);
        r.start = std::clamp(r.start, 0, last);
        r.end = std::clamp(r.end, r.start, last);

        bool hasLoopStart = parseInt(op, "loop_start", r.loopStart) || parseInt(op, "loopstart", r.loopStart);
        r.loopEnd = r.end;
        const bool hasLoopEnd = parseInt(op, "loop_end", r.loopEnd) || parseInt(op, "loopend", r.loopEnd);
        r.loopStart = std::clamp(r.loopStart, r.start, r.end);
        r.loopEnd = std::clamp(r.loopEnd, r.loopStart, r.end);
        std::string mode;
        if (auto it = op.find("loop_mode"); it != op.end())
            mode = it->second;
        else if (auto it2 = op.find("loopmode"); it2 != op.end())
            mode = it2->second;
        if (mode == "loop_continuous")
            r.loop = SampleLoop::Continuous;
        else if (mode == "loop_sustain")
            r.loop = SampleLoop::Sustain;
        else if (mode == "one_shot")
            r.loop = SampleLoop::OneShot;
        else if (mode.empty() && (hasLoopStart || hasLoopEnd))
            r.loop = SampleLoop::Continuous; // loop points without a mode: loop
        else
            r.loop = SampleLoop::None;
        if (r.loops() && r.loopEnd <= r.loopStart)
            r.loop = SampleLoop::None; // a loop of one frame can't play
        if (parseFloat(op, "loop_crossfade", f) && f > 0.0f && r.loops()) // needs audio before the loop to fade from
            r.crossfade = std::clamp(static_cast<int>(std::lround(f * buf.sampleRate)), 0,
                                     std::min(r.loopStart - r.start, r.loopEnd - r.loopStart + 1));
        ms.regions.push_back(r);
    }

    // Layers: the most regions any key and velocity plays. Velocity zones: on the key with the most, the velocity
    // ranges over which the same regions sound.
    ms.layers = 0;
    ms.velocityZones = 0;
    for (int key = 0; key < 128; ++key) {
        int zones = 0;
        std::vector<size_t> previous;
        for (int vel = 1; vel <= 127; ++vel) {
            std::vector<size_t> sounding;
            for (size_t i = 0; i < ms.regions.size(); ++i)
                if (ms.regions[i].matches(key, vel))
                    sounding.push_back(i);
            ms.layers = std::max(ms.layers, static_cast<int>(sounding.size()));
            if (!sounding.empty() && (zones == 0 || sounding != previous))
                ++zones;
            previous = std::move(sounding);
        }
        ms.velocityZones = std::max(ms.velocityZones, zones);
    }
    ms.warnings = file.warnings;
    return true;
}

SampleDecoder readWavDecoder() {
    return [](const std::filesystem::path& path, SampleBuffer& out, std::string& error) {
        auto wav = readWav(path, &error);
        if (!wav)
            return false;
        out.left = std::move(wav->samples);
        out.right.clear();
        out.sampleRate = wav->sampleRate;
        return true;
    };
}

std::shared_ptr<const Multisample> loadMultisample(const std::filesystem::path& sfz, const SampleDecoder& decode,
                                                   std::string* error) {
    std::ifstream in(sfz, std::ios::binary);
    if (!in) {
        fail(error, sfz.filename().string() + ": cannot open file");
        return nullptr;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string parseError;
    auto file = parseSfz(text, &parseError);
    if (!file) {
        fail(error, sfz.filename().string() + ": " + parseError);
        return nullptr;
    }
    if (file->regions.empty()) {
        fail(error, sfz.filename().string() + ": no regions");
        return nullptr;
    }

    auto ms = std::make_shared<Multisample>();
    ms->name = sfz.stem().string();
    std::map<std::string, int> loaded;
    std::string sampleError;
    const auto dir = sfz.parent_path();
    auto indexOf = [&](const std::string& rel) {
        if (auto it = loaded.find(rel); it != loaded.end())
            return it->second;
        SampleBuffer buf;
        const auto path = (dir / std::filesystem::path(rel)).lexically_normal();
        std::string e;
        if (!decode(path, buf, e) || buf.left.empty() || buf.sampleRate <= 0.0) {
            sampleError = rel + ": " + (e.empty() ? "empty or unreadable" : e);
            return -1;
        }
        buf.name = path.filename().string();
        ms->samples.push_back(std::move(buf));
        const int idx = static_cast<int>(ms->samples.size() - 1);
        loaded[rel] = idx;
        return idx;
    };
    std::string buildError;
    if (!buildRegions(*file, *ms, indexOf, &buildError)) {
        fail(error, sfz.filename().string() + ": " + (sampleError.empty() ? buildError : sampleError));
        return nullptr;
    }
    return ms;
}

} // namespace moder
