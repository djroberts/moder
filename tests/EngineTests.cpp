// Headless engine tests. No framework: a failing CHECK prints and bumps the failure count.

#include "moder/AnalogModels.h"
#include "moder/Envelope.h"
#include "moder/Fft.h"
#include "moder/Oscillator.h"
#include "moder/Sculpt.h"
#include "moder/Synth.h"
#include "moder/Warp.h"
#include "moder/WavFile.h"
#include "moder/Wavetable.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <filesystem>
#include <numbers>
#include <random>
#include <vector>

#ifndef MODER_TEST_PRESETS_DIR
#error "MODER_TEST_PRESETS_DIR must point at the repo's presets/ folder"
#endif

namespace {

int failures = 0;

#define CHECK(cond, ...)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            ++failures;                                                                                      \
            std::printf("  FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond);                                   \
            std::printf(__VA_ARGS__);                                                                        \
            std::printf("\n");                                                                               \
        }                                                                                                    \
    } while (0)

using cd = std::complex<double>;
namespace fs = std::filesystem;

const fs::path akwfDir = fs::path(MODER_TEST_PRESETS_DIR) / "wavetables" / "AKWF";

struct Stereo {
    std::vector<float> l, r;
};

Stereo renderStereo(const moder::SlotRamps& slots, double fs, double hz, int n) {
    moder::SlotOscillator osc;
    osc.prepare(fs, n);
    osc.setFrequency(hz);
    Stereo out{std::vector<float>(static_cast<size_t>(n), 0.0f), std::vector<float>(static_cast<size_t>(n), 0.0f)};
    osc.render(out.l.data(), out.r.data(), n, slots);
    return out;
}

// Left channel (== right for slots without unison spread)
std::vector<float> renderSlots(const moder::SlotRamps& slots, double fs, double hz, int n) {
    return renderStereo(slots, fs, hz, n).l;
}

moder::SlotRamp constantSlot(const moder::Wavetable* t, float level, float index = 0.0f) {
    moder::SlotRamp r;
    r.table = t;
    r.indexStart = r.indexEnd = index;
    r.levelStart = r.levelEnd = level;
    return r;
}

float maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
    float err = 0.0f;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        err = std::max(err, std::abs(a[i] - b[i]));
    return err;
}

// ---------------------------------------------------------------------------------------------

void testFftRoundTrip() {
    std::puts("fft round trip");
    std::mt19937 rng(1);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);
    const int n = 1024;
    std::vector<cd> x(n), y;
    for (auto& v : x)
        v = {dist(rng), dist(rng)};
    y = x;
    moder::Fft fft(n);
    fft.forward(y.data());
    fft.inverse(y.data());
    double err = 0.0;
    for (int i = 0; i < n; ++i)
        err = std::max(err, std::abs(y[i] / double(n) - x[i]));
    CHECK(err < 1e-12, "max error %g", err);
}

void testCycleAnalysisMatchesAnalytic() {
    std::puts("time-domain cycle analysis == analytic spectrum (FFT and DFT paths)");
    const auto analytic = moder::basicShapeHarmonics(moder::Waveform::Sine, 1023);
    for (int n : {2048, 600}) { // power of two -> FFT, 600 (AKWF) -> direct DFT
        std::vector<float> cycle(n);
        for (int i = 0; i < n; ++i)
            cycle[i] = static_cast<float>(std::sin(2.0 * std::numbers::pi * i / n));
        const auto c = moder::analyseCycle(cycle.data(), n, 1023);
        CHECK(static_cast<int>(c.size()) - 1 == std::min(1023, (n - 1) / 2), "n %d: %zu partials", n, c.size() - 1);
        double err = 0.0;
        for (size_t h = 1; h < c.size(); ++h)
            err = std::max(err, std::abs(c[h] - analytic[h]));
        CHECK(err < 1e-6, "n %d: max coefficient error %g", n, err);
    }
}

void testLevelSelectionNeverAliases() {
    std::puts("mip level selection: no audible folding, keeps top end");
    const auto& t = moder::builtinWavetable(moder::Waveform::Saw).frames.front();

    for (double fs : {44100.0, 48000.0, 88200.0, 96000.0}) {
        const double ratio = moder::BandlimitedTable::aliasFreeRatio(fs);
        double worstTopHz = 1e9;
        for (double f = 20.0; f < 12000.0; f *= 1.01) {
            const auto& lvl = t.level(t.levelFor(f / fs, ratio));
            const double topHz = lvl.harmonics * f;
            // Any partial past Nyquist must fold to >= 20 kHz.
            const double folded = topHz > fs / 2 ? fs - topHz : fs; // fs == "didn't fold"
            CHECK(folded >= 20000.0 - 1e-6, "fs %g f %g: top partial %g Hz folds to %g Hz", fs, f, topHz, folded);
            // Top-end check only where partial spacing is fine enough for it to be meaningful.
            if (f <= 1000.0)
                worstTopHz = std::min(worstTopHz, std::min(topHz, fs / 2));
        }
        std::printf("  fs %6.0f: lowest in-band top partial across notes = %.0f Hz\n", fs, worstTopHz);
        CHECK(worstTopHz > 18000.0, "fs %g: top end drops to %g Hz", fs, worstTopHz);
    }
}

// 7-term Blackman-Harris window: sidelobes ~ -180 dB, so leakage doesn't mask the measurement.
std::vector<double> blackmanHarris7(int n) {
    static constexpr double a[] = {0.27105140069342, 0.43329793923448, 0.21812299954311, 0.06592544638803,
                                   0.01081174209837, 0.00077658482522, 0.00001388721735};
    std::vector<double> w(n);
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        for (int k = 0; k < 7; ++k)
            s += (k % 2 ? -1.0 : 1.0) * a[k] * std::cos(2.0 * std::numbers::pi * k * i / n);
        w[i] = s;
    }
    return w;
}

// Worst spurious (non-harmonic) component in [20 Hz, 20 kHz], in dB relative to the strongest bin.
double worstSpuriousDb(const std::vector<float>& signal, double fs, double f0) {
    const int n = static_cast<int>(signal.size());
    const auto w = blackmanHarris7(n);
    std::vector<cd> bins(n);
    for (int i = 0; i < n; ++i)
        bins[i] = signal[i] * w[i];
    moder::Fft(n).forward(bins.data());

    std::vector<double> mag(n / 2);
    double ref = 0.0;
    for (int k = 0; k < n / 2; ++k) {
        mag[k] = std::abs(bins[k]);
        ref = std::max(ref, mag[k]);
    }

    const double binHz = fs / n;
    const int guard = 10; // main lobe of BH7 is +-7 bins
    std::vector<bool> isHarmonic(n / 2, false);
    for (double hf = f0; hf < fs / 2; hf += f0) {
        const int c = static_cast<int>(std::lround(hf / binHz));
        for (int k = std::max(0, c - guard); k <= std::min(n / 2 - 1, c + guard); ++k)
            isHarmonic[k] = true;
    }

    double worst = 0.0;
    for (int k = static_cast<int>(20.0 / binHz); k < static_cast<int>(20000.0 / binHz) && k < n / 2; ++k)
        if (!isHarmonic[k])
            worst = std::max(worst, mag[k]);
    return 20.0 * std::log10(std::max(worst, 1e-30) / ref);
}

void testRenderedAliasing() {
    std::puts("rendered output: spurious components in 20 Hz..20 kHz");
    const int n = 1 << 16;

    for (auto shape : {moder::Waveform::Saw, moder::Waveform::Square, moder::Waveform::Triangle}) {
        moder::SlotRamps slots{};
        slots[0] = constantSlot(&moder::builtinWavetable(shape), 1.0f);

        for (double fs : {44100.0, 48000.0}) {
            for (double f0 : {55.0, 261.63, 1046.5, 3520.0, 7902.1}) {
                const auto out = renderSlots(slots, fs, f0, n);
                const double db = worstSpuriousDb(out, fs, f0);
                std::printf("  %-8s fs %6.0f  f0 %7.1f Hz: worst spur %7.1f dB\n",
                            moder::builtinWavetable(shape).name.c_str(), fs, f0, db);
                CHECK(db < -100.0, "too much aliasing: %g dB", db);
            }
        }
    }
}

