#include "moder/Granular.h"

#include <algorithm>
#include <cmath>

namespace moder {

namespace {
constexpr int kSub = 64;           // render sub-chunk (grain births split it further)
constexpr int kWindowSize = 1024;  // window lookup resolution
constexpr double kMinGrainSeconds = 0.001;
constexpr double kEdgeSeconds = 0.004;    // grains fade out this close to a zone's start / end (they'd be cut there)
constexpr double kRampSeconds = 0.0004;   // every grain opens and closes over at least this (short Rect / Perc grains)
constexpr double kRetriggerSeconds = 0.006; // a retriggered note's sounding grains fade out over this

// The symmetric shapes as tables over their (skew-warped) phase; Perc and Swell are asymmetric in themselves
struct WindowTables {
    std::array<std::array<float, kWindowSize + 1>, static_cast<size_t>(GrainWindow::Count)> t{};
    WindowTables() {
        for (int w = 0; w < static_cast<int>(GrainWindow::Count); ++w)
            for (int i = 0; i <= kWindowSize; ++i) {
                const double x = static_cast<double>(i) / kWindowSize;
                double v = 0.0;
                switch (static_cast<GrainWindow>(w)) {
                case GrainWindow::Hann: v = 0.5 - 0.5 * std::cos(2.0 * 3.141592653589793 * x); break;
                case GrainWindow::Gauss: {
                    const double d = (x - 0.5) / 0.17;
                    v = std::exp(-0.5 * d * d);
                    // (pulled to 0 at the ends so grains don't click)
                    v = std::max(0.0, (v - std::exp(-0.5 * 8.65)) / (1.0 - std::exp(-0.5 * 8.65)));
                    break;
                }
                case GrainWindow::Triangle: v = 1.0 - std::abs(2.0 * x - 1.0); break;
                case GrainWindow::Tukey: { // half flat, cosine flanks
                    const double e = 0.25;
                    v = x < e ? 0.5 - 0.5 * std::cos(3.141592653589793 * x / e)
                      : x > 1.0 - e ? 0.5 - 0.5 * std::cos(3.141592653589793 * (1.0 - x) / e) : 1.0;
                    break;
                }
                case GrainWindow::Perc: { // fast attack, exponential decay
                    const double a = 0.03;
                    v = x < a ? std::sin(0.5 * 3.141592653589793 * x / a) : std::exp(-5.0 * (x - a) / (1.0 - a));
                    v *= std::min(1.0, (1.0 - x) / 0.05); // (to 0 at the end)
                    break;
                }
                case GrainWindow::Swell: { // the mirror of Perc
                    const double y = 1.0 - x, a = 0.03;
                    v = y < a ? std::sin(0.5 * 3.141592653589793 * y / a) : std::exp(-5.0 * (y - a) / (1.0 - a));
                    v *= std::min(1.0, x / 0.05);
                    break;
                }
                case GrainWindow::Rect: { // flat with 2 % ramps (declicks)
                    const double e = 0.02;
                    v = std::min({1.0, x / e, (1.0 - x) / e});
                    break;
                }
                case GrainWindow::Count: break;
                }
                t[static_cast<size_t>(w)][static_cast<size_t>(i)] = static_cast<float>(std::clamp(v, 0.0, 1.0));
            }
    }
};
const WindowTables& windows() {
    static const WindowTables tables; // (built at the first call; Granular.cpp calls it at load, see below)
    return tables;
}
[[maybe_unused]] const WindowTables& kWarmWindows = windows(); // build before any audio thread needs them

// The skew moves the peak: phase x maps so that x = p lands on the table's middle
inline float skewPhase(float skew, float x) noexcept {
    const float p = 0.5f + 0.45f * std::clamp(skew, -1.0f, 1.0f);
    return x < p ? 0.5f * x / p : 0.5f + 0.5f * (x - p) / (1.0f - p);
}

inline float hermite(const float* d, int lo, int hi, double pos) noexcept {
    const int i0 = static_cast<int>(std::floor(pos));
    const float t = static_cast<float>(pos - static_cast<double>(i0));
    auto at = [&](int i) { return d[std::clamp(i, lo, hi)]; };
    const float xm = at(i0 - 1), x0 = at(i0), x1 = at(i0 + 1), x2 = at(i0 + 2);
    const float c1 = 0.5f * (x1 - xm);
    const float c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}

// 4^(2m - 1): a macro at 0.5 leaves the value as set, 0 divides it by 4, 1 multiplies it by 4
inline double macroScale(float m) noexcept { return std::pow(4.0, 2.0 * static_cast<double>(std::clamp(m, 0.0f, 1.0f)) - 1.0); }
} // namespace

float grainWindow(GrainWindow w, float skew, float x) noexcept {
    if (!(x > 0.0f && x < 1.0f))
        return 0.0f;
    const int wi = std::clamp(static_cast<int>(w), 0, static_cast<int>(GrainWindow::Count) - 1);
    const bool asym = w == GrainWindow::Perc || w == GrainWindow::Swell;
    const float u = asym ? x : skewPhase(skew, x);
    const float f = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(kWindowSize);
    const int i = std::min(static_cast<int>(f), kWindowSize - 1);
    const auto& t = windows().t[static_cast<size_t>(wi)];
    return t[static_cast<size_t>(i)] + (t[static_cast<size_t>(i + 1)] - t[static_cast<size_t>(i)]) * (f - static_cast<float>(i));
}

float quantiseGrainPitch(GrainQuant q, float s) noexcept {
    auto snap = [s](const int* steps, int count) { // steps within an octave, ascending from 0
        const float oct = std::floor(s / 12.0f);
        const float in = s - oct * 12.0f;
        float best = 0.0f, dist = 1.0e9f;
        for (int k = 0; k <= count; ++k) {
            const float v = k < count ? static_cast<float>(steps[k]) : 12.0f;
            if (std::abs(in - v) < dist) {
                dist = std::abs(in - v);
                best = v;
            }
        }
        return oct * 12.0f + best;
    };
    switch (q) {
    case GrainQuant::Semitones: return std::round(s);
    case GrainQuant::Octaves: return std::round(s / 12.0f) * 12.0f;
    case GrainQuant::Fifths: { static const int st[] = {0, 7}; return snap(st, 2); }
    case GrainQuant::Major: { static const int st[] = {0, 2, 4, 5, 7, 9, 11}; return snap(st, 7); }
    case GrainQuant::Minor: { static const int st[] = {0, 2, 3, 5, 7, 8, 10}; return snap(st, 7); }
    case GrainQuant::Off:
    case GrainQuant::Count: break;
    }
    return s;
}

double GranularSettings::sizeSeconds() const noexcept {
    const double s = sizeSync ? static_cast<double>(sizeSixteenths) * 15.0 / std::max(bpm, 1.0) : static_cast<double>(sizeMs) * 0.001;
    return std::max(s, kMinGrainSeconds);
}

int GranularSource::pick(int key, int velocity) const noexcept {
    if (ms == nullptr || ms->regions.empty())
        return -1;
    const auto& rs = ms->regions;
    for (size_t r = 0; r < rs.size(); ++r)
        if (rs[r].sample >= 0 && rs[r].matches(key, velocity))
            return static_cast<int>(r);
    int best = -1, dist = 1 << 30;
    for (size_t r = 0; r < rs.size(); ++r)
        if (rs[r].sample >= 0 && std::abs(rs[r].keyCenter - key) < dist) {
            dist = std::abs(rs[r].keyCenter - key);
            best = static_cast<int>(r);
        }
    return best;
}

double GranularSource::seconds(int r) const noexcept {
    if (ms == nullptr || r < 0 || static_cast<size_t>(r) >= ms->regions.size())
        return 0.0;
    const auto& reg = ms->regions[static_cast<size_t>(r)];
    if (reg.sample < 0 || static_cast<size_t>(reg.sample) >= ms->samples.size() || ms->samples[static_cast<size_t>(reg.sample)] == nullptr)
        return 0.0;
    return static_cast<double>(reg.end - reg.start + 1) / ms->samples[static_cast<size_t>(reg.sample)]->sampleRate;
}

int GranularVoice::activeGrains() const noexcept {
    int n = 0;
    for (const auto& g : grains_)
        n += g.active ? 1 : 0;
    return n;
}

int GranularVoice::grains(GrainView* out, int max) const noexcept {
    if (src_ == nullptr || src_->ms == nullptr || region_ < 0 || static_cast<size_t>(region_) >= src_->ms->regions.size())
        return 0;
    int n = 0;
    for (const auto& g : grains_)
        if (g.active && g.fadeStep <= 0.0f && n < max) {
            const double span = g.cycle > 0.0 ? g.cycle : static_cast<double>(std::max(1, g.hi - g.lo));
            out[n++] = {static_cast<float>(std::clamp((g.pos - g.lo) / span, 0.0, 1.0)), static_cast<float>(g.age / std::max(g.life, 1.0))};
        }
    return n;
}

void GranularVoice::spawn(const GranularSource& src, const GranularSettings& set, const GranularChunk& c, float pos, double sizeSec,
                          float chaos, float spray, double gain) noexcept {
    int slot = -1, sounding = 0;
    for (int k = 0; k < kMaxGrains; ++k) {
        if (grains_[static_cast<size_t>(k)].active)
            ++sounding;
        else if (slot < 0)
            slot = k;
    }
    if (slot < 0 || sounding >= std::clamp(set.maxGrains, 1, kMaxGrains))
        return; // the cloud is full: this grain is skipped
    const auto& r = src.ms->regions[static_cast<size_t>(region_)];
    const auto& buf = *src.ms->samples[static_cast<size_t>(r.sample)];
    auto& g = grains_[static_cast<size_t>(slot)];
    g = Grain{};
    g.active = true;

    const float sizeR = std::clamp(set.sizeRand * chaos, 0.0f, 1.0f);
    const double life = sizeSec * (1.0 + 0.75 * static_cast<double>(sizeR * bipolar()));
    g.life = std::max(life, kMinGrainSeconds) * c.sampleRate;

    g.buf = &buf;
    g.lo = r.start;
    g.hi = r.end;
    const double span = static_cast<double>(r.end - r.start);
    if (set.scan == GrainScan::Loop && set.seamFade > 0.0f && span > 64.0) {
        // Circular: the last `seam` frames crossfade into the first, so the sample is one seamless loop of `cycle`
        g.seam = static_cast<double>(std::clamp(set.seamFade, 0.0f, 0.5f)) * span;
        g.cycle = span - g.seam;
    }
    float p = pos + spray * bipolar();
    if (set.scan == GrainScan::Loop || set.scan == GrainScan::PingPong)
        p -= std::floor(p); // wraps around the sample's end
    p = std::clamp(p, 0.0f, 1.0f);
    g.pos = static_cast<double>(r.start) + static_cast<double>(p) * (g.cycle > 0.0 ? g.cycle : span);

    g.semis = quantiseGrainPitch(set.quant, std::clamp(set.pitchRand * chaos, 0.0f, 48.0f) * bipolar());
    if (nextRandom() < static_cast<double>(std::clamp(set.reverse, 0.0f, 1.0f))) {
        // A reversed grain plays the same stretch backwards: it starts where a forward one would end
        g.dir = -1.0f;
        g.pos += g.life * buf.sampleRate / c.sampleRate;
        if (g.cycle > 0.0)
            g.pos = g.lo + std::fmod(g.pos - g.lo, g.cycle);
        else
            g.pos = std::min(g.pos, static_cast<double>(r.end));
    }
    const int voices = std::clamp(c.voices, 1, kMaxUnison);
    g.voice = static_cast<int>(spawned_++ % static_cast<unsigned>(voices));
    float vgL = 1.0f, vgR = 1.0f;
    if (c.layout != nullptr) {
        // One unison voice per grain: its gains are normalised for all voices at once, so one is louder alone
        const float boost = std::sqrt(static_cast<float>(voices));
        vgL = c.layout[g.voice].gainL * boost;
        vgR = c.layout[g.voice].gainR * boost;
    }
    const float pan = std::clamp(std::clamp(set.panRand * chaos, 0.0f, 1.0f) * bipolar(), -1.0f, 1.0f);
    const float level = 1.0f - std::clamp(set.levelRand * chaos, 0.0f, 1.0f) * static_cast<float>(nextRandom());
    const float vel = static_cast<float>(std::clamp(static_cast<int>(std::lround(c.velocity * 127.0f)), 1, 127)) / 127.0f;
    const float rg = r.gain * (1.0f - r.velTrack + r.velTrack * vel * vel) * static_cast<float>(gain) * level;
    g.gainL = rg * vgL * std::sqrt(1.0f - pan) * std::sqrt(1.0f - r.pan);
    g.gainR = rg * vgR * std::sqrt(1.0f + pan) * std::sqrt(1.0f + r.pan);
}

void GranularVoice::render(const GranularSource& src, const GranularSettings& set, const GranularChunk& c, float* left, float* right,
                           float* mono, int n) noexcept {
    if (src.ms == nullptr || src.ms->regions.empty())
        return;
    const int key = std::clamp(static_cast<int>(std::lround(c.playedNote)), 0, 127);
    const int vel = std::clamp(static_cast<int>(std::lround(c.velocity * 127.0f)), 1, 127);
    if (&src != src_) {
        // A new source (another file, or the same one reloaded): grains of the old one stop, the zone is picked again
        src_ = &src;
        for (auto& g : grains_)
            g.active = false;
        region_ = src.pick(key, vel);
    }
    if (start_) {
        start_ = false;
        rng_ ^= (++seedCounter_) * 0x2545F4914F6CDD1DULL + reinterpret_cast<std::uintptr_t>(this);
        if (rng_ == 0)
            rng_ = 0x9E3779B97F4A7C15ULL;
        // The previous note's grains (a retrigger, or a stolen voice) fade out quickly instead of stopping dead
        for (auto& g : grains_)
            if (g.active && g.fadeStep <= 0.0f)
                g.fadeStep = static_cast<float>(1.0 / (kRetriggerSeconds * c.sampleRate));
        region_ = src.pick(key, vel);
        pingDir_ = 1;
        const float loop = set.scan == GrainScan::Once ? 1.0f : std::clamp(set.loopLength, 0.01f, 1.0f);
        travel_ = set.scan == GrainScan::Freeze ? 0.0 : static_cast<double>(std::clamp(set.startRand, 0.0f, 1.0f)) * nextRandom() * loop;
        toNext_ = 0.0; // the first grain at once
        normGain_ = -1.0;
    }
    if (region_ < 0 || static_cast<size_t>(region_) >= src.ms->regions.size())
        return;
    const auto& r = src.ms->regions[static_cast<size_t>(region_)];
    if (r.sample < 0 || static_cast<size_t>(r.sample) >= src.ms->samples.size() || src.ms->samples[static_cast<size_t>(r.sample)] == nullptr)
        return;
    const double regionSec = std::max(src.seconds(region_), 1.0e-3);

    // Macros: M1 Size, M2 Density, M3 Spray, M4 Chaos (randomness)
    const double sizeSec = set.sizeSeconds() * macroScale(c.macros[0]);
    const double densityMul = macroScale(c.macros[1]);
    const float spray = std::clamp(set.spray + (2.0f * std::clamp(c.macros[2], 0.0f, 1.0f) - 1.0f) * 0.25f, 0.0f, 1.0f);
    const float chaos = 2.0f * std::clamp(c.macros[3], 0.0f, 1.0f);

    // How often grains are born
    const double playedHz = 440.0 * std::exp2((c.playedNote - 69.0) / 12.0);
    double interval = 0.0;
    switch (set.emit) {
    case GrainEmit::Sync: {
        // (the macro moves the grid in powers of two, so it stays on the beat)
        const double div = static_cast<double>(std::max(set.rateSixteenths, 0.0625f)) * 15.0 / std::max(set.bpm, 1.0);
        interval = div / std::exp2(std::round(std::log2(densityMul)));
        break;
    }
    case GrainEmit::Pitch: interval = 1.0 / std::clamp(playedHz, 1.0, 5000.0); break;
    case GrainEmit::Density:
    case GrainEmit::Count: interval = sizeSec / std::max(static_cast<double>(set.density) * densityMul, 0.01); break;
    }
    interval = std::max(interval, 1.0 / 4000.0);
    // Overlap normalisation: many overlapping grains of unrelated phase add up in power
    const double overlap = sizeSec / interval;
    const double targetGain = 1.0 / std::sqrt(std::max(1.0, overlap * 0.6));
    if (normGain_ < 0.0)
        normGain_ = targetGain;

    // The grains' content pitch: the note against the root (key tracked) plus Pitch
    const double root = src.single ? static_cast<double>(set.root) : static_cast<double>(r.keyCenter);
    const double baseSemis = (c.playedNote - root) * static_cast<double>(std::clamp(set.keyTrack, 0.0f, 1.0f)) * static_cast<double>(r.keyTrack)
                             + static_cast<double>(r.tuneCents) / 100.0 + static_cast<double>(set.pitch);
    const int voices = std::clamp(c.voices, 1, kMaxUnison);

    // The scan head
    const float loop = std::clamp(set.loopLength, 0.01f, 1.0f);
    const double headStep = static_cast<double>(set.speed) / regionSec / c.sampleRate; // per sample
    headSpeed_ = set.scan == GrainScan::Freeze ? 0.0 : static_cast<double>(set.speed) / regionSec;
    auto headAt = [&](float position) {
        double h = static_cast<double>(position) + travel_;
        if (set.scan == GrainScan::Loop)
            h -= std::floor(h);
        return static_cast<float>(std::clamp(h, 0.0, 1.0));
    };
    auto advance = [&](int samples) {
        const double d = headStep * samples;
        switch (set.scan) {
        case GrainScan::Loop:
            travel_ += d;
            travel_ -= std::floor(travel_ / loop) * loop;
            break;
        case GrainScan::PingPong:
            travel_ += d * pingDir_;
            if (travel_ > loop) {
                travel_ = 2.0 * loop - travel_;
                pingDir_ = -pingDir_;
            }
            if (travel_ < 0.0) {
                travel_ = -travel_;
                pingDir_ = -pingDir_;
            }
            travel_ = std::clamp(travel_, 0.0, static_cast<double>(loop));
            break;
        case GrainScan::Once: travel_ = std::clamp(travel_ + d, -1.0, 1.0); break;
        case GrainScan::Freeze:
        case GrainScan::Count: travel_ = 0.0; break;
        }
    };

    std::array<float, kSub> slotL{}, slotR{};
    const float invN = 1.0f / static_cast<float>(std::max(n, 1));
    int done = 0;
    while (done < n) {
        const int sub = std::min(n - done, kSub);
        for (int i = 0; i < sub; ++i) {
            const float t = static_cast<float>(done + i) * invN;
            const float gain = c.levelStart + (c.levelEnd - c.levelStart) * t;
            const float pan = std::clamp(c.panStart + (c.panEnd - c.panStart) * t, -1.0f, 1.0f);
            slotL[static_cast<size_t>(i)] = gain * std::sqrt(1.0f - pan);
            slotR[static_cast<size_t>(i)] = gain * std::sqrt(1.0f + pan);
        }
        int i = 0;
        while (i < sub) {
            // Up to the next grain birth (or the end of the sub-chunk)
            int seg = sub - i;
            if (toNext_ < static_cast<double>(seg))
                seg = std::max(0, static_cast<int>(std::ceil(toNext_)));
            if (seg == 0) {
                const float position = c.posStart + (c.posEnd - c.posStart) * static_cast<float>(done + i) * invN;
                normGain_ += (targetGain - normGain_) * 0.2;
                spawn(src, set, c, headAt(position), sizeSec, chaos, spray, normGain_);
                const float jit = std::clamp(set.jitter * chaos, 0.0f, 1.0f);
                toNext_ += std::max(interval * (1.0 + 0.9 * static_cast<double>(jit * bipolar())), 1.0 / 4000.0) * c.sampleRate;
                continue;
            }
            // Render the grains over [i, i + seg)
            for (auto& g : grains_) {
                if (!g.active)
                    continue;
                const UnisonVoice* uv = c.layout != nullptr ? &c.layout[std::min(g.voice, voices - 1)] : nullptr;
                const double uRate = uv != nullptr ? uv->rate : 1.0;
                // Pitch: the note, the grain's random offset and its glide so far (held over the segment, <= kSub samples)
                const double semis = baseSemis + static_cast<double>(g.semis) + static_cast<double>(set.glide) * (g.age / g.life);
                const double step = static_cast<double>(g.dir) * std::exp2(semis / 12.0) * (g.buf->sampleRate / c.sampleRate) * uRate;
                const double invLife = 1.0 / g.life;
                const double ramp = kRampSeconds * c.sampleRate;
                const double edge = std::min(kEdgeSeconds * g.buf->sampleRate, 0.25 * static_cast<double>(g.hi - g.lo));
                const float* gl = g.buf->left.data();
                const float* gr = g.buf->stereo() ? g.buf->right.data() : gl;
                const double lo = g.lo, hi = g.hi, end = g.lo + g.cycle;
                // Reads the zone at `pos`: plain, or across the crossfaded seam of a circular grain
                auto read = [&](const float* d, double pos) {
                    float v = hermite(d, g.lo, g.hi, pos);
                    if (g.cycle > 0.0 && pos - lo < g.seam) {
                        const float x = static_cast<float>((pos - lo) / g.seam) * 1.5707963f;
                        v = v * std::sin(x) + hermite(d, g.lo, g.hi, pos + g.cycle) * std::cos(x);
                    }
                    return v;
                };
                for (int k = 0; k < seg; ++k) {
                    if (g.age >= g.life || (g.cycle <= 0.0 && (g.pos < lo - 1.0 || g.pos > hi + 1.0)) || g.fade <= 0.0f) {
                        g.active = false;
                        break;
                    }
                    float w = grainWindow(set.window, set.skew, static_cast<float>(g.age * invLife));
                    w *= static_cast<float>(std::min({1.0, (g.age + 1.0) / ramp, (g.life - g.age) / ramp}));
                    if (g.cycle <= 0.0) {
                        // Near the zone's ends: fade (a grain running off the sample would stop with a click)
                        const double e = std::clamp(std::min(g.pos - lo, hi - g.pos) / edge, 0.0, 1.0);
                        w *= static_cast<float>(e * e * (3.0 - 2.0 * e));
                    }
                    if (g.fadeStep > 0.0f) {
                        g.fade -= g.fadeStep;
                        w *= std::max(g.fade, 0.0f);
                    }
                    const float vl = read(gl, g.pos) * w;
                    const float vr = gr != gl ? read(gr, g.pos) * w : vl;
                    const float ol = vl * g.gainL, orr = vr * g.gainR;
                    const int o = done + i + k;
                    left[o] += ol * slotL[static_cast<size_t>(i + k)];
                    right[o] += orr * slotR[static_cast<size_t>(i + k)];
                    if (mono != nullptr)
                        mono[o] += 0.5f * (ol + orr);
                    g.pos += step;
                    if (g.cycle > 0.0) {
                        if (g.pos >= end)
                            g.pos -= g.cycle;
                        else if (g.pos < lo)
                            g.pos += g.cycle;
                    }
                    g.age += 1.0;
                }
            }
            advance(seg);
            toNext_ -= static_cast<double>(seg);
            i += seg;
        }
        done += sub;
    }
    head_ = headAt(c.posEnd);
}

} // namespace moder
