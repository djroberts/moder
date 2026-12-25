#include "moder/Spectral.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <numbers>
#include <utility>

namespace moder {

namespace {

constexpr int kN = kSpectralFft;
constexpr int kHalf = kN / 2;
constexpr int kTaps = 6;           // kernel bins per sinusoid (the Hann main lobe is +-2 bins)
constexpr int kKernelSteps = 64;   // fractional-bin resolution of the kernel table
constexpr int kFrameBudget = 6000; // analysis frames shared by a source's samples (~25 MB at most)
constexpr int kMargin = 8;         // spare bins past Nyquist in the synthesis spectra (kernel overhang)

const Fft& spectralFft() {
    static const Fft fft(kN);
    return fft;
}

// The spectrum of a centred Hann window, / N, at kTaps bins around a sinusoid: [frac step][tap], tap t is bin
// floor(b) - 2 + t, offset d = t - 2 - frac. Then a sinusoid of amplitude a is X[j] += a/2 * K * e^{i phase}.
using Kernel = std::array<std::array<float, kTaps>, kKernelSteps + 1>;
const Kernel& hannKernel() {
    static const Kernel table = [] {
        Kernel k{};
        auto dirichlet = [](double d) { // N sinc(d) / N
            if (std::abs(d) < 1.0e-9)
                return 1.0;
            const double x = std::numbers::pi * d;
            return std::sin(x) / x;
        };
        for (int s = 0; s <= kKernelSteps; ++s) {
            const double frac = static_cast<double>(s) / kKernelSteps;
            for (int t = 0; t < kTaps; ++t) {
                const double d = static_cast<double>(t) - 2.0 - frac;
                k[static_cast<size_t>(s)][static_cast<size_t>(t)] =
                    static_cast<float>(0.5 * dirichlet(d) + 0.25 * (dirichlet(d - 1.0) + dirichlet(d + 1.0)));
            }
        }
        return k;
    }();
    return table;
}

float smoothEdge(float x) noexcept {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// 1 inside [lo, hi], fading to 0 at the edges over `fade` (in the same units).
float spanWeight(float v, float lo, float hi, float fade) noexcept {
    const float d = std::min(v - lo, hi - v);
    if (d < 0.0f)
        return 0.0f;
    if (fade <= 1.0e-6f)
        return 1.0f;
    return smoothEdge(d / fade);
}

double wrap01(double x) noexcept {
    x -= std::floor(x);
    return x >= 1.0 ? 0.0 : x;
}

} // namespace

int SpectralSource::pick(int key, int velocity) const noexcept {
    int best = -1, bestDist = 1 << 30;
    for (size_t i = 0; i < regions.size(); ++i) {
        const auto& r = regions[i];
        if (r.frames < 0)
            continue;
        if (key >= r.loKey && key <= r.hiKey && velocity >= r.loVel && velocity <= r.hiVel)
            return static_cast<int>(i);
        const int d = std::abs(r.keyCenter - key);
        if (d < bestDist) {
            bestDist = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

std::shared_ptr<const SpectralFrames> analyzeSpectralBuffer(const float* x, int length, double sampleRate, int maxFrames) {
    auto out = std::make_shared<SpectralFrames>();
    out->sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    length = std::max(length, 0);
    maxFrames = std::max(maxFrames, 1);
    const int hop = std::max(256, (length + maxFrames - 1) / maxFrames);
    const int frames = std::max(1, (length + hop - 1) / hop);
    out->frames = frames;
    out->hopSeconds = static_cast<double>(hop) / out->sampleRate;
    out->level.assign(static_cast<size_t>(frames) * kSpectralBins, 0);
    out->freq.assign(static_cast<size_t>(frames) * kSpectralBins, 0);

    const auto& fft = spectralFft();
    std::vector<double> window(static_cast<size_t>(kN));
    for (int i = 0; i < kN; ++i)
        window[static_cast<size_t>(i)] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / kN);
    std::vector<std::complex<double>> a(static_cast<size_t>(kN)), b(static_cast<size_t>(kN));
    auto sample = [&](int i) { return i >= 0 && i < length ? static_cast<double>(x[i]) : 0.0; };
    float peak = -140.0f;
    for (int f = 0; f < frames; ++f) {
        const int start = f * hop - kHalf; // frames centred on f * hop
        for (int i = 0; i < kN; ++i) {
            const double w = window[static_cast<size_t>(i)];
            a[static_cast<size_t>(i)] = sample(start + i) * w;
            b[static_cast<size_t>(i)] = sample(start + i + 1) * w; // one sample later: the phase step is the frequency
        }
        fft.forward(a.data());
        fft.forward(b.data());
        for (int k = 1; k < kSpectralBins; ++k) {
            const auto xa = a[static_cast<size_t>(k)];
            const double amp = std::abs(xa) * 4.0 / kN; // a sinusoid's amplitude at its peak bin
            const auto at = static_cast<size_t>(f) * kSpectralBins + static_cast<size_t>(k);
            if (amp < 1.0e-7)
                continue;
            const double db = 20.0 * std::log10(amp);
            out->level[at] = static_cast<std::uint16_t>(std::clamp(std::lround((db + 140.0) * 200.0), 1L, 65535L));
            peak = std::max(peak, static_cast<float>(db));
            const double step = std::arg(b[static_cast<size_t>(k)] * std::conj(xa)); // radians per sample
            const double inst = step * kN / (2.0 * std::numbers::pi);
            out->freq[at] = static_cast<std::int16_t>(std::clamp(std::lround((inst - k) * 1024.0), -32000L, 32000L));
        }
    }
    out->peakDb = peak;
    return out;
}

std::shared_ptr<const SpectralSource> analyzeSpectral(const Multisample& ms, bool single) {
    auto src = std::make_shared<SpectralSource>();
    src->name = ms.name;
    src->single = single;
    // Each (sample, play range) once
    std::map<std::array<int, 3>, int> index;
    for (const auto& r : ms.regions)
        if (r.sample >= 0 && static_cast<size_t>(r.sample) < ms.samples.size() && ms.samples[static_cast<size_t>(r.sample)])
            index.emplace(std::array<int, 3>{r.sample, r.start, r.end}, 0);
    const int distinct = std::max(1, static_cast<int>(index.size()));
    const int perSample = std::clamp(kFrameBudget / distinct, 48, 1500);
    int next = 0;
    for (auto& [key, slot] : index) {
        const auto& buf = *ms.samples[static_cast<size_t>(key[0])];
        const int s0 = std::clamp(key[1], 0, std::max(buf.frames() - 1, 0));
        const int s1 = std::clamp(key[2], s0, std::max(buf.frames() - 1, 0));
        const int len = buf.frames() > 0 ? s1 - s0 + 1 : 0;
        std::vector<float> mono(static_cast<size_t>(len));
        for (int i = 0; i < len; ++i) {
            const float l = buf.left[static_cast<size_t>(s0 + i)];
            mono[static_cast<size_t>(i)] = buf.stereo() ? 0.5f * (l + buf.right[static_cast<size_t>(s0 + i)]) : l;
        }
        auto frames = analyzeSpectralBuffer(mono.data(), len, buf.sampleRate, perSample);
        std::const_pointer_cast<SpectralFrames>(frames)->name = buf.name;
        src->frames.push_back(std::move(frames));
        slot = next++;
    }
    for (const auto& r : ms.regions) {
        SpectralRegion sr;
        sr.loKey = r.loKey;
        sr.hiKey = r.hiKey;
        sr.loVel = r.loVel;
        sr.hiVel = r.hiVel;
        sr.keyCenter = r.keyCenter;
        sr.keyTrack = r.keyTrack;
        sr.tuneCents = r.tuneCents;
        sr.gain = r.gain;
        if (const auto it = index.find({r.sample, r.start, r.end}); it != index.end())
            sr.frames = it->second;
        src->regions.push_back(sr);
    }
    return src;
}

LensRect lensRectAt(const SpectralLens& lens, int index, double seconds) noexcept {
    LensRect r{std::min(lens.t0, lens.t1), std::max(lens.t0, lens.t1), std::min(lens.f0, lens.f1), std::max(lens.f0, lens.f1)};
    if (lens.drift > 0.0f) {
        const double w = 2.0 * std::numbers::pi * static_cast<double>(std::max(lens.driftRate, 0.0f)) * seconds;
        const auto dt = static_cast<float>(0.25 * lens.drift * std::sin(w + 1.7 * index));
        const auto df = static_cast<float>(0.15 * lens.drift * std::sin(0.71 * w + 2.9 * index + 0.5));
        auto move = [](float& lo, float& hi, float by) {
            by = std::clamp(by, -lo, 1.0f - hi);
            lo += by;
            hi += by;
        };
        move(r.t0, r.t1, dt);
        move(r.f0, r.f1, df);
    }
    return r;
}

// ---------------------------------------------------------------------------------------------

float SpectralPaint::at(int type, float t, float y) const noexcept {
    const float fx = std::clamp(t, 0.0f, 1.0f) * (kW - 1), fy = std::clamp(y, 0.0f, 1.0f) * (kH - 1);
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = std::min(x0 + 1, kW - 1), y1 = std::min(y0 + 1, kH - 1);
    const float u = fx - static_cast<float>(x0), v = fy - static_cast<float>(y0);
    const float a = cell(type, x0, y0) + (cell(type, x1, y0) - cell(type, x0, y0)) * u;
    const float b = cell(type, x0, y1) + (cell(type, x1, y1) - cell(type, x0, y1)) * u;
    return (a + (b - a) * v) * (1.0f / 255.0f);
}

void SpectralPaint::dab(int type, float t, float y, float rt, float ry, float strength, float hardness, bool erase) noexcept {
    if (type <= 0 || type >= kNumLensTypes)
        return;
    rt = std::max(rt, 0.5f / kW);
    ry = std::max(ry, 0.5f / kH);
    const int x0 = std::max(0, static_cast<int>(std::floor((t - rt) * (kW - 1)))), x1 = std::min(kW - 1, static_cast<int>(std::ceil((t + rt) * (kW - 1))));
    const int y0 = std::max(0, static_cast<int>(std::floor((y - ry) * (kH - 1)))), y1 = std::min(kH - 1, static_cast<int>(std::ceil((y + ry) * (kH - 1))));
    const float hard = std::clamp(hardness, 0.0f, 0.99f);
    auto& grid = cells[static_cast<size_t>(type)];
    for (int cy = y0; cy <= y1; ++cy)
        for (int cx = x0; cx <= x1; ++cx) {
            const float dx = (static_cast<float>(cx) / (kW - 1) - t) / rt, dy = (static_cast<float>(cy) / (kH - 1) - y) / ry;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d >= 1.0f)
                continue;
            float w = d <= hard ? 1.0f : 1.0f - (d - hard) / (1.0f - hard);
            w = w * w * (3.0f - 2.0f * w) * std::clamp(strength, 0.0f, 1.0f);
            auto& c = grid[static_cast<size_t>(cy * kW + cx)];
            const float now = c.load(std::memory_order_relaxed);
            const float next = erase ? std::max(0.0f, now - w * 255.0f) : std::max(now, w * 255.0f);
            c.store(static_cast<std::uint8_t>(std::clamp(std::lround(next), 0L, 255L)), std::memory_order_relaxed);
        }
    if (!erase)
        used.fetch_or(1u << type, std::memory_order_relaxed);
    else if (empty(type))
        used.fetch_and(~(1u << type), std::memory_order_relaxed);
}

void SpectralPaint::clear(int type) noexcept {
    for (int k = 0; k < kNumLensTypes; ++k)
        if (type < 0 || k == type) {
            for (auto& c : cells[static_cast<size_t>(k)])
                c.store(0, std::memory_order_relaxed);
            used.fetch_and(~(1u << k), std::memory_order_relaxed);
        }
}

bool SpectralPaint::empty(int type) const noexcept {
    for (const auto& c : cells[static_cast<size_t>(type)])
        if (c.load(std::memory_order_relaxed) != 0)
            return false;
    return true;
}

// ---------------------------------------------------------------------------------------------

void SpectralPool::prepare() {
    for (auto& v : voices_)
        v.prepare();
    used_.fill(false);
    xl_.assign(static_cast<size_t>(kSpectralBins + kMargin), {});
    xr_.assign(static_cast<size_t>(kSpectralBins + kMargin), {});
    fft_.assign(static_cast<size_t>(kN), {});
    amp_.assign(static_cast<size_t>(kSpectralBins), 0.0f);
    hz_.assign(static_cast<size_t>(kSpectralBins), 0.0f);
    keep_.assign(static_cast<size_t>(kSpectralBins), 0);
    transform_ = &spectralFft();
    (void)hannKernel();
    prepared_ = true;
}

SpectralVoice* SpectralPool::claim() noexcept {
    if (!prepared_)
        return nullptr;
    for (size_t k = 0; k < voices_.size(); ++k)
        if (!used_[k]) {
            used_[k] = true;
            voices_[k].start_ = true;
            return &voices_[k];
        }
    return nullptr;
}

void SpectralPool::release(SpectralVoice* v) noexcept {
    for (size_t k = 0; k < voices_.size(); ++k)
        if (&voices_[k] == v)
            used_[k] = false;
}

int SpectralPool::inUse() const noexcept {
    return static_cast<int>(std::count(used_.begin(), used_.end(), true));
}

void SpectralVoice::prepare() {
    olaL_.assign(static_cast<size_t>(kN), 0.0f);
    olaR_.assign(static_cast<size_t>(kN), 0.0f);
    phase_.assign(static_cast<size_t>(kSpectralBins + kMargin), 0.0f);
    stereoPhase_.assign(static_cast<size_t>(kSpectralBins + kMargin), 0.0f);
    touched_.assign(static_cast<size_t>(kSpectralBins + kMargin), 0u);
    smear_.assign(static_cast<size_t>(kSpectralBins), 0.0f);
    held_.assign(static_cast<size_t>(kSpectralBins), 0.0f);
    for (auto& s : stereoPhase_)
        s = static_cast<float>(nextRandom() - 0.5);
    start_ = true;
}

void SpectralVoice::render(const SpectralSource& src, const SpectralSettings& set, const SpectralChunk& c, SpectralPool& pool,
                           float* left, float* right, float* mono, int n) noexcept {
    if (olaL_.empty() || pool.transform_ == nullptr)
        return;
    if (start_) {
        start_ = false;
        const double midi = 69.0 + 12.0 * std::log2(std::max(c.playedHz, 1.0e-3) / 440.0);
        region_ = src.pick(std::clamp(static_cast<int>(std::lround(midi)), 0, 127),
                           std::clamp(static_cast<int>(std::lround(c.velocity * 127.0f)), 1, 127));
        std::fill(olaL_.begin(), olaL_.end(), 0.0f);
        std::fill(olaR_.begin(), olaR_.end(), 0.0f);
        for (auto& p : phase_)
            p = static_cast<float>(nextRandom());
        std::fill(touched_.begin(), touched_.end(), 0u);
        hop_ = 0;
        travel_ = 0.0;
        seconds_ = 0.0;
        ready_ = 0;
        smearPrimed_ = false;
        if (region_ >= 0)
            for (int k = 0; k < 3; ++k) // fill the overlap so the note starts at full density
                synthHop(src, set, c, pool, c.posStart);
    }
    if (region_ < 0 || static_cast<size_t>(region_) >= src.regions.size())
        return;

    const float invN = 1.0f / static_cast<float>(n);
    const float dPos = (c.posEnd - c.posStart) * invN;
    const float dLevel = (c.levelEnd - c.levelStart) * invN;
    const float dPan = (c.panEnd - c.panStart) * invN;
    for (int i = 0; i < n; ++i) {
        const float fi = static_cast<float>(i);
        if (ready_ == 0) {
            synthHop(src, set, c, pool, c.posStart + dPos * fi);
            ready_ = kSpectralHop;
        }
        const auto at = static_cast<size_t>(kSpectralHop - ready_--);
        const float gain = c.levelStart + dLevel * fi;
        const float pan = std::clamp(c.panStart + dPan * fi, -1.0f, 1.0f);
        const float l = olaL_[at], r = olaR_[at];
        left[i] += l * gain * std::sqrt(1.0f - pan);
        right[i] += r * gain * std::sqrt(1.0f + pan);
        if (mono != nullptr)
            mono[i] += 0.5f * (l + r);
    }
}

void SpectralVoice::synthHop(const SpectralSource& src, const SpectralSettings& set, const SpectralChunk& c, SpectralPool& pool,
                             float posParam) noexcept {
    // Drop the hop just played, make room for the next frame
    std::memmove(olaL_.data(), olaL_.data() + kSpectralHop, sizeof(float) * static_cast<size_t>(kN - kSpectralHop));
    std::memmove(olaR_.data(), olaR_.data() + kSpectralHop, sizeof(float) * static_cast<size_t>(kN - kSpectralHop));
    std::fill(olaL_.end() - kSpectralHop, olaL_.end(), 0.0f);
    std::fill(olaR_.end() - kSpectralHop, olaR_.end(), 0.0f);
    ++hop_;

    const auto& region = src.regions[static_cast<size_t>(region_)];
    const auto& fr = *src.frames[static_cast<size_t>(region.frames)];
    const double hopSec = kSpectralHop / c.sampleRate;
    const double seconds = seconds_;
    seconds_ += hopSec;
    if (fr.frames <= 0)
        return;

    // Scan position
    const double duration = std::max(fr.seconds(), 1.0e-3);
    const double step = static_cast<double>(std::clamp(set.speed, -4.0f, 4.0f)) * hopSec / duration;
    const double base = static_cast<double>(std::clamp(posParam, 0.0f, 1.0f));
    const double loop = static_cast<double>(std::clamp(set.loopLength, 0.01f, 1.0f));
    double p = base;
    bool silent = false;
    double fadeTo = -1.0; // Loop crossfade: the position the loop's end fades into, and how far (0..1)
    float fadeW = 0.0f;
    switch (set.play) {
    case SpectralPlay::Freeze:
        break;
    case SpectralPlay::Once:
        p = base + travel_;
        silent = p < 0.0 || p > 1.0;
        break;
    case SpectralPlay::PingPong: {
        double t = std::fmod(std::abs(travel_), 2.0 * loop);
        p = wrap01(base + (t < loop ? t : 2.0 * loop - t));
        break;
    }
    default: {
        double t = std::fmod(travel_, loop);
        if (t < 0.0)
            t += loop;
        p = wrap01(base + t);
        // The last part of the loop fades into the audio just before Position (as an SFZ loop_crossfade), so by
        // the wrap it plays what follows on: no seam
        const double fade = loop * static_cast<double>(std::clamp(set.loopFade, 0.0f, 1.0f));
        if (fade > 1.0e-6 && t > loop - fade) {
            fadeW = static_cast<float>((t - (loop - fade)) / fade);
            fadeTo = std::max(0.0, base + t - loop);
        }
        break;
    }
    }
    if (set.jitter > 0.0f && set.play != SpectralPlay::Once)
        p = wrap01(p + static_cast<double>(set.jitter) * 0.3 * (nextRandom() - 0.5));
    travel_ += step;
    shownPos_ = static_cast<float>(std::clamp(p, 0.0, 1.0));
    shownSpeed_ = set.play == SpectralPlay::Freeze ? 0.0 : step / hopSec;
    if (silent)
        return;

    // Pitch: the sample's frequencies -> the played note
    const double midi = 69.0 + 12.0 * std::log2(std::max(c.playedHz, 1.0e-3) / 440.0);
    const double root = src.single ? static_cast<double>(set.root) : static_cast<double>(region.keyCenter);
    const double semis = (midi - root) * static_cast<double>(region.keyTrack) * static_cast<double>(std::clamp(set.keyTrack, 0.0f, 1.0f))
                         + static_cast<double>(region.tuneCents) / 100.0;
    const double ratio = std::exp2(semis / 12.0);
    const float f0src = static_cast<float>(c.playedHz / ratio); // the played note, in the sample's frequencies

    const double fpos = p * (fr.frames - 1);
    const int fa = std::clamp(static_cast<int>(fpos), 0, fr.frames - 1);
    const int fb = std::min(fa + 1, fr.frames - 1);
    const float t = static_cast<float>(fpos - fa);
    // (the crossfade's other frame pair)
    const double xpos = fadeTo >= 0.0 ? fadeTo * (fr.frames - 1) : 0.0;
    const int xa = std::clamp(static_cast<int>(xpos), 0, fr.frames - 1);
    const int xb = std::min(xa + 1, fr.frames - 1);
    const float xt = static_cast<float>(xpos - xa);
    const float fadeIn = fadeW * fadeW * (3.0f - 2.0f * fadeW);
    const auto binHz = static_cast<float>(fr.binHz());
    const float tNow = static_cast<float>(p);

    // Lenses as they are now: rectangle, time weight, effective amount
    struct Active {
        LensType type;
        LensRect r;
        float wt, amount, param, fFade;
        int freezeFrame;
        float smearCoef;
    };
    std::array<Active, kNumSpectralLenses> act{};
    int nAct = 0;
    bool anyKeep = false;
    float keepAmount = 0.0f;
    for (int li = 0; li < kNumSpectralLenses; ++li) {
        const auto& L = set.lenses[static_cast<size_t>(li)];
        if (L.type == LensType::Off || L.type >= LensType::Count)
            continue;
        float amount = std::clamp(L.amount, 0.0f, 1.0f);
        if (L.macro >= 1 && L.macro <= kNumSpectralMacros)
            amount = std::clamp(amount * 2.0f * c.macros[static_cast<size_t>(L.macro - 1)], 0.0f, 1.0f);
        const auto r = lensRectAt(L, li, seconds);
        const float feather = std::clamp(L.feather, 0.0f, 1.0f) * 0.5f;
        Active a{L.type, r, spanWeight(tNow, r.t0, r.t1, feather * (r.t1 - r.t0)), amount, std::clamp(L.param, -1.0f, 1.0f),
                 feather * (r.f1 - r.f0), 0, 1.0f};
        if (L.type == LensType::Keep) { // Keep selects a region: outside it (in time too) fades, so it stays active
            anyKeep = anyKeep || amount > 0.0f;
            keepAmount = std::max(keepAmount, amount);
        } else if (a.wt <= 0.0f || amount <= 0.0f) {
            continue;
        }
        if (L.type == LensType::Freeze)
            a.freezeFrame = std::clamp(static_cast<int>(std::lround(static_cast<double>(r.t0) * (fr.frames - 1))), 0, fr.frames - 1);
        if (L.type == LensType::Smear) {
            const double tau = 0.05 * std::pow(40.0, (static_cast<double>(a.param) + 1.0) * 0.5); // 50 ms .. 2 s
            a.smearCoef = static_cast<float>(1.0 - std::exp(-hopSec / tau));
        }
        act[static_cast<size_t>(nAct++)] = a;
    }
    auto fWeight = [](const Active& a, float y) { return spanWeight(y, a.r.f0, a.r.f1, a.fFade); };

    // Painted types present (Keep paint selects like a Keep lens)
    const SpectralPaint* paint = set.paint;
    const unsigned painted = paint != nullptr ? paint->used.load(std::memory_order_relaxed) & ((1u << kNumLensTypes) - 2u) : 0u;
    auto paintParam = [&](LensType ty) { return std::clamp(set.paintParam[static_cast<size_t>(ty)], -1.0f, 1.0f); };
    auto paintAt = [&](LensType ty, float y) { return (painted >> static_cast<unsigned>(ty) & 1u) != 0 ? paint->at(static_cast<int>(ty), tNow, y) : 0.0f; };
    if ((painted >> static_cast<unsigned>(LensType::Keep) & 1u) != 0) {
        anyKeep = true;
        keepAmount = 1.0f;
    }
    float paintSmearCoef = 1.0f;
    if ((painted >> static_cast<unsigned>(LensType::Smear) & 1u) != 0) {
        const double tau = 0.05 * std::pow(40.0, (static_cast<double>(paintParam(LensType::Smear)) + 1.0) * 0.5);
        paintSmearCoef = static_cast<float>(1.0 - std::exp(-hopSec / tau));
    }
    // One effect on a bin's gain g and frequency f, at weight w (lenses and paint share it)
    auto applyEffect = [&](LensType type, float w, float param, float& f, float& g) {
        switch (type) {
        case LensType::Cut: g *= 1.0f - w; break;
        case LensType::Boost: g *= 1.0f + 3.0f * w; break;
        case LensType::Scatter: {
            const float density = 0.05f + 0.9f * (1.0f - (param + 1.0f) * 0.5f);
            const float gate = nextRandom() < density ? 1.0f / std::sqrt(density) : 0.0f;
            g *= 1.0f + (gate - 1.0f) * w;
            break;
        }
        case LensType::Comb: {
            const float spacing = f0src * std::exp2(param * 2.0f);
            const float cc = 0.5f + 0.5f * std::cos(2.0f * std::numbers::pi_v<float> * f / std::max(spacing, 1.0f));
            g *= 1.0f - w * (1.0f - cc * cc * cc);
            break;
        }
        case LensType::Shift: f *= std::exp2(param * 2.0f * w); break;
        case LensType::Harmonize: {
            const float h = f / std::max(f0src, 1.0f);
            float target;
            if (param < -0.33f) { // odd harmonics: hollow, clarinet-like
                target = 2.0f * std::round((h - 1.0f) * 0.5f) + 1.0f;
            } else if (param > 0.33f) { // octaves and fifths: open, organ-like
                const float o = std::floor(std::log2(std::max(h, 1.0f)));
                const float lo = std::exp2(o), mid = 1.5f * lo, hi = 2.0f * lo;
                target = std::abs(std::log2(h / lo)) < std::abs(std::log2(h / mid)) ? lo : (std::abs(std::log2(h / mid)) < std::abs(std::log2(h / hi)) ? mid : hi);
            } else {
                target = std::round(h);
            }
            target = std::max(target, 1.0f) * f0src;
            f *= std::pow(target / std::max(f, 1.0f), w);
            break;
        }
        default: break;
        }
    };

    // Pass 1: levels and frequencies of the frame (freeze and smear included)
    auto& amp = pool.amp_;
    auto& hz = pool.hz_;
    auto& keep = pool.keep_;
    const bool primeSmear = !smearPrimed_;
    smearPrimed_ = true;
    for (int k = 1; k < kSpectralBins - 1; ++k) {
        const auto ks = static_cast<size_t>(k);
        float a0 = fr.amp(fa, k) + (fr.amp(fb, k) - fr.amp(fa, k)) * t;
        float b0 = t < 0.5f ? fr.bin(fa, k) : fr.bin(fb, k);
        if (fadeW > 0.0f) { // equal power (the two frames' phases are unrelated)
            const float a1 = fr.amp(xa, k) + (fr.amp(xb, k) - fr.amp(xa, k)) * xt;
            a0 = std::sqrt((1.0f - fadeIn) * a0 * a0 + fadeIn * a1 * a1);
            if (fadeIn > 0.5f)
                b0 = xt < 0.5f ? fr.bin(xa, k) : fr.bin(xb, k);
        }
        const float y = spectralHzToY(static_cast<float>(k) * binHz);
        float smearC = 1.0f, smearW = 0.0f;
        for (int q = 0; q < nAct; ++q) {
            const auto& a = act[static_cast<size_t>(q)];
            if (a.type == LensType::Freeze) {
                const float w = a.wt * fWeight(a, y) * a.amount;
                if (w > 0.0f) {
                    a0 += (fr.amp(a.freezeFrame, k) - a0) * w;
                    if (w > 0.5f)
                        b0 = fr.bin(a.freezeFrame, k);
                }
            } else if (a.type == LensType::Smear) {
                const float w = a.wt * fWeight(a, y) * a.amount;
                if (w > smearW) {
                    smearW = w;
                    smearC = a.smearCoef;
                }
            }
        }
        if (painted != 0) {
            if (const float w = paintAt(LensType::Smear, y); w > smearW) {
                smearW = w;
                smearC = paintSmearCoef;
            }
            // Painted Freeze: sample-and-hold, the bin keeps the level it had before the paint
            float& hd = held_[ks];
            const float hw = paintAt(LensType::Freeze, y);
            hd = primeSmear ? a0 : hd + (a0 - hd) * (1.0f - hw);
            a0 += (hd - a0) * hw;
        }
        float& sm = smear_[ks];
        sm = primeSmear ? a0 : sm + (a0 - sm) * smearC;
        if (smearW > 0.0f)
            a0 += (sm - a0) * smearW;
        amp[ks] = a0;
        hz[ks] = b0;
    }
    amp[0] = amp[static_cast<size_t>(kSpectralBins - 1)] = 0.0f;

    // Pass 2: drop the bins a stronger neighbour's frequency claims (the window's lobes), keep the peaks and the noise
    for (int k = 1; k < kSpectralBins - 1; ++k) {
        const auto ks = static_cast<size_t>(k);
        const int owner = static_cast<int>(std::lround(hz[ks]));
        keep[ks] = amp[ks] > 1.0e-6f && (owner == k || owner < 1 || owner >= kSpectralBins - 1 || amp[ks] >= amp[static_cast<size_t>(owner)]);
    }

    // Pass 3: lens gains and frequency moves, tilt
    float maxAmp = 0.0f;
    const float tilt = std::clamp(set.tilt, -1.0f, 1.0f);
    for (int k = 1; k < kSpectralBins - 1; ++k) {
        const auto ks = static_cast<size_t>(k);
        if (!keep[ks])
            continue;
        float f = hz[ks] * binHz; // Hz in the sample
        const float y = spectralHzToY(static_cast<float>(k) * binHz);
        float g = tilt != 0.0f ? std::clamp(std::pow(std::max(f, 1.0f) / 1000.0f, tilt), 0.0f, 16.0f) : 1.0f;
        float keepW = 0.0f;
        for (int q = 0; q < nAct; ++q) {
            const auto& a = act[static_cast<size_t>(q)];
            if (a.type == LensType::Keep) {
                keepW = std::max(keepW, a.wt * fWeight(a, y));
                continue;
            }
            const float w = a.wt * fWeight(a, y) * a.amount;
            if (w > 0.0f)
                applyEffect(a.type, w, a.param, f, g);
        }
        if (painted != 0) {
            keepW = std::max(keepW, paintAt(LensType::Keep, y));
            for (auto ty : {LensType::Cut, LensType::Boost, LensType::Shift, LensType::Harmonize, LensType::Comb, LensType::Scatter})
                if (const float w = paintAt(ty, y); w > 0.0f)
                    applyEffect(ty, w, paintParam(ty), f, g);
        }
        if (anyKeep)
            g *= 1.0f - keepAmount * (1.0f - keepW);
        amp[ks] *= g * region.gain;
        hz[ks] = f;
        maxAmp = std::max(maxAmp, amp[ks]);
    }
    if (maxAmp <= 1.0e-7f)
        return;

    // Pass 4: re-synthesise every bin left as a windowed sinusoid, in each unison voice
    const float gamma = std::exp2(std::clamp(set.contrast, -1.0f, 1.0f) * 1.5f);
    const bool contrast = std::abs(gamma - 1.0f) > 1.0e-3f;
    const float invMax = 1.0f / maxAmp;
    auto& xl = pool.xl_;
    auto& xr = pool.xr_;
    std::fill(xl.begin(), xl.end(), std::complex<float>{});
    std::fill(xr.begin(), xr.end(), std::complex<float>{});
    const auto& kernel = hannKernel();
    const float diffuse = std::clamp(set.diffuse, 0.0f, 1.0f);
    const float stereo = std::clamp(set.stereo, 0.0f, 1.0f) * (0.25f + 0.75f * diffuse);
    const auto toBins = static_cast<float>(ratio * kN / c.sampleRate);
    const int voices = std::clamp(c.voices, 1, kMaxUnison);
    for (int k = 1; k < kSpectralBins - 1; ++k) {
        const auto ks = static_cast<size_t>(k);
        if (!keep[ks])
            continue;
        float a = amp[ks];
        if (contrast)
            a = maxAmp * std::pow(a * invMax, gamma);
        if (a < 1.0e-6f)
            continue;
        const float half = 0.5f * a;
        for (int v = 0; v < voices; ++v) {
            const auto& uv = c.layout[v];
            const float b = hz[ks] * toBins * static_cast<float>(uv.rate);
            if (b < 2.0f || b > static_cast<float>(kHalf - 4))
                continue;
            const int ib = static_cast<int>(b);
            const float frac = b - static_cast<float>(ib);
            const int pb = static_cast<int>(b + 0.5f);
            auto& ph = phase_[static_cast<size_t>(pb)];
            if (touched_[static_cast<size_t>(pb)] != hop_) {
                touched_[static_cast<size_t>(pb)] = hop_;
                float next = ph + b * (static_cast<float>(kSpectralHop) / kN);
                if (diffuse > 0.0f)
                    next += diffuse * static_cast<float>(nextRandom() - 0.5);
                ph = next - std::floor(next);
            }
            const float turnsL = ph, turnsR = ph + stereo * stereoPhase_[static_cast<size_t>(pb)];
            const float twoPi = 2.0f * std::numbers::pi_v<float>;
            const std::complex<float> rotL{std::cos(twoPi * turnsL), std::sin(twoPi * turnsL)};
            const std::complex<float> rotR{std::cos(twoPi * turnsR), std::sin(twoPi * turnsR)};
            const auto& kk = kernel[static_cast<size_t>(std::lround(frac * kKernelSteps))];
            const float gl = half * uv.gainL, gr = half * uv.gainR;
            for (int tap = 0; tap < kTaps; ++tap) {
                const auto j = static_cast<size_t>(ib - 2 + tap);
                const float kv = kk[static_cast<size_t>(tap)];
                xl[j] += rotL * (gl * kv);
                xr[j] += rotR * (gr * kv);
            }
        }
    }

    // Both channels in one complex inverse FFT: z = XL + i XR (each Hermitian), then x = re + i im
    auto& z = pool.fft_;
    const std::complex<double> I{0.0, 1.0};
    z[0] = 0.0;
    z[static_cast<size_t>(kHalf)] = 0.0;
    for (int j = 1; j < kHalf; ++j) {
        const std::complex<double> l{xl[static_cast<size_t>(j)].real(), xl[static_cast<size_t>(j)].imag()};
        const std::complex<double> r{xr[static_cast<size_t>(j)].real(), xr[static_cast<size_t>(j)].imag()};
        z[static_cast<size_t>(j)] = l + I * r;
        z[static_cast<size_t>(kN - j)] = std::conj(l) + I * std::conj(r);
    }
    pool.transform_->inverse(z.data());
    // The frame was built centred on time 0: rotate by half a frame. Overlap 4 of Hann sums to 2.
    for (int i = 0; i < kN; ++i) {
        const auto& v = z[static_cast<size_t>((i + kHalf) % kN)];
        olaL_[static_cast<size_t>(i)] += static_cast<float>(v.real() * 0.5);
        olaR_[static_cast<size_t>(i)] += static_cast<float>(v.imag() * 0.5);
    }
}

} // namespace moder