void testWavAndAkwf() {
    std::puts("wav reader + AKWF single cycles / folders");
    std::string err;
    const auto mono = moder::readWav(akwfDir / "AKWF_0001" / "AKWF_0001.wav", &err);
    CHECK(mono.has_value(), "read failed: %s", err.c_str());
    if (mono) {
        CHECK(mono->samples.size() == 600, "frames %zu", mono->samples.size());
        CHECK(mono->numChannels == 1, "channels %d", mono->numChannels);
        const float peak = *std::max_element(mono->samples.begin(), mono->samples.end(),
                                             [](float a, float b) { return std::abs(a) < std::abs(b); });
        CHECK(std::abs(peak) > 0.1f && std::abs(peak) <= 1.0f, "peak %g", double(peak));
    }

    const auto stereo = moder::readWav(akwfDir / "AKWF_stereo" / "AKWF_stereo_0043.wav", &err);
    CHECK(stereo && stereo->numChannels == 2 && stereo->samples.size() == 600, "stereo read: %s", err.c_str());

    const auto single = moder::loadSingleCycle(akwfDir / "AKWF_0001" / "AKWF_0001.wav", &err);
    CHECK(single && single->numFrames() == 1, "single cycle: %s", err.c_str());
    if (single)
        CHECK(single->frames[0].maxHarmonics() == 299, "600-sample cycle -> %d partials", single->frames[0].maxHarmonics());

    const auto folder = moder::loadWavetable(akwfDir / "AKWF_0001", &err);
    CHECK(folder && folder->numFrames() == 100, "folder wavetable: %s, %d frames", err.c_str(), folder ? folder->numFrames() : 0);

    // Loaded waveforms are band-limited too.
    if (single) {
        moder::SlotRamps slots{};
        slots[0] = constantSlot(single.get(), 1.0f);
        const double db = worstSpuriousDb(renderSlots(slots, 48000.0, 1046.5, 1 << 16), 48000.0, 1046.5);
        std::printf("  AKWF_0001 at 1046.5 Hz: worst spur %.1f dB\n", db);
        CHECK(db < -100.0, "aliasing %g dB", db);
    }

    // A 2048 x N file without a clm chunk splits into N frames.
    const fs::path tmp = fs::temp_directory_path() / "moder_test_wt.wav";
    {
        const int frames = 4, size = 2048;
        std::vector<std::int16_t> pcm(frames * size);
        for (int f = 0; f < frames; ++f)
            for (int i = 0; i < size; ++i)
                pcm[f * size + i] = static_cast<std::int16_t>(30000 * std::sin(2.0 * std::numbers::pi * (f + 1) * i / size));
        std::FILE* fp = std::fopen(tmp.string().c_str(), "wb");
        auto w32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, fp); };
        auto w16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, fp); };
        const auto dataBytes = static_cast<std::uint32_t>(pcm.size() * 2);
        std::fwrite("RIFF", 1, 4, fp); w32(36 + dataBytes); std::fwrite("WAVE", 1, 4, fp);
        std::fwrite("fmt ", 1, 4, fp); w32(16); w16(1); w16(1); w32(44100); w32(88200); w16(2); w16(16);
        std::fwrite("data", 1, 4, fp); w32(dataBytes); std::fwrite(pcm.data(), 2, pcm.size(), fp);
        std::fclose(fp);
    }
    const auto multi = moder::loadWavetable(tmp, &err);
    CHECK(multi && multi->numFrames() == 4, "multi-frame file: %s", err.c_str());
    if (multi) {
        // Frame f is partial f+1: check frame 2 carries partial 3.
        const auto& lvl = multi->frames[2].level(0);
        const float atQuarter = lvl.read(1.0 / 12.0); // sin(2π*3/12) = 1
        CHECK(std::abs(atQuarter - 1.0f) < 1e-3f, "frame 2 value %g", double(atQuarter));
    }
    fs::remove(tmp);
}

void testSlotsShareOnePhase() {
    std::puts("8 slots share one phase accumulator");
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const auto& sq = moder::builtinWavetable(moder::Waveform::Square);
    const int n = 4096;

    // Same table split across all 8 slots == one slot at full level, sample for sample.
    moder::SlotRamps one{}, eight{};
    one[0] = constantSlot(&saw, 1.0f);
    for (auto& s : eight)
        s = constantSlot(&saw, 1.0f / 8.0f);
    const auto a = renderSlots(one, 48000.0, 333.3, n);
    const auto b = renderSlots(eight, 48000.0, 333.3, n);
    float err = 0.0f;
    for (int i = 0; i < n; ++i)
        err = std::max(err, std::abs(a[i] - b[i]));
    CHECK(err < 1e-5f, "8x1/8 vs 1x1 max diff %g", double(err));

    // Saw in slot 1 + square in slot 8 == sum of each rendered alone.
    moder::SlotRamps mix{}, s1{}, s8{};
    mix[0] = s1[0] = constantSlot(&saw, 0.7f);
    mix[7] = s8[7] = constantSlot(&sq, 0.3f);
    const auto m = renderSlots(mix, 48000.0, 1234.5, n);
    const auto x = renderSlots(s1, 48000.0, 1234.5, n);
    const auto y = renderSlots(s8, 48000.0, 1234.5, n);
    err = 0.0f;
    for (int i = 0; i < n; ++i)
        err = std::max(err, std::abs(m[i] - (x[i] + y[i])));
    CHECK(err < 1e-5f, "mix vs sum max diff %g", double(err));
}

void testFrameIndexMorph() {
    std::puts("wavetable index selects / morphs frames");
    std::vector<std::vector<float>> cycles(3, std::vector<float>(2048));
    for (int f = 0; f < 3; ++f)
        for (int i = 0; i < 2048; ++i)
            cycles[f][i] = static_cast<float>(std::sin(2.0 * std::numbers::pi * (f + 1) * i / 2048.0));
    const auto wt = moder::makeWavetable("test", cycles);

    const double ph = 1.0 / 12.0; // partial 1: 0.5, partial 2: 0.866, partial 3: 1.0
    for (auto [index, expected] : {std::pair{0.0f, 0.5f}, {0.5f, 0.866025f}, {1.0f, 1.0f}, {0.25f, 0.683013f}}) {
        moder::SlotRamps slots{};
        slots[0] = constantSlot(wt.get(), 1.0f, index);
        slots[0].phaseStart = slots[0].phaseEnd = static_cast<float>(ph);
        moder::SlotOscillator osc;
        osc.prepare(48000.0, 1);
        osc.setFrequency(10.0); // low: full-band level
        float out = 0.0f, outR = 0.0f;
        osc.render(&out, &outR, 1, slots);
        CHECK(std::abs(out - expected) < 1e-3f, "index %g: %g, expected %g", double(index), double(out), double(expected));
    }
}

void testSlotOctavePhasePulse() {
    std::puts("slot octave / phase / pulse width");
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const auto& sine = moder::builtinWavetable(moder::Waveform::Sine);
    const int n = 8192;

    // Octave +1 at f == octave 0 at 2f; octave -2 at f == octave 0 at f/4 (sample-locked).
    for (auto [oct, mul] : {std::pair{1, 2.0}, {-2, 0.25}, {3, 8.0}, {-4, 1.0 / 16.0}}) {
        moder::SlotRamps a{}, b{};
        a[0] = constantSlot(&saw, 1.0f);
        a[0].octave = oct;
        b[0] = constantSlot(&saw, 1.0f);
        const float err = maxDiff(renderSlots(a, 48000.0, 220.0, n), renderSlots(b, 48000.0, 220.0 * mul, n));
        CHECK(err < 1e-4f, "octave %d: max diff %g", oct, double(err));
    }

    // Phase is in the slot's own cycle: sine at phase 0.25 starts at 1, at octave -1 too.
    for (int oct : {0, -1, 2}) {
        moder::SlotRamps s{};
        s[0] = constantSlot(&sine, 1.0f);
        s[0].octave = oct;
        s[0].phaseStart = s[0].phaseEnd = 0.25f;
        const auto out = renderSlots(s, 48000.0, 100.0, 4);
        CHECK(std::abs(out[0] - 1.0f) < 1e-3f, "octave %d phase 0.25: first sample %g", oct, double(out[0]));
    }

    // The lowest octave repeats exactly over one super-cycle (no drift between octaves).
    {
        moder::SlotRamps s{};
        s[0] = constantSlot(&sine, 1.0f);
        s[0].octave = -4;
        const double hz = 48000.0 / 64.0; // 64 samples per base cycle -> super-cycle = 1024 samples
        const auto out = renderSlots(s, 48000.0, hz, 2048);
        CHECK(maxDiff(std::vector<float>(out.begin(), out.begin() + 1024), std::vector<float>(out.begin() + 1024, out.end())) < 1e-4f,
              "octave -4 not periodic over the super-cycle");
    }

    // Semitones are exact just ratios: slot at N semitones == octave 0 at f * ratio (sample-locked), and every
    // slot repeats exactly over the super-cycle, so the wrap never clicks or drifts against the others.
    for (int semi = 0; semi < moder::kNumSlotSemitones; ++semi) {
        const double ratio = moder::kJustRatios[static_cast<size_t>(semi)];
        moder::SlotRamps a{}, b{};
        a[0] = constantSlot(&saw, 1.0f);
        a[0].semitones = semi;
        b[0] = constantSlot(&saw, 1.0f);
        const float err = maxDiff(renderSlots(a, 48000.0, 220.0, n), renderSlots(b, 48000.0, 220.0 * ratio, n));
        CHECK(err < 1e-4f, "semitones %d: max diff %g", semi, double(err));

        moder::SlotRamps s{};
        s[0] = constantSlot(&sine, 1.0f);
        s[0].semitones = semi;
        s[0].octave = -4;
        const int period = 64 * static_cast<int>(moder::SlotOscillator::kSuperCycle); // 64 samples per base cycle
        const auto out = renderSlots(s, 48000.0, 48000.0 / 64.0, 2 * period);
        CHECK(maxDiff(std::vector<float>(out.begin(), out.begin() + period), std::vector<float>(out.begin() + period, out.end())) < 1e-4f,
              "semitones %d not periodic over the super-cycle", semi);
    }

    // Pulse: duty cycle follows the width, zero mean, alias-free.
    for (float w : {0.1f, 0.25f, 0.5f, 0.8f}) {
        moder::SlotRamps s{};
        s[0] = constantSlot(&saw, 1.0f);
        s[0].widthStart = s[0].widthEnd = w;
        const double hz = 48000.0 / 480.0; // 100 Hz, exact 480-sample period
        const auto out = renderSlots(s, 48000.0, hz, 48000);
        int high = 0;
        double sum = 0.0;
        for (float v : out) {
            high += v > 0.0f;
            sum += v;
        }
        const double duty = static_cast<double>(high) / static_cast<double>(out.size());
        // saw(p) - saw(p + w) is high for p in [1 - w, 1): duty == w
        CHECK(std::abs(duty - w) < 0.01, "width %g: duty %g", double(w), duty);
        CHECK(std::abs(sum / static_cast<double>(out.size())) < 1e-3, "width %g: dc %g", double(w), sum / out.size());
    }
    for (double f0 : {261.63, 3520.0}) {
        moder::SlotRamps s{};
        s[0] = constantSlot(&saw, 1.0f);
        s[0].widthStart = s[0].widthEnd = 0.3f;
        const double db = worstSpuriousDb(renderSlots(s, 48000.0, f0, 1 << 16), 48000.0, f0);
        std::printf("  pulse 30%% f0 %7.1f Hz: worst spur %7.1f dB\n", f0, db);
        CHECK(db < -100.0, "pulse aliasing %g dB", db);
    }
}

void testUnison() {
    std::puts("slot unison");
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const int n = 8192;

    moder::SlotRamps one{};
    one[0] = constantSlot(&saw, 1.0f);
    const auto ref = renderStereo(one, 48000.0, 220.0, n);
    CHECK(maxDiff(ref.l, ref.r) == 0.0f, "unison 1 is not centred");

    // Odd voice count with blend 0 == no unison (centre voice exactly on the shared phase).
    moder::SlotRamps three = one;
    three[0].unison = 3;
    three[0].detuneCents = 30.0f;
    three[0].blend = 0.0f;
    three[0].spread = 1.0f;
    const auto t = renderStereo(three, 48000.0, 220.0, n);
    CHECK(maxDiff(t.l, ref.l) < 1e-6f && maxDiff(t.r, ref.r) < 1e-6f, "unison 3 blend 0 differs from unison 1");

    // Full blend: different from a single voice; spread 0 -> mono, spread 1 -> stereo.
    moder::SlotRamps seven = one;
    seven[0].unison = 7;
    seven[0].detuneCents = 25.0f;
    seven[0].blend = 1.0f;
    seven[0].spread = 0.0f;
    const auto mono = renderStereo(seven, 48000.0, 220.0, n);
    CHECK(maxDiff(mono.l, mono.r) < 1e-6f, "spread 0 but L != R");
    CHECK(maxDiff(mono.l, ref.l) > 0.05f, "unison had no effect");
    seven[0].spread = 1.0f;
    const auto wide = renderStereo(seven, 48000.0, 220.0, n);
    CHECK(maxDiff(wide.l, wide.r) > 0.05f, "spread 1 but L == R");

    // Power normalised: RMS stays in the same ballpark as one voice, never explodes.
    auto rms = [](const std::vector<float>& v) {
        double s = 0.0;
        for (float x : v)
            s += double(x) * x;
        return std::sqrt(s / double(v.size()));
    };
    seven[0].unison = moder::kMaxUnison;
    const auto many = renderStereo(seven, 48000.0, 220.0, n);
    const double ratio = rms(many.l) / rms(ref.l);
    CHECK(ratio > 0.4 && ratio < 1.5, "16-voice rms ratio %g", ratio);

    // Detuned voices stay band-limited: highest voice picks the mip level.
    moder::SlotRamps hi = one;
    hi[0].unison = 5;
    hi[0].detuneCents = 100.0f;
    const auto h = renderStereo(hi, 44100.0, 7902.1, 1 << 16);
    float peak = 0.0f;
    for (float v : h.l)
        peak = std::max(peak, std::abs(v));
    CHECK(std::isfinite(peak) && peak < 4.0f, "high unison peak %g", double(peak));
}

void testSlotPan() {
    std::puts("slot pan");
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const int n = 4096;
    moder::SlotRamps c{};
    c[0] = constantSlot(&saw, 1.0f);
    const auto centre = renderStereo(c, 48000.0, 220.0, n);

    auto panned = [&](float pan) {
        moder::SlotRamps s = c;
        s[0].panStart = s[0].panEnd = pan;
        return renderStereo(s, 48000.0, 220.0, n);
    };
    const auto left = panned(-1.0f), right = panned(1.0f), half = panned(0.5f);
    float peakR = 0.0f, peakL = 0.0f;
    for (int i = 0; i < n; ++i) {
        peakR = std::max(peakR, std::abs(left.r[static_cast<size_t>(i)]));
        peakL = std::max(peakL, std::abs(right.l[static_cast<size_t>(i)]));
    }
    CHECK(peakR == 0.0f && peakL == 0.0f, "hard pan leaks: %g / %g", double(peakR), double(peakL));
    // Equal power: L^2 + R^2 is the same at any pan position (2x the mono signal's power).
    float err = 0.0f;
    for (size_t i = 0; i < static_cast<size_t>(n); ++i) {
        const float ref = 2.0f * centre.l[i] * centre.l[i];
        err = std::max(err, std::abs(half.l[i] * half.l[i] + half.r[i] * half.r[i] - ref));
        err = std::max(err, std::abs(left.l[i] * left.l[i] - ref));
    }
    CHECK(err < 1e-4f, "pan is not equal power: %g", double(err));

    // Two slots panned apart: each side only carries its own slot.
    const auto& sine = moder::builtinWavetable(moder::Waveform::Sine);
    moder::SlotRamps two{};
    two[0] = constantSlot(&saw, 1.0f);
    two[0].panStart = two[0].panEnd = -1.0f;
    two[1] = constantSlot(&sine, 1.0f);
    two[1].panStart = two[1].panEnd = 1.0f;
    moder::SlotRamps sineOnly{};
    sineOnly[0] = constantSlot(&sine, 1.0f);
    const auto t = renderStereo(two, 48000.0, 220.0, n);
    const auto so = renderStereo(sineOnly, 48000.0, 220.0, n);
    std::vector<float> sineR(so.r.size());
    for (size_t i = 0; i < sineR.size(); ++i)
        sineR[i] = so.r[i] * std::sqrt(2.0f);
    CHECK(maxDiff(t.r, sineR) < 1e-5f, "right side is not just the sine slot");
}

void testAnalogModels() {
    std::puts("analog models (Mini D, Curtis, SSM, SEM, Juno)");
    const auto t0 = std::chrono::steady_clock::now();
    moder::warmAnalogTables();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  built all model tables in %.0f ms\n", ms);

    using moder::AnalogModel;
    using moder::AnalogShape;
    CHECK(moder::analogTable(AnalogModel::Ideal, AnalogShape::Saw) == nullptr, "ideal should use the built-ins");

    auto rms = [](const std::vector<float>& v) {
        double s = 0.0;
        for (float x : v)
            s += double(x) * x;
        return std::sqrt(s / double(v.size()));
    };
    const std::pair<AnalogShape, moder::Waveform> shapes[] = {{AnalogShape::Saw, moder::Waveform::Saw},
                                                               {AnalogShape::Triangle, moder::Waveform::Triangle},
                                                               {AnalogShape::Sine, moder::Waveform::Sine}};
    for (int m = 1; m < static_cast<int>(AnalogModel::Count); ++m) {
        const auto model = static_cast<AnalogModel>(m);
        for (auto [shape, ideal] : shapes) {
            const auto* t = moder::analogTable(model, shape);
            CHECK(t != nullptr && t->bands.size() == moder::AnalogTable::kBands, "model %d shape %d missing", m, int(shape));
            if (t == nullptr)
                continue;
            moder::SlotRamps a{}, i{};
            a[0] = constantSlot(&moder::builtinWavetable(ideal), 1.0f);
            a[0].analog = t;
            i[0] = constantSlot(&moder::builtinWavetable(ideal), 1.0f);

            // Loudness matched to the ideal shape at the reference pitch
            const double db = 20.0 * std::log10(rms(renderSlots(a, 48000.0, 110.0, 1 << 14)) / rms(renderSlots(i, 48000.0, 110.0, 1 << 14)));
            CHECK(std::abs(db) < 0.5, "%s shape %d: %.2f dB vs ideal", t->name.c_str(), int(shape), db);

            // Still alias-free (bands crossfade, each at its own mip level)
            double worst = -300.0;
            for (double f0 : {55.0, 466.2, 2093.0, 7040.0})
                worst = std::max(worst, worstSpuriousDb(renderSlots(a, 44100.0, f0, 1 << 16), 44100.0, f0));
            std::printf("  %-12s %-8s worst spur %7.1f dB\n", t->name.c_str(),
                        moder::builtinWavetable(ideal).name.c_str(), worst);
            CHECK(worst < -100.0, "%s aliasing %g dB", t->name.c_str(), worst);
        }

        // Character: the model's saw differs from the ideal one, and its shape changes with pitch
        const auto* saw = moder::analogTable(model, AnalogShape::Saw);
        float diff = 0.0f, pitchDiff = 0.0f;
        for (int k = 0; k < 256; ++k) {
            const double ph = (k + 0.5) / 256.0;
            const float ideal = moder::builtinWavetable(moder::Waveform::Saw).frames[0].level(0).read(ph);
            diff = std::max(diff, std::abs(saw->readFullBand(110.0, ph) - ideal));
            pitchDiff = std::max(pitchDiff, std::abs(saw->readFullBand(55.0, ph) - saw->readFullBand(3520.0, ph)));
        }
        CHECK(diff > 0.02f, "%s saw is ideal (%g)", saw->name.c_str(), double(diff));
        CHECK(pitchDiff > 0.02f, "%s saw does not change with pitch (%g)", saw->name.c_str(), double(pitchDiff));

        // Pulse through the model: duty still follows the width
        moder::SlotRamps p{};
        p[0] = constantSlot(&moder::builtinWavetable(moder::Waveform::Saw), 1.0f);
        p[0].analog = moder::analogTable(model, AnalogShape::PulseSaw);
        p[0].widthStart = p[0].widthEnd = 0.25f;
        const auto out = renderSlots(p, 48000.0, 100.0, 48000);
        double mean = 0.0;
        for (float v : out)
            mean += v;
        mean /= double(out.size());
        int high = 0;
        for (float v : out)
            high += v > mean;
        const double duty = double(high) / double(out.size());
        CHECK(std::abs(duty - 0.25) < 0.02, "%s pulse duty %g", saw->name.c_str(), duty);
    }
}

void testUnisonStack() {
    std::puts("unison stack / assign / detune curve / phase random");
    using namespace moder;

    // Layouts
    auto semis = [](UnisonSettings u) {
        std::array<UnisonVoice, kMaxUnison> l;
        const int n = layoutUnison(u, l);
        std::vector<int> out;
        for (int k = 0; k < n; ++k)
            out.push_back(l[static_cast<size_t>(k)].semitones);
        return out;
    };
    UnisonSettings u;
    u.voices = 3;
    u.stack = 1;
    CHECK((semis(u) == std::vector<int>{12, 0, 12}), "3 voices, +1 oct outward");
    u.voices = 5;
    u.stack = 2;
    CHECK((semis(u) == std::vector<int>{24, 12, 0, 12, 24}), "5 voices, +2 oct outward");
    u.direction = StackDirection::Down;
    CHECK((semis(u) == std::vector<int>{-24, -12, 0, -12, -24}), "5 voices, 2 oct down");
    u.direction = StackDirection::Centered;
    u.stack = 1;
    u.assign = StackAssign::LowToHigh;
    CHECK((semis(u) == std::vector<int>{-12, -12, 0, 12, 12}), "centred low > high");
    u.assign = StackAssign::Alternate;
    u.direction = StackDirection::Up;
    u.stack = 2;
    {
        const auto a = semis(u);
        CHECK((a == std::vector<int>{0, 12, 24, 0, 12}), "alternate cycles left to right");
    }
    u.voices = 2;
    u.stack = 1;
    u.assign = StackAssign::Outward;
    CHECK((semis(u) == std::vector<int>{0, 12}), "2 voices still stack");
    u.interval = StackInterval::Major;
    u.voices = 7;
    u.stack = 2;
    CHECK((semis(u) == std::vector<int>{7, 4, 4, 0, 4, 4, 7}), "major chord stack");

    // Every stack pitch always sounds, even with fewer unison voices than pitches
    {
        UnisonSettings one;
        one.stack = 2; // unison 1: note + 1 and 2 octaves up, no detune
        one.detuneCents = 30.0f;
        const auto v = semis(one);
        CHECK(v.size() == 3 && std::count(v.begin(), v.end(), 0) == 1 && std::count(v.begin(), v.end(), 12) == 1 &&
                  std::count(v.begin(), v.end(), 24) == 1, "unison 1 + stack 2: %zu voices", v.size());
        std::array<UnisonVoice, kMaxUnison> l;
        layoutUnison(one, l);
        CHECK(l[0].detuneCents == 0.0f && l[1].detuneCents == 0.0f && l[2].detuneCents == 0.0f, "unison 1 stack detuned");

        for (int dir = 0; dir < 3; ++dir)
            for (int assign = 0; assign < 4; ++assign)
                for (int voices : {1, 2, 3, 4, 5, 8, 16})
                    for (int stack = 1; stack <= kMaxStack; ++stack) {
                        UnisonSettings x;
                        x.voices = voices;
                        x.stack = stack;
                        x.direction = static_cast<StackDirection>(dir);
                        x.assign = static_cast<StackAssign>(assign);
                        std::array<int, 2 * kMaxStack + 1> deg{};
                        const int m = stackDegrees(x, deg);
                        const auto got = semis(x);
                        for (int i = 0; i < m; ++i)
                            CHECK(std::count(got.begin(), got.end(), deg[static_cast<size_t>(i)]) > 0,
                                  "dir %d assign %d voices %d stack %d: pitch %d never plays", dir, assign, voices, stack,
                                  deg[static_cast<size_t>(i)]);
                    }
    }

    // Detune curves: a voice halfway out gets pos * detune (linear), less (super), more (inverse)
    auto halfway = [](DetuneCurve c) {
        UnisonSettings x;
        x.voices = 5;
        x.detuneCents = 20.0f;
        x.curve = c;
        std::array<UnisonVoice, kMaxUnison> l;
        layoutUnison(x, l);
        return l[3].detuneCents; // pos +0.5
    };
    CHECK(std::abs(halfway(DetuneCurve::Linear) - 10.0f) < 1e-4f, "linear %g", double(halfway(DetuneCurve::Linear)));
    CHECK(std::abs(halfway(DetuneCurve::Super) - 5.0f) < 1e-4f, "super %g", double(halfway(DetuneCurve::Super)));
    CHECK(halfway(DetuneCurve::Inverse) > 14.0f, "inverse %g", double(halfway(DetuneCurve::Inverse)));

    // Rendering: 5 voices, 2 octaves up outward, no detune, phases locked == separate slots at f, 2f, 4f.
    const auto& saw = builtinWavetable(Waveform::Saw);
    const int n = 1 << 14;
    SlotRamps stacked{};
    stacked[0] = constantSlot(&saw, 1.0f);
    stacked[0].unison = 5;
    stacked[0].stack = 2;
    stacked[0].phaseRand = 0.0f;
    const float g = 1.0f / std::sqrt(5.0f);
    SlotRamps separate{};
    for (int o = 0; o < 3; ++o) {
        separate[static_cast<size_t>(o)] = constantSlot(&saw, o == 0 ? g : 2.0f * g);
        separate[static_cast<size_t>(o)].octave = o;
    }
    for (double f0 : {110.0, 1760.0}) {
        const float err = maxDiff(renderSlots(stacked, 48000.0, f0, n), renderSlots(separate, 48000.0, f0, n));
        CHECK(err < 1e-4f, "stack at %g Hz vs separate slots: %g", f0, double(err));
    }
    // ... and stays alias-free with each voice at its own mip level
    stacked[0].stack = 4; // up to +48
    const double db = worstSpuriousDb(renderSlots(stacked, 44100.0, 220.0, 1 << 16), 44100.0, 220.0);
    std::printf("  4-octave stack at 220 Hz: worst spur %.1f dB\n", db);
    // 5 voices summed (two at double weight): the ~-101 dB per-table interpolation floor adds up to ~-100.
    CHECK(db < -95.0, "stack aliasing %g dB", db);

    // Phase random: 0 -> every note starts identically, 1 -> notes differ
    auto twoNotes = [&](float rand) {
        SlotRamps r{};
        r[0] = constantSlot(&saw, 1.0f);
        r[0].unison = 4;
        r[0].detuneCents = 15.0f;
        r[0].phaseRand = rand;
        SlotOscillator osc;
        osc.prepare(48000.0, 512);
        osc.setFrequency(220.0);
        std::vector<float> a(512, 0.0f), b(512, 0.0f), ar(512, 0.0f), br(512, 0.0f);
        osc.resetPhase();
        osc.render(a.data(), ar.data(), 512, r);
        osc.resetPhase();
        osc.render(b.data(), br.data(), 512, r);
        return maxDiff(a, b);
    };
    CHECK(twoNotes(0.0f) < 1e-6f, "phase rand 0 but notes differ");
    CHECK(twoNotes(1.0f) > 0.05f, "phase rand 1 but notes identical");
}

void testEnvelope() {
    std::puts("ahdsr");
    using Stage = moder::AhdsrEnvelope::Stage;
    const double fs = 48000.0;
    moder::AhdsrEnvelope env;
    env.prepare(fs);
    moder::AhdsrEnvelope::Parameters p;
    p.attack = 0.01f;
    p.hold = 0.02f;
    p.decay = 0.1f;
    p.sustain = 0.5f;
    p.release = 0.2f;
    env.setParameters(p);

    auto runStage = [&](Stage s) {
        int count = 0;
        while (env.stage() == s && count < 10'000'000) {
            env.process();
            ++count;
        }
        return count;
    };

    env.noteOn();
    const int attack = runStage(Stage::Attack);
    CHECK(std::abs(attack - 480) <= 1, "attack %d samples, expected 480", attack);
    CHECK(env.level() == 1.0f, "level after attack %g", double(env.level()));
    const int hold = runStage(Stage::Hold);
    CHECK(std::abs(hold - 960) <= 1, "hold %d samples, expected 960", hold);
    const int decay = runStage(Stage::Decay);
    CHECK(std::abs(decay - 4800) <= 1, "decay %d samples, expected 4800", decay);
    CHECK(env.stage() == Stage::Sustain && env.level() == 0.5f, "sustain level %g", double(env.level()));

    for (int i = 0; i < 1000; ++i)
        env.process();
    env.noteOff();
    const int release = runStage(Stage::Release);
    CHECK(std::abs(release - 9600) <= 1, "release %d samples, expected 9600", release);
    CHECK(!env.isActive() && env.level() == 0.0f, "not idle after release");

    // Retrigger during release continues from the current level (no jump).
    env.noteOn();
    runStage(Stage::Attack);
    runStage(Stage::Hold);
    env.noteOff();
    for (int i = 0; i < 100; ++i)
        env.process();
    const float before = env.level();
    env.noteOn();
    const float after = env.process();
    CHECK(after >= before && after - before < 0.01f, "retrigger jumped from %g to %g", double(before), double(after));

    // Curves: positive attack curve rises faster early, ends at the same place.
    p.attackCurve = 0.8f;
    env.setParameters(p);
    env.reset();
    env.noteOn();
    for (int i = 0; i < 120; ++i) // 25% through the attack
        env.process();
    CHECK(env.level() > 0.4f, "curved attack at 25%%: %g", double(env.level()));

    // Zero times must not hang or blow up.
    env.setParameters({0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
    env.reset();
    env.noteOn();
    env.process();
    CHECK(env.level() == 1.0f, "instant attack level %g", double(env.level()));
    env.noteOff();
    env.process();
    CHECK(!env.isActive(), "instant release still active");
}

void testTuning() {
    std::puts("osc tuning: octave / step / fine");
    auto renderNote = [](int note, int octave, int semis, float cents) {
        moder::Synth synth;
        synth.prepare(48000.0, 512);
        moder::SynthParameters p;
        p.osc1.octave = octave;
        p.osc1.semitones = semis;
        p.osc1.fineCents = cents;
        p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
        synth.setParameters(p);
        synth.noteOn(note, 1.0f);
        std::vector<float> out(8192);
        float* ch[] = {out.data()};
        synth.render(ch, 1, 0, 8192);
        return out;
    };
    auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
        float err = 0.0f;
        for (size_t i = 0; i < a.size(); ++i)
            err = std::max(err, std::abs(a[i] - b[i]));
        return err;
    };
    CHECK(same(renderNote(48, 1, 0, 0.0f), renderNote(60, 0, 0, 0.0f)) < 1e-5f, "octave +1 != note +12");
    CHECK(same(renderNote(60, 0, 7, 0.0f), renderNote(67, 0, 0, 0.0f)) < 1e-5f, "step +7 != note +7");
    CHECK(same(renderNote(60, -1, 5, 0.0f), renderNote(53, 0, 0, 0.0f)) < 1e-5f, "oct -1 step +5 != note -7");
    CHECK(same(renderNote(60, 0, 0, 100.0f), renderNote(61, 0, 0, 0.0f)) < 1e-4f, "+100 ct != note +1");
    CHECK(same(renderNote(60, 0, 0, 30.0f), renderNote(60, 0, 0, 0.0f)) > 1e-2f, "fine had no effect");
}

void testSynthSmoke() {
    std::puts("synth smoke test");
    moder::Synth synth;
    synth.prepare(48000.0, 256);
    moder::SynthParameters p;
    p.env1 = {0.001f, 0.0f, 0.05f, 0.8f, 0.05f};
    synth.setParameters(p);

    std::vector<float> l(256), r(256);
    float* ch[] = {l.data(), r.data()};

    for (int note = 36; note < 36 + 20; ++note) // more notes than voices -> stealing
        synth.noteOn(note, 1.0f);
    CHECK(synth.activeVoiceCount() == moder::Synth::kMaxVoices, "active %d", synth.activeVoiceCount());

    float peak = 0.0f;
    bool finite = true;
    for (int b = 0; b < 100; ++b) {
        synth.render(ch, 2, 0, 256);
        for (int i = 0; i < 256; ++i) {
            finite = finite && std::isfinite(l[i]) && std::isfinite(r[i]);
            peak = std::max(peak, std::abs(l[i]));
        }
    }
    CHECK(finite, "non-finite or mismatched channels");
    CHECK(peak > 0.01f, "silent");

    synth.allNotesOff();
    for (int b = 0; b < 100; ++b)
        synth.render(ch, 2, 0, 256);
    CHECK(synth.activeVoiceCount() == 0, "voices still active after release: %d", synth.activeVoiceCount());

    // All slots off -> silence, but voices still run their envelopes.
    p.osc1.slots = {};
    synth.setParameters(p);
    synth.noteOn(60, 1.0f);
    for (int b = 0; b < 20; ++b) // let the slot level fade fully out
        synth.render(ch, 2, 0, 256);
    CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.0f; }), "no slots but output not silent");

    // Rendering more than the prepared block size must work (chunked internally).
    p = moder::SynthParameters{};
    synth.setParameters(p);
    std::vector<float> big(1000);
    float* bigCh[] = {big.data()};
    synth.noteOn(64, 1.0f);
    synth.render(bigCh, 1, 0, 1000);
    CHECK(std::any_of(big.begin(), big.end(), [](float v) { return v != 0.0f; }), "big block silent");
}

void testWarp() {
    std::puts("phase warps");
    using moder::WarpMode;
    auto warpPhase = [](WarpMode m, double p, float a) {
        return moder::PhaseCoeffs::make(m, a, 0.5f).apply(p, [](double) { return 0.0f; }, 0.0, 0.0);
    };
    for (int m = 0; m <= 5; ++m) {
        const auto mode = static_cast<WarpMode>(m);
        double prev = -1.0;
        for (int i = 0; i < 1000; ++i) {
            const double p = i / 1000.0;
            const double q = warpPhase(mode, p, 0.0f);
            CHECK(std::abs(q - p) < 1e-9, "mode %d amount 0 must be identity (p=%g q=%g)", m, p, q);
            for (float a : {0.3f, 1.0f}) {
                const double w = warpPhase(mode, p, a);
                CHECK(w >= 0.0 && w < 1.0, "mode %d out of range %g", m, w);
            }
            (void)prev;
        }
    }
    CHECK(std::abs(warpPhase(WarpMode::Sync, 0.3, 1.0f) - std::fmod(0.3 * 8.0, 1.0)) < 1e-9, "sync ratio 8");
    CHECK(warpPhase(WarpMode::BendUp, 0.5, 1.0f) < 0.5, "bend up dwells low");
    CHECK(std::abs(warpPhase(WarpMode::BendUp, 0.5, 1.0f) - 0.5 / 13.0) < 1e-9, "bend + at 100%% reaches q = 0.5/13 at the midpoint");
    CHECK(std::abs(moder::warpSlope(WarpMode::BendUp, 1.0f, 0.5f) - 25.0) < 1e-9, "bend slope at 100%%");
    CHECK(warpPhase(WarpMode::BendUp, 0.5, 0.3f) > warpPhase(WarpMode::BendUp, 0.5, 0.6f), "bend deepens with amount");
    CHECK(warpPhase(WarpMode::BendDown, 0.5, 1.0f) > 0.5, "bend down dwells high");
    CHECK(std::abs(warpPhase(WarpMode::Skew, 0.5 - 0.48, 1.0f) - 0.5) < 1e-9, "skew breakpoint");
}

moder::SlotRamp warpedSlot(const moder::Wavetable* t, moder::WarpMode mode, float amount, int oversample) {
    auto r = constantSlot(t, 1.0f);
    r.warpMode[0] = mode;
    r.warpStart[0] = r.warpEnd[0] = amount;
    r.oversample = oversample;
    return r;
}

void testWarpOversampling() {
    std::puts("warped slots: oversampling factors, alignment, stacking");
    using moder::WarpMode;
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const int n = 1 << 16;

    // Aliasing of hard sync at each oversampling factor (more is cleaner).
    for (double f0 : {261.63, 1046.5}) {
        double prev = 0.0;
        for (int os : {1, 2, 4, 8, 16}) {
            moder::SlotRamps slots{};
            slots[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, os);
            const double db = worstSpuriousDb(renderSlots(slots, 48000.0, f0, n), 48000.0, f0);
            std::printf("  sync 0.5 f0 %7.1f Hz  %2dx: worst spur %7.1f dB\n", f0, os, db);
            if (os > 1)
                CHECK(db < prev + 1.0, "%dx is not cleaner than the factor below (%g vs %g dB)", os, db, prev);
            prev = db;
        }
        moder::SlotRamps one{}, sixteen{};
        one[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, 1);
        sixteen[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, 16);
        CHECK(worstSpuriousDb(renderSlots(sixteen, 48000.0, f0, n), 48000.0, f0)
                  < worstSpuriousDb(renderSlots(one, 48000.0, f0, n), 48000.0, f0) - 25.0,
              "16x should be at least 25 dB cleaner than off");
    }

    // Identity warp must match the unwarped path at every factor (decimator delay cancelled in phase).
    for (int os : {2, 4, 8, 16}) {
        moder::SlotRamps plain{}, warped{};
        plain[0] = constantSlot(&saw, 1.0f);
        warped[0] = warpedSlot(&saw, WarpMode::Skew, 0.0f, os); // amount 0 = identity
        const int m = 8192;
        const auto a = renderSlots(plain, 48000.0, 440.0, m);
        const auto b = renderSlots(warped, 48000.0, 440.0, m);
        double err = 0.0;
        for (int i = 1024; i < m; ++i)
            err += (a[i] - b[i]) * (a[i] - b[i]);
        const double rms = std::sqrt(err / (m - 1024));
        std::printf("  identity warp %2dx: rms diff %.4f\n", os, rms);
        CHECK(rms < 0.02, "%dx warped slot not aligned with unwarped: rms %g", os, rms);
    }

    // Auto oversampling: rises with pitch and with the number of stages, stays within 1x..16x.
    {
        int prev = 0;
        for (double hz : {30.0, 65.0, 130.0, 262.0, 523.0, 1046.0, 4000.0}) {
            const int f = moder::autoOversample(hz, 1);
            std::printf("  auto @ %6.0f Hz: %2dx\n", hz, f);
            CHECK(f >= prev && f >= 1 && f <= 16 && (f & (f - 1)) == 0, "auto factor %d at %g Hz", f, hz);
            prev = f;
        }
        CHECK(moder::autoOversample(65.0, 1) == 1 && moder::autoOversample(1046.0, 1) == 16, "auto range");
        CHECK(moder::autoOversample(262.0, 4) > moder::autoOversample(262.0, 1), "more stages should need more oversampling");

        // Auto meets its target at the pitches it was calibrated on, and costs nothing extra to select.
        for (double f0 : {130.81, 261.63, 1046.5}) {
            moder::SlotRamps slots{};
            slots[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, 0);
            const double db = worstSpuriousDb(renderSlots(slots, 48000.0, f0, n), 48000.0, f0);
            std::printf("  sync 0.5 f0 %7.1f Hz auto: worst spur %7.1f dB\n", f0, db);
            // (the model assumes ~7 dB per doubling; the first doubling really gives ~5, hence the 2 dB slack)
            CHECK(db < moder::kAutoTargetDb + 2.0, "auto at %g Hz: %g dB misses the target", f0, db);
        }

        // Identity warp is aligned with the unwarped path under Auto too.
        moder::SlotRamps plain{}, warped{};
        plain[0] = constantSlot(&saw, 1.0f);
        warped[0] = warpedSlot(&saw, WarpMode::Skew, 0.0f, 0);
        const auto ra = renderSlots(plain, 48000.0, 440.0, 8192), rb = renderSlots(warped, 48000.0, 440.0, 8192);
        double err = 0.0;
        for (int i = 1024; i < 8192; ++i)
            err += (ra[i] - rb[i]) * (ra[i] - rb[i]);
        CHECK(std::sqrt(err / (8192 - 1024)) < 0.02, "auto identity warp misaligned");
    }

    // The auto factor is locked per note and only goes up: a glide down must not change it (no decimator resets).
    {
        moder::SlotOscillator osc;
        osc.prepare(48000.0, 512);
        osc.resetPhase();
        std::vector<float> l(512), r(512);
        bool finite = true;
        for (int chunk = 0; chunk < 60; ++chunk) {
            osc.setFrequency(chunk < 20 ? 2000.0 * std::exp2(-chunk * 0.3) : 60.0 + 5.0 * chunk); // glide from high to low, then up
            moder::SlotRamps slots{};
            slots[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, 0);
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            osc.render(l.data(), r.data(), 512, slots);
            for (float v : l)
                finite = finite && std::isfinite(v) && std::abs(v) < 4.0f;
        }
        CHECK(finite, "auto oversampling over a glide produced bad samples");
    }

    // Four stacked warps: finite and bounded, and the order of the stages matters.
    {
        moder::SlotRamps a{}, b{};
        a[0] = constantSlot(&saw, 1.0f);
        b[0] = a[0];
        a[0].oversample = b[0].oversample = 4;
        const WarpMode modesA[4] = {WarpMode::Sync, WarpMode::BendUp, WarpMode::Mirror, WarpMode::Skew};
        const WarpMode modesB[4] = {WarpMode::BendUp, WarpMode::Sync, WarpMode::Mirror, WarpMode::Skew};
        for (int i = 0; i < 4; ++i) {
            a[0].warpMode[i] = modesA[i];
            b[0].warpMode[i] = modesB[i];
            a[0].warpStart[i] = a[0].warpEnd[i] = b[0].warpStart[i] = b[0].warpEnd[i] = 0.4f;
        }
        const auto ra = renderSlots(a, 48000.0, 220.0, 8192);
        const auto rb = renderSlots(b, 48000.0, 220.0, 8192);
        bool finite = true;
        float peak = 0.0f;
        for (float v : ra) {
            finite = finite && std::isfinite(v);
            peak = std::max(peak, std::abs(v));
        }
        CHECK(finite && peak < 3.0f, "stacked warps: peak %g", double(peak));
        CHECK(maxDiff(ra, rb) > 0.1f, "stage order should change the sound");
    }

    // Changing the factor and ramping an amount between chunks must not blow up.
    {
        moder::SlotOscillator osc;
        osc.prepare(48000.0, 512);
        osc.setFrequency(330.0);
        std::vector<float> l(512), r(512);
        bool finite = true;
        int os = 2;
        for (int chunk = 0; chunk < 40; ++chunk) {
            moder::SlotRamps slots{};
            slots[0] = warpedSlot(&saw, WarpMode::Sync, 0.5f, os);
            slots[0].warpStart[0] = 0.1f + 0.02f * chunk;
            slots[0].warpEnd[0] = 0.1f + 0.02f * (chunk + 1);
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            osc.render(l.data(), r.data(), 512, slots);
            for (float v : l)
                finite = finite && std::isfinite(v) && std::abs(v) < 4.0f;
            if (chunk % 5 == 4)
                os = os == 16 ? 1 : os * 2; // cycle 2, 4, 8, 16, off, 2 ...
        }
        CHECK(finite, "factor change / amount ramp produced non-finite or huge samples");
    }
}


bool energy_ok(const moder::Harmonics& h) {
    double e = 0;
    for (size_t k = 1; k < h.size(); ++k) e += std::norm(h[k]);
    return e > 1e-6 && std::isfinite(e);
}

// Partial magnitudes (1..n) of the baked table's level 0.
std::vector<double> bakedMags(const moder::Wavetable& t, int n) {
    const auto& lv = t.frames[0].level(0);
    const auto h = moder::analyseCycle(lv.data.data() + 1, lv.size, n);
    std::vector<double> m(static_cast<size_t>(n) + 1, 0.0);
    for (int k = 1; k <= n && k < static_cast<int>(h.size()); ++k)
        m[static_cast<size_t>(k)] = 2.0 * std::abs(h[static_cast<size_t>(k)]);
    return m;
}

void testWarpModes() {
    std::puts("warp modes: finite, ADAA, cross-slot, spectral bakes");
    using moder::WarpMode;
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const auto& sine = moder::builtinWavetable(moder::Waveform::Sine);
    const int n = 1 << 14;

    // Every non-spectral, non-cross mode stays finite and bounded at several amounts and factors.
    for (int m = 1; m < static_cast<int>(WarpMode::Count); ++m) {
        const auto mode = static_cast<WarpMode>(m);
        if (moder::warpKind(mode) == moder::WarpKind::Spectral)
            continue;
        for (float a : {0.0f, 0.4f, 1.0f})
            for (int os : {1, 4}) {
                moder::SlotRamps slots{};
                slots[0] = warpedSlot(&saw, mode, a, os);
                slots[0].warpSecond[0] = 0.7f;
                slots[0].warpSrc[0] = 0; // invalid for cross-slot (not an earlier slot): must be ignored
                bool ok = true;
                for (float v : renderSlots(slots, 48000.0, 440.0, n))
                    ok = ok && std::isfinite(v) && std::abs(v) < 20.0f;
                CHECK(ok, "mode %d amount %g os %d not finite/bounded", m, a, os);
            }
    }

    // ADAA: a hard clip (near-square, 1/k harmonics) at 2093 Hz. Regression guard only (no naive reference): 1x measured -33 dB; naive would likely sit around
    // -25 dB; with it, aliasing is much lower, and oversampling cleans it further.
    {
        double db1 = 0, db4 = 0;
        for (int os : {1, 4}) {
            moder::SlotRamps slots{};
            slots[0] = warpedSlot(&sine, WarpMode::Clip, 1.0f, os);
            const double db = worstSpuriousDb(renderSlots(slots, 48000.0, 2093.0, 1 << 16), 48000.0, 2093.0);
            (os == 1 ? db1 : db4) = db;
        }
        std::printf("  clip 1.0 sine 2093 Hz: 1x %.1f dB, 4x %.1f dB\n", db1, db4);
        CHECK(db4 < db1 + 1.0, "4x clip is not cleaner than 1x");
        CHECK(db1 < -30.0, "clip at 1x too dirty (%g dB)", db1);
    }

    // Cross-slot: a silent source slot still modulates the target; invalid source is ignored.
    {
        moder::SlotRamps plain{}, fm{}, bad{};
        plain[1] = constantSlot(&sine, 1.0f);
        fm[0] = constantSlot(&sine, 0.0f); // source, silent
        fm[1] = warpedSlot(&sine, WarpMode::SlotFM, 0.6f, 1);
        fm[1].warpSrc[0] = 0;
        bad[1] = warpedSlot(&sine, WarpMode::SlotFM, 0.6f, 1);
        bad[1].warpSrc[0] = 1; // itself: invalid
        const auto a = renderSlots(plain, 48000.0, 220.0, n);
        const auto b = renderSlots(fm, 48000.0, 220.0, n);
        const auto c = renderSlots(bad, 48000.0, 220.0, n);
        CHECK(maxDiff(a, c) < 1e-4f, "invalid cross-slot source changed the sound");
        // source is a sine at same pitch: FM of sine by itself differs from plain sine
        CHECK(maxDiff(a, b) > 0.01f, "silent source slot did not modulate");
        bool fin = true;
        for (float v : b) fin = fin && std::isfinite(v);
        CHECK(fin, "cross-slot FM not finite");
    }

    // Spectral bakes.
    {
        moder::WarpStack ws{};
        auto bake = [&](WarpMode m, float a, float b) {
            ws.mode[0] = m; ws.amount[0] = a; ws.second[0] = b;
            return moder::bakeSpectral(saw, 0.0f, 0.0f, ws);
        };
        const auto base = bakedMags(*bake(WarpMode::Hollow, 0.0f, 0.5f), 32); // amount 0 = untouched
        const auto hol = bakedMags(*bake(WarpMode::Hollow, 1.0f, 0.2f), 32);   // b<0.5: even removed
        CHECK(hol[2] < 0.2 * base[2] && hol[4] < 0.2 * base[4], "Hollow did not remove even partials");
        CHECK(hol[3] > 0.8 * base[3], "Hollow damaged odd partials");
        const auto lo = bakedMags(*bake(WarpMode::Tilt, 0.1f, 0.5f), 32);
        const auto hi = bakedMags(*bake(WarpMode::Tilt, 0.9f, 0.5f), 32);
        CHECK(hi[16] / hi[1] > lo[16] / lo[1], "Tilt direction wrong");
        const auto scr = bakedMags(*bake(WarpMode::Scramble, 1.0f, 0.5f), 32);
        CHECK(std::abs(scr[5] / scr[1] - base[5] / base[1]) < 0.05 * base[5] / base[1] + 1e-4, "Scramble changed magnitudes");
        const auto fo = bakedMags(*bake(WarpMode::Formant, 0.2f, 0.5f), 32);
        double mx = 0;
        for (int k = 1; k <= 32; ++k) mx = std::max(mx, fo[(size_t) k] / std::max(base[(size_t) k], 1e-9));
        CHECK(mx > 1.5, "Formant did not boost anything (%g)", mx);
        const auto cb = bakedMags(*bake(WarpMode::Comb, 1.0f, 0.5f), 32);
        double minRatio = 1e9;
        for (int k = 1; k <= 32; ++k) minRatio = std::min(minRatio, cb[(size_t) k] / std::max(base[(size_t) k], 1e-9));
        CHECK(minRatio < 0.3, "Comb did not notch (%g)", minRatio);
    }
}


std::vector<double> magsOf(const moder::Harmonics& h, int n) {
    std::vector<double> m(static_cast<size_t>(n) + 1, 0.0);
    for (int k = 1; k <= n && k < static_cast<int>(h.size()); ++k)
        m[static_cast<size_t>(k)] = 2.0 * std::abs(h[static_cast<size_t>(k)]);
    return m;
}

void testSculpt() {
    std::puts("sculpt: moods, mutations, crossbreeding");
    using namespace moder;
    const auto& saw = moder::builtinWavetable(moder::Waveform::Saw);
    const auto base = cycleToHarmonics(sampleCycle(saw, 0.0f, 0.0f, kCustomCycleSize));
    const auto bm = magsOf(base, 40);
    CHECK(bm[1] > 0.5 && std::abs(bm[2] / bm[1] - 0.5) < 0.05, "analysis of a saw: h2/h1 = %g", bm[2] / bm[1]);

    // neutral moods change nothing
    {
        const auto same = applyMoods(base, Moods{});
        CHECK(magsOf(same, 40) == bm, "neutral moods must be the identity");
    }
    auto withMood = [&](int i, float v) {
        Moods m{};
        m[static_cast<size_t>(i)] = v;
        return magsOf(applyMoods(base, m), 40);
    };
    {
        const auto up = withMood(0, 1.0f), down = withMood(0, -1.0f);
        CHECK(up[20] / up[1] > down[20] / down[1] * 10.0, "BRIGHT does not tilt the spectrum");
        const auto hol = withMood(1, 1.0f);
        CHECK(hol[2] < 0.1 * bm[2] && hol[3] > 0.9 * bm[3], "HOLLOW + should thin even partials");
        const auto hol2 = withMood(1, -1.0f);
        CHECK(hol2[3] < 0.1 * bm[3] && hol2[2] > 0.9 * bm[2], "HOLLOW - should thin odd partials");
        const auto nas = withMood(4, 1.0f);
        CHECK(nas[8] / nas[1] > 3.0 * bm[8] / bm[1], "NASAL + should boost partial 8");
        const auto warm = withMood(3, 1.0f);
        CHECK(warm[30] / warm[1] < 0.2 * bm[30] / bm[1], "WARM + should soften the top");
        for (int i = 0; i < kNumMoods; ++i)
            for (float v : {-1.0f, 1.0f}) {
                Moods m{};
                m[static_cast<size_t>(i)] = v;
                const auto cyc = harmonicsToCycle(applyMoods(base, m));
                bool ok = true;
                float pk = 0;
                for (float x : cyc) { ok = ok && std::isfinite(x); pk = std::max(pk, std::abs(x)); }
                CHECK(ok && pk > 0.99f && pk < 1.01f, "mood %d at %g not finite/normalised (peak %g)", i, v, pk);
            }
        Moods all;
        all.fill(0.7f);
        CHECK(energy_ok(applyMoods(base, all)), "all moods at once collapsed the sound");
    }

    // mutations: deterministic per seed, different across seeds, never silent or non-finite
    {
        const auto m1 = mutate(base, 5, 0.5f), m1b = mutate(base, 5, 0.5f);
        CHECK(magsOf(m1, 60) == magsOf(m1b, 60), "mutate is not deterministic");
        int different = 0;
        for (std::uint32_t seed = 0; seed < 32; ++seed) {
            const auto c = harmonicsToCycle(mutate(base, seed, 0.6f));
            float pk = 0;
            bool ok = true;
            for (float x : c) { ok = ok && std::isfinite(x); pk = std::max(pk, std::abs(x)); }
            CHECK(ok && pk > 0.5f, "mutation %u silent or non-finite", seed);
            if (magsOf(mutate(base, seed, 0.6f), 60) != bm) ++different;
        }
        CHECK(different >= 28, "mutations rarely change anything (%d/32)", different);
        // wildness matters: stronger settings move further from the parent, on average
        auto dist = [&](float w) {
            double d = 0;
            for (std::uint32_t seed = 0; seed < 64; ++seed) {
                const auto a = harmonicsToCycle(base), b = harmonicsToCycle(mutate(base, seed, w));
                double e = 0;
                for (size_t i = 0; i < a.size(); ++i) e += (a[i] - b[i]) * (a[i] - b[i]);
                d += std::sqrt(e / a.size());
            }
            return d / 64;
        };
        const double lo = dist(0.1f), hi = dist(0.9f);
        std::printf("  mutation distance: wildness 0.1 -> %.3f, 0.9 -> %.3f\n", lo, hi);
        CHECK(hi > lo, "wild mutations are not further from the parent");
    }

    // pluck: at the middle of the string the even partials vanish; amount 0 is the identity
    {
        const auto mid = magsOf(pluck(base, 0.5f, 1.0f), 40);
        CHECK(mid[2] < 1e-6 * bm[2] + 1e-9 && mid[4] < 1e-6 && mid[1] > 0.9 * bm[1], "pluck at 0.5 should remove even partials");
        CHECK(magsOf(pluck(base, 0.3f, 0.0f), 40) == bm, "pluck amount 0 must be the identity");
    }

    // keyframe morph path: ends are the first and last key, the middle is a blend
    {
        const auto sq = cycleToHarmonics(sampleCycle(moder::builtinWavetable(moder::Waveform::Square), 0.0f, 0.0f, kCustomCycleSize));
        const auto path = morphPath({base, sq, base}, 9);
        CHECK(path.size() == 9, "path has %zu frames", path.size());
        CHECK(magsOf(path.front(), 40) == bm && magsOf(path.back(), 40) == bm, "path ends are not the first / last key");
        CHECK(magsOf(path[4], 40) == magsOf(sq, 40), "the middle of A>B>A is B");
        const auto tab = buildCustomTable(path);
        CHECK(tab && tab->numFrames() == 9, "custom table has the wrong frame count");
        moder::SlotRamps slots{};
        slots[0] = constantSlot(tab.get(), 1.0f, 0.5f);
        const auto out = renderSlots(slots, 48000.0, 220.0, 1 << 13);
        float pk = 0;
        bool fin = true;
        for (float v : out) { fin = fin && std::isfinite(v); pk = std::max(pk, std::abs(v)); }
        CHECK(fin && pk > 0.2f, "multi-frame custom table renders badly (peak %g)", pk);
    }

    // crossbreed + the engine can play a custom table
    {
        const auto tri = cycleToHarmonics(sampleCycle(moder::builtinWavetable(moder::Waveform::Square), 0.0f, 0.0f, kCustomCycleSize));
        const auto child = crossBreed(base, tri, 3);
        CHECK(energy_ok(child), "crossbreed is silent");
        const auto table = buildCustomTable(mutate(child, 9, 0.5f));
        moder::SlotRamps slots{};
        slots[0] = constantSlot(table.get(), 1.0f);
        const auto out = renderSlots(slots, 48000.0, 220.0, 1 << 14);
        float pk = 0;
        bool fin = true;
        for (float v : out) { fin = fin && std::isfinite(v); pk = std::max(pk, std::abs(v)); }
        CHECK(fin && pk > 0.2f && pk < 2.0f, "custom table renders badly (peak %g)", pk);
    }
}


moder::SlotRamp noiseSlot(moder::NoiseType type, float keyTrack, float tone = 0.0f) {
    auto r = constantSlot(&moder::builtinWavetable(moder::Waveform::Sine), 1.0f);
    r.noise = true;
    r.noiseType = type;
    r.noiseKeyTrack = keyTrack;
    r.noiseTone = tone;
    return r;
}

void testNoise() {
    std::puts("noise slot: fixed pitch, key tracking, determinism, all types");
    const int n = 1 << 14;
    const double fs = 48000.0;
    for (int t = 0; t < moder::kNumNoiseTypes; ++t) {
        const auto type = static_cast<moder::NoiseType>(t);
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(type, 0.0f);

        // sane and audible
        const auto a = renderSlots(slots, fs, 110.0, n);
        float pk = 0.0f;
        double energy = 0.0;
        bool fin = true;
        for (float v : a) {
            fin = fin && std::isfinite(v);
            pk = std::max(pk, std::abs(v));
            energy += double(v) * v;
        }
        CHECK(fin && pk > 0.05f && pk < 4.0f, "noise type %d: peak %g", t, pk);
        CHECK(energy > 1.0, "noise type %d is silent", t);

        // fixed pitch: key track 0 = the same noise whatever the note
        const auto b = renderSlots(slots, fs, 880.0, n);
        CHECK(maxDiff(a, b) == 0.0f, "noise type %d changes with the note at key track 0", t);

        // a note always plays the same noise: reset re-seeds, and a second voice (other seed) differs
        moder::SlotOscillator osc;
        osc.prepare(fs, n);
        osc.setFrequency(220.0);
        std::vector<float> first(n, 0.0f), second(n, 0.0f), dummy(n, 0.0f);
        osc.resetPhase();
        osc.render(first.data(), dummy.data(), n, slots);
        osc.resetPhase();
        osc.render(second.data(), dummy.data(), n, slots);
        CHECK(maxDiff(first, second) == 0.0f, "noise type %d is not repeatable per note", t);
        moder::SlotOscillator other;
        other.prepare(fs, n);
        other.setNoiseSeed(7);
        other.setFrequency(220.0);
        std::vector<float> third(n, 0.0f);
        other.resetPhase();
        other.render(third.data(), dummy.data(), n, slots);
        CHECK(maxDiff(first, third) > 0.05f, "noise type %d: voices play identical noise", t);
    }

    // key track 100 %: Metallic is a pitched buzz, one 93-step cycle per period of the note
    {
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(moder::NoiseType::Metallic, 1.0f);
        const auto x = renderSlots(slots, fs, 480.0, n); // 100 samples per period
        auto corr = [&](int lag) {
            double num = 0.0, e = 0.0;
            for (int i = 0; i + lag < n; ++i) {
                num += double(x[size_t(i)]) * x[size_t(i + lag)];
                e += double(x[size_t(i)]) * x[size_t(i)];
            }
            return num / e;
        };
        CHECK(corr(100) > 0.9, "metallic at key track 1 does not repeat at the note period (%g)", corr(100));
        CHECK(corr(50) < 0.5, "metallic correlates at half the period (%g)", corr(50));
    }

    // key track 100 %: a higher note gives faster (brighter) noise; tone filters it
    {
        auto roughness = [&](const std::vector<float>& v) { // mean |difference| / mean |value|
            double d = 0.0, m = 1e-12;
            for (size_t i = 1; i < v.size(); ++i) {
                d += std::abs(v[i] - v[i - 1]);
                m += std::abs(v[i]);
            }
            return d / m;
        };
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(moder::NoiseType::White, 1.0f);
        const double low = roughness(renderSlots(slots, fs, 65.0, n));
        const double high = roughness(renderSlots(slots, fs, 2093.0, n));
        CHECK(low < high * 0.5, "white at key track 1: low note %g not darker than high note %g", low, high);

        slots[0] = noiseSlot(moder::NoiseType::White, 0.0f, -0.8f);
        const double dark = roughness(renderSlots(slots, fs, 220.0, n));
        slots[0] = noiseSlot(moder::NoiseType::White, 0.0f, 0.0f);
        const double flat = roughness(renderSlots(slots, fs, 220.0, n));
        CHECK(dark < flat * 0.5, "tone -0.8 is not darker (%g vs %g)", dark, flat);
    }

    // the slot's octave / semitones are the rate offset: +1 octave at key track 0 = twice the clock
    {
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(moder::NoiseType::Arcade, 0.0f);
        auto changes = [&](const std::vector<float>& v) {
            int c = 0;
            for (size_t i = 1; i < v.size(); ++i)
                c += v[i] != v[i - 1];
            return c;
        };
        const int base = changes(renderSlots(slots, fs, 220.0, n));
        slots[0].octave = -1;
        const int down = changes(renderSlots(slots, fs, 220.0, n));
        CHECK(down < base * 0.7 && down > base * 0.3, "arcade octave -1 should halve the clock (%d vs %d)", down, base);
    }

    // amplitude warps work on noise; phase / spectral ones are ignored
    {
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(moder::NoiseType::White, 0.0f);
        const auto dry = renderSlots(slots, fs, 220.0, n);

        slots[0].warpMode[0] = moder::WarpMode::Crush; // 1-bit-ish: the output takes few distinct values
        slots[0].warpStart[0] = slots[0].warpEnd[0] = 1.0f;
        const auto crushed = renderSlots(slots, fs, 220.0, n);
        std::vector<float> uniq(crushed);
        std::sort(uniq.begin(), uniq.end());
        uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
        CHECK(maxDiff(dry, crushed) > 0.01f && uniq.size() < 40, "crush does nothing to noise (%zu levels)", uniq.size());

        slots[0].warpMode[0] = moder::WarpMode::RM; // ring mod at the note: the output is no longer the dry noise, and is audible
        slots[0].warpStart[0] = slots[0].warpEnd[0] = 1.0f;
        slots[0].warpSecond[0] = 0.0f;
        const auto rm = renderSlots(slots, fs, 220.0, n);
        double e = 0.0;
        for (float v : rm)
            e += double(v) * v;
        CHECK(maxDiff(dry, rm) > 0.05f && e > 1.0, "RM on noise is silent or unchanged");

        slots[0].warpMode[0] = moder::WarpMode::Sync; // phase stage: no table to bend, so no change at all
        const auto synced = renderSlots(slots, fs, 220.0, n);
        CHECK(maxDiff(dry, synced) == 0.0f, "a phase warp changed noise");
        slots[0].warpMode[0] = moder::WarpMode::Hollow; // spectral
        CHECK(maxDiff(dry, renderSlots(slots, fs, 220.0, n)) == 0.0f, "a spectral warp changed noise");
    }

    // Octave / Semi move the rate both ways at key track 0, for the random-point types too (not only down from a capped default)
    for (auto type : {moder::NoiseType::White, moder::NoiseType::Pink, moder::NoiseType::Brown, moder::NoiseType::Dust}) {
        auto roughness = [&](const std::vector<float>& v) {
            if (type == moder::NoiseType::Dust) { // sparse clicks: how many there are
                double clicks = 0.0;
                for (float x : v)
                    clicks += x != 0.0f;
                return clicks;
            }
            double d = 0.0, m = 1e-12;
            for (size_t i = 1; i < v.size(); ++i) {
                d += std::abs(v[i] - v[i - 1]);
                m += std::abs(v[i]);
            }
            return d / m;
        };
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(type, 0.0f);
        const double mid = roughness(renderSlots(slots, fs, 220.0, n));
        slots[0].octave = 1;
        const double up = roughness(renderSlots(slots, fs, 220.0, n));
        slots[0].octave = -1;
        const double down = roughness(renderSlots(slots, fs, 220.0, n));
        slots[0].octave = 0;
        slots[0].semitones = 5;
        const double semiUp = roughness(renderSlots(slots, fs, 220.0, n));
        CHECK(down < mid && mid < up, "noise type %d: octave does not move the rate both ways (%g %g %g)", int(type), down, mid, up);
        CHECK(semiUp > mid, "noise type %d: +5 semitones does not raise the rate (%g vs %g)", int(type), semiUp, mid);
    }

    // a noise slot can be a modulation source for a later slot
    {
        moder::SlotRamps slots{};
        slots[0] = noiseSlot(moder::NoiseType::White, 0.0f);
        slots[0].levelStart = slots[0].levelEnd = 0.0f; // silent, still modulates
        slots[1] = constantSlot(&moder::builtinWavetable(moder::Waveform::Sine), 1.0f);
        slots[1].warpMode[0] = moder::WarpMode::SlotRM;
        slots[1].warpStart[0] = slots[1].warpEnd[0] = 1.0f;
        slots[1].warpSrc[0] = 0;
        const auto out = renderSlots(slots, fs, 220.0, n);
        double energy = 0.0;
        for (float v : out)
            energy += double(v) * v;
        CHECK(energy > 1.0, "noise as a cross-slot source gives silence");
    }
}

} // namespace

int main() {
    testSculpt();
    testWarpModes();
    testWarp();
    testWarpOversampling();
    testFftRoundTrip();
    testCycleAnalysisMatchesAnalytic();
    testLevelSelectionNeverAliases();
    testRenderedAliasing();
    testWavAndAkwf();
    testSlotsShareOnePhase();
    testFrameIndexMorph();
    testSlotOctavePhasePulse();
    testUnison();
    testSlotPan();
    testAnalogModels();
    testUnisonStack();
    testEnvelope();
    testTuning();
    testSynthSmoke();
    testNoise();

    if (failures == 0)
        std::puts("\nALL TESTS PASSED");
    else
        std::printf("\n%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
