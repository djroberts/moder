// Headless engine tests. No framework: a failing CHECK prints and bumps the failure count.

#include "moder/AnalogModels.h"
#include "moder/Envelope.h"
#include "moder/FmImport.h"
#include "moder/Fft.h"
#include "moder/Filter.h"
#include "moder/Oscillator.h"
#include "moder/Sculpt.h"
#include "moder/Spectral.h"
#include "moder/ArpSeq.h"
#include "moder/Synth.h"
#include "moder/Warp.h"
#include "moder/WavFile.h"
#include "moder/Wavetable.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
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

const fs::path moderWtDir = fs::path(MODER_TEST_PRESETS_DIR) / "Wavetables" / "Moder";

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
    for (int n : {2048, 600}) { // power of two -> FFT, 600 (single cycles) -> direct DFT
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

// Writes 16-bit PCM as a plain .wav (interleaved when channels > 1).
void writePcmWav(const fs::path& path, const std::vector<std::int16_t>& pcm, int channels) {
    std::FILE* fp = std::fopen(path.string().c_str(), "wb");
    auto w32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, fp); };
    auto w16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, fp); };
    const auto dataBytes = static_cast<std::uint32_t>(pcm.size() * 2);
    const auto ch = static_cast<std::uint16_t>(channels);
    std::fwrite("RIFF", 1, 4, fp); w32(36 + dataBytes); std::fwrite("WAVE", 1, 4, fp);
    std::fwrite("fmt ", 1, 4, fp); w32(16); w16(1); w16(ch); w32(44100); w32(44100u * 2u * ch); w16(2 * ch); w16(16);
    std::fwrite("data", 1, 4, fp); w32(dataBytes); std::fwrite(pcm.data(), 2, pcm.size(), fp);
    std::fclose(fp);
}

void testWavAndCycles() {
    std::puts("wav reader + single cycles / folders / bundled tables");
    std::string err;
    const auto mono = moder::readWav(moderWtDir / "Cycles" / "Saw.wav", &err);
    CHECK(mono.has_value(), "read failed: %s", err.c_str());
    if (mono) {
        CHECK(mono->samples.size() == 600, "frames %zu", mono->samples.size());
        CHECK(mono->numChannels == 1, "channels %d", mono->numChannels);
        const float peak = *std::max_element(mono->samples.begin(), mono->samples.end(),
                                             [](float a, float b) { return std::abs(a) < std::abs(b); });
        CHECK(std::abs(peak) > 0.1f && std::abs(peak) <= 1.0f, "peak %g", double(peak));
    }

    {
        const fs::path tmpStereo = fs::temp_directory_path() / "moder_test_stereo.wav";
        std::vector<std::int16_t> pcm(2 * 600);
        for (int i = 0; i < 600; ++i) {
            pcm[2 * i] = static_cast<std::int16_t>(20000 * std::sin(2.0 * std::numbers::pi * i / 600));
            pcm[2 * i + 1] = static_cast<std::int16_t>(20000 * std::sin(4.0 * std::numbers::pi * i / 600));
        }
        writePcmWav(tmpStereo, pcm, 2);
        const auto stereo = moder::readWav(tmpStereo, &err);
        CHECK(stereo && stereo->numChannels == 2 && stereo->samples.size() == 600, "stereo read: %s", err.c_str());
        fs::remove(tmpStereo);
    }

    const auto bundled = moder::loadSingleCycle(moderWtDir / "Cycles" / "Cello.wav", &err);
    CHECK(bundled && bundled->numFrames() == 1, "single cycle: %s", err.c_str());
    if (bundled)
        CHECK(bundled->frames[0].maxHarmonics() == 299, "600-sample cycle -> %d partials", bundled->frames[0].maxHarmonics());

    // A 600-sample cycle file for the band-limiting check below: 40 partials rolling off as 1/h^2 (about -54 dB
    // near the 1046.5 Hz cutoff, like the AKWF_0001 cycle this check used to load; a 1/h saw measures ~-98 dB).
    std::shared_ptr<moder::Wavetable> single;
    {
        const fs::path tmpCycle = fs::temp_directory_path() / "moder_test_cycle600.wav";
        std::vector<std::int16_t> pcm(600);
        for (int i = 0; i < 600; ++i) {
            double v = 0.0;
            for (int h = 1; h <= 40; ++h)
                v += std::sin(2.0 * std::numbers::pi * h * i / 600) / (h * h);
            pcm[i] = static_cast<std::int16_t>(20000 * v);
        }
        writePcmWav(tmpCycle, pcm, 1);
        single = moder::loadSingleCycle(tmpCycle, &err);
        CHECK(single && single->numFrames() == 1, "generated cycle: %s", err.c_str());
        fs::remove(tmpCycle);
    }

    {
        // A folder is a wavetable with one frame per .wav, in name order.
        const fs::path dir = fs::temp_directory_path() / "moder_test_cycle_folder";
        fs::remove_all(dir);
        fs::create_directories(dir);
        for (int f = 0; f < 10; ++f) {
            std::vector<std::int16_t> pcm(600);
            for (int i = 0; i < 600; ++i)
                pcm[i] = static_cast<std::int16_t>(20000 * std::sin(2.0 * std::numbers::pi * (f + 1) * i / 600));
            char name[32];
            std::snprintf(name, sizeof name, "cycle_%02d.wav", f + 1);
            writePcmWav(dir / name, pcm, 1);
        }
        const auto folder = moder::loadWavetable(dir, &err);
        CHECK(folder && folder->numFrames() == 10, "folder wavetable: %s, %d frames", err.c_str(), folder ? folder->numFrames() : 0);
        fs::remove_all(dir);
    }

    // The bundled tables: 300 generated (tools/gen_wavetables.py, 64 x 2048 frames via their clm chunk), the
    // imported CC0 tables (600-sample frames via clm) and the single cycles in Cycles/ (6 imported, 20 generated).
    const std::pair<const char*, int> imported[] = {
        {"Growl/Fuzz.wav", 45},          {"Evolving/BrightBlend.wav", 73}, {"Evolving/OvertoneScan.wav", 44},
        {"Digital/ChipOsc.wav", 158},    {"Acoustic/HumanVoice.wav", 104}, {"Synthesis/FMSynth.wav", 122},
        {"Acoustic/ElectricOrgan.wav", 154}, {"Digital/BitReduced.wav", 68},
    };
    int generated = 0, importedSeen = 0, singles = 0;
    for (const auto& entry : fs::recursive_directory_iterator(moderWtDir)) {
        if (entry.path().extension() != ".wav")
            continue;
        const auto rel = fs::relative(entry.path(), moderWtDir).generic_string();
        const auto wt = moder::loadWavetable(entry.path(), &err);
        int expected = 64;
        if (rel.rfind("Cycles/", 0) == 0) {
            expected = 1;
            ++singles;
        } else if (const auto it = std::find_if(std::begin(imported), std::end(imported),
                                                [&](const auto& t) { return rel == t.first; });
                   it != std::end(imported)) {
            expected = it->second;
            ++importedSeen;
        } else {
            ++generated;
        }
        CHECK(wt && wt->numFrames() == expected, "%s: %s, %d frames (expected %d)", rel.c_str(), err.c_str(),
              wt ? wt->numFrames() : 0, expected);
    }
    CHECK(generated == 300 && importedSeen == 8 && singles == 26, "tables: %d generated, %d imported, %d single cycles",
          generated, importedSeen, singles);

    // Loaded waveforms are band-limited too.
    if (single) {
        moder::SlotRamps slots{};
        slots[0] = constantSlot(single.get(), 1.0f);
        const double db = worstSpuriousDb(renderSlots(slots, 48000.0, 1046.5, 1 << 16), 48000.0, 1046.5);
        std::printf("  600-sample 1/h^2 cycle at 1046.5 Hz: worst spur %.1f dB\n", db);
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
        writePcmWav(tmp, pcm, 1);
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

    // Blend is per stack pitch: at blend 0 every stack pitch sounds exactly as loud as the root
    for (int voices : {1, 3, 5, 8})
        for (int assign = 0; assign < 4; ++assign) {
            UnisonSettings x;
            x.voices = voices;
            x.stack = 1;
            x.blend = 0.0f;
            x.assign = static_cast<StackAssign>(assign);
            std::array<UnisonVoice, kMaxUnison> l;
            const int n = layoutUnison(x, l);
            float root = 0.0f, up = 0.0f;
            for (int k = 0; k < n; ++k) {
                const float p = l[size_t(k)].gainL * l[size_t(k)].gainL + l[size_t(k)].gainR * l[size_t(k)].gainR;
                (l[size_t(k)].semitones == 0 ? root : up) += p;
            }
            CHECK(std::abs(up - root) <= 0.01f * root, "voices %d assign %d: stack +1 power %g vs root %g", voices, assign,
                  double(up), double(root));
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
        p.osc[0].octave = octave;
        p.osc[0].semitones = semis;
        p.osc[0].fineCents = cents;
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
    p.osc[0].slots = {};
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

// --- Lanes: filters, shaper and routing ------------------------------------------------------

struct PathRig {
    static constexpr double fs = 48000.0;
    static constexpr int block = 256;
    moder::CombPool pool;
    moder::PathProcessor path;
    moder::PathCurveTables tables{};
    PathRig() {
        pool.prepare(fs);
        path.prepare(fs, block, pool);
        for (auto& t : tables)
            moder::buildCurveTable({}, t);
    }
    // Runs `n` samples of a sine (left) and the same sine (right) into the lanes of `fed` (bit per lane),
    // returns the path's output.
    Stereo run(const moder::PathParameters& p, double hz, int n, float amp = 0.5f, unsigned fed = 1u) {
        for (int k = 0; k < moder::kInsertsPerPath; ++k) // (the synth does this when a curve changes)
            moder::buildCurveTable(p.inserts[static_cast<size_t>(k)].curve, tables[static_cast<size_t>(k)]);
        std::vector<float> in(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
            in[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / fs));
        Stereo out{std::vector<float>(static_cast<size_t>(n)), std::vector<float>(static_cast<size_t>(n))};
        std::array<std::vector<float>, moder::kNumLanes> bl, br;
        std::array<float*, moder::kNumLanes> pl{}, pr{};
        for (size_t l = 0; l < bl.size(); ++l) {
            bl[l].resize(block);
            br[l].resize(block);
            pl[l] = bl[l].data();
            pr[l] = br[l].data();
        }
        for (int pos = 0; pos < n; pos += block) {
            const int m = std::min(block, n - pos);
            for (size_t l = 0; l < bl.size(); ++l)
                for (int i = 0; i < m; ++i)
                    bl[l][static_cast<size_t>(i)] = br[l][static_cast<size_t>(i)] =
                        (fed >> l & 1u) != 0 ? in[static_cast<size_t>(pos + i)] : 0.0f;
            path.process(p, tables, pl.data(), pr.data(), fed, out.l.data() + pos, out.r.data() + pos, m, 60.0f);
        }
        return out;
    }
};

double rmsTail(const std::vector<float>& x, size_t skip) {
    double s = 0.0;
    for (size_t i = skip; i < x.size(); ++i)
        s += static_cast<double>(x[i]) * x[i];
    return std::sqrt(s / static_cast<double>(x.size() - skip));
}

moder::InsertParameters filterInsert(int type, float cutoff, float res = 0.0f, float mix = 1.0f) {
    moder::InsertParameters ins;
    ins.kind = moder::InsertKind::Filter;
    ins.filter.type = type;
    ins.filter.cutoff = cutoff;
    ins.filter.res = res;
    ins.mix = mix;
    return ins;
}

void testLanes() {
    std::puts("lanes: filters, shaper, routing");
    constexpr int n = 24000;
    constexpr size_t skip = 8000;
    const double inRms = 0.5 / std::sqrt(2.0);
    auto db = [&](double rms) { return 20.0 * std::log10(rms / inRms); };

    { // a 24 dB low-pass passes the lows and cuts the highs
        moder::PathParameters p;
        p.at(0, 0) = filterInsert(moder::FilterLp24, 500.0f);
        PathRig low, high;
        const double lo = db(rmsTail(low.run(p, 100.0, n).l, skip));
        const double hi = db(rmsTail(high.run(p, 5000.0, n).l, skip));
        CHECK(std::abs(lo) < 1.0, "LP24 passband %.2f dB", lo);
        CHECK(hi < -30.0, "LP24 stopband only %.2f dB", hi);
    }
    { // the chip filters: LP passes / stops, HP the reverse, BP peaks; the 6581's cutoff has a floor
        for (int lp : {moder::FilterSid6581Lp, moder::FilterSid8580Lp}) {
            auto level = [&](int type, float cutoff, double hz) {
                moder::PathParameters p;
                p.at(0, 0) = filterInsert(type, cutoff);
                PathRig rig;
                return db(rmsTail(rig.run(p, hz, n).l, skip));
            };
            const double pass = level(lp, 2000.0f, 100.0), stop = level(lp, 500.0f, 8000.0);
            const double hpPass = level(lp + 2, 500.0f, 8000.0), hpStop = level(lp + 2, 2000.0f, 100.0);
            const double bpCentre = level(lp + 1, 1000.0f, 1000.0), bpOff = level(lp + 1, 1000.0f, 10000.0);
            CHECK(std::abs(pass) < 1.5 && stop < -20.0, "chip LP %d: pass %.2f dB, stop %.2f dB", lp, pass, stop);
            CHECK(std::abs(hpPass) < 1.5 && hpStop < -20.0, "chip HP %d: pass %.2f dB, stop %.2f dB", lp, hpPass, hpStop);
            CHECK(bpCentre > bpOff + 10.0, "chip BP %d: centre %.2f dB vs off %.2f dB", lp, bpCentre, bpOff);
        }
        auto lp = [&](int type) { // a 400 Hz tone through a 30 Hz LP: the 8580 closes, the 6581 can't go that low
            moder::PathParameters p;
            p.at(0, 0) = filterInsert(type, 30.0f);
            PathRig rig;
            return db(rmsTail(rig.run(p, 400.0, n).l, skip));
        };
        const double l6581 = lp(moder::FilterSid6581Lp), l8580 = lp(moder::FilterSid8580Lp);
        CHECK(l6581 > l8580 + 10.0, "6581 cutoff floor: %.2f dB vs 8580 %.2f dB", l6581, l8580);
    }
    { // every filter type stays finite with full resonance and drive
        for (int t = 0; t < moder::kNumFilterTypes; ++t) {
            moder::PathParameters p;
            p.at(0, 0) = filterInsert(t, 800.0f, 1.0f);
            p.at(0, 0).filter.drive = 1.0f;
            PathRig rig;
            const auto out = rig.run(p, 220.0, 9600);
            const bool finite = std::all_of(out.l.begin(), out.l.end(), [](float v) { return std::isfinite(v) && std::abs(v) < 100.0f; });
            CHECK(finite, "filter type %d blew up", t);
        }
    }
    { // the identity curve (no points) keeps the level
        moder::PathParameters p;
        p.at(0, 0).kind = moder::InsertKind::Shaper;
        PathRig rig;
        const double g = db(rmsTail(rig.run(p, 1000.0, n).l, skip));
        CHECK(std::abs(g) < 0.1, "identity shaper changed the level by %.3f dB", g);
    }
    { // a hard-knee compressor curve: loud input comes out quieter
        moder::PathParameters p;
        auto& ins = p.at(0, 0);
        ins.kind = moder::InsertKind::Shaper;
        ins.curve.count = 3;
        ins.curve.points[0] = {0.0f, 0.0f};
        ins.curve.points[1] = {0.5f, 0.5f};
        ins.curve.points[2] = {1.0f, 0.6f};
        PathRig rig;
        const double g = db(rmsTail(rig.run(p, 1000.0, n, 0.9f).l, skip)) - 20.0 * std::log10(0.9 / 0.5);
        CHECK(g < -3.0, "shaper curve did not squash: %.2f dB", g);
    }
    PathRig dryRig;
    const auto dry = dryRig.run(moder::PathParameters{}, 3000.0, n);
    { // parallel: one input into lanes 1 and 2; a muted filtered lane 1 leaves the empty lane 2 (dry)
        moder::PathParameters p;
        p.at(0, 0) = filterInsert(moder::FilterLp24, 200.0f);
        p.lanes[0].volume = 0.0f;
        PathRig rig;
        const auto out = rig.run(p, 3000.0, n, 0.5f, 0b11u);
        CHECK(maxDiff(out.l, dry.l) < 1e-6f, "parallel: muted lane 1 + empty lane 2 is not dry: %g", maxDiff(out.l, dry.l));
        moder::PathParameters half; // two empty lanes at half volume add up to the dry signal
        half.lanes[0].volume = half.lanes[1].volume = 0.5f;
        PathRig halfRig;
        CHECK(maxDiff(halfRig.run(half, 3000.0, n, 0.5f, 0b11u).l, dry.l) < 1e-6f, "parallel lanes did not sum");
    }
    { // serial: lane 1 into lane 2, whose low-pass then cuts the highs (only lane 1 has a source)
        moder::PathParameters p;
        p.lanes[0].output = 1;
        p.at(1, 0) = filterInsert(moder::FilterLp24, 200.0f);
        PathRig rig;
        CHECK(db(rmsTail(rig.run(p, 3000.0, n).l, skip)) < -30.0, "lane 1 -> lane 2: not filtered");
        moder::PathParameters back = p; // an output to an earlier lane is the path's output
        back.lanes[0].output = -1;
        back.lanes[1].output = 0;
        PathRig backRig;
        CHECK(maxDiff(backRig.run(back, 3000.0, n).l, dry.l) < 1e-6f, "backwards lane output not treated as the output");
    }
    { // pan: hard left = +3 dB left (equal power), silent right; untouched lanes are silent
        moder::PathParameters p;
        p.lanes[2].pan = -1.0f;
        PathRig rig;
        const auto out = rig.run(p, 3000.0, n, 0.5f, 0b100u);
        CHECK(std::abs(db(rmsTail(out.l, skip)) - 20.0 * std::log10(std::sqrt(2.0))) < 0.05, "pan left level wrong");
        CHECK(rmsTail(out.r, skip) < 1e-9, "pan left leaked right");
        PathRig none;
        CHECK(rmsTail(none.run(p, 3000.0, n, 0.5f, 0u).l, 0) == 0.0, "an unfed path made sound");
    }
    { // comb filters get a delay line from the pool (more combs than lines: the rest pass through, no crash)
        moder::PathParameters p;
        for (int l = 0; l < moder::kNumLanes; ++l) { // all twelve in series
            auto& lane = p.lanes[static_cast<size_t>(l)];
            lane.output = l + 1 < moder::kNumLanes ? l + 1 : -1;
            for (int k = 0; k < 3; ++k)
                p.at(l, k) = filterInsert(moder::FilterCombFf, 1000.0f, 1.0f);
        }
        PathRig rig;
        const auto out = rig.run(p, 500.0, n); // the FF comb at 1 kHz cancels 500 Hz
        CHECK(db(rmsTail(out.l, skip)) < -20.0, "comb did not notch: %.2f dB", db(rmsTail(out.l, skip)));
    }
}

// Amplitude of the `hz` component of x[skip..] (single-bin DFT, Hann window).
double toneAmp(const std::vector<float>& x, size_t skip, double hz, double fs = 48000.0) {
    std::complex<double> acc{};
    double wsum = 0.0;
    const size_t m = x.size() - skip;
    for (size_t i = 0; i < m; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(m));
        acc += w * static_cast<double>(x[skip + i]) * std::polar(1.0, -2.0 * std::numbers::pi * hz * static_cast<double>(i) / fs);
        wsum += w;
    }
    return 2.0 * std::abs(acc) / wsum;
}

void testDistortionAndRing() {
    std::puts("inserts: distortion modes, ring / frequency shift");
    constexpr int n = 24000;
    constexpr size_t skip = 8000;
    using moder::DistortionMode;
    { // every mode stays finite and bounded at full drive, both shape extremes
        for (int m = 0; m < static_cast<int>(DistortionMode::Count); ++m)
            for (float shape : {-1.0f, 0.0f, 1.0f}) {
                moder::PathParameters p;
                auto& ins = p.at(0, 0);
                ins.kind = moder::InsertKind::Distortion;
                ins.dist = {static_cast<DistortionMode>(m), 48.0f, shape, 0.0f};
                PathRig rig;
                const auto out = rig.run(p, 220.0, 9600);
                const bool ok = std::all_of(out.l.begin(), out.l.end(), [](float v) { return std::isfinite(v) && std::abs(v) < 4.0f; });
                CHECK(ok, "distortion mode %d (shape %.0f) blew up", m, static_cast<double>(shape));
            }
    }
    auto harmonics = [&](DistortionMode mode, float shape) {
        moder::PathParameters p;
        auto& ins = p.at(0, 0);
        ins.kind = moder::InsertKind::Distortion;
        ins.dist = {mode, 18.0f, shape, 0.0f};
        PathRig rig;
        const auto out = rig.run(p, 500.0, n);
        return std::array<double, 3>{toneAmp(out.l, skip, 500.0), toneAmp(out.l, skip, 1000.0), toneAmp(out.l, skip, 1500.0)};
    };
    { // symmetric soft clipping: odd harmonics only; a bias or the asymmetric mode adds even ones
        const auto sym = harmonics(DistortionMode::Soft, 0.0f);
        CHECK(sym[2] > 0.02 * sym[0], "soft clip made no 3rd harmonic");
        CHECK(sym[1] < 1e-3 * sym[0], "symmetric soft clip made a 2nd harmonic (%.2g)", sym[1] / sym[0]);
        const auto biased = harmonics(DistortionMode::Soft, 0.8f);
        CHECK(biased[1] > 0.02 * biased[0], "biased soft clip made no 2nd harmonic");
        const auto asym = harmonics(DistortionMode::Asym, 0.5f);
        CHECK(asym[1] > 0.02 * asym[0], "asym mode made no 2nd harmonic");
    }
    { // crush at 2 bits: few output levels
        moder::PathParameters p;
        auto& ins = p.at(0, 0);
        ins.kind = moder::InsertKind::Distortion;
        ins.dist = {DistortionMode::Crush, 48.0f, -1.0f, 0.0f};
        PathRig rig;
        const auto out = rig.run(p, 220.0, 4800);
        CHECK(toneAmp(out.l, 1000, 220.0) > 0.2, "crush lost the signal");
    }
    auto ring = [&](moder::RingMode mode) {
        moder::PathParameters p;
        auto& ins = p.at(0, 0);
        ins.kind = moder::InsertKind::Ring;
        ins.ring = {mode, false, 1.0f, 150.0f};
        PathRig rig;
        const auto out = rig.run(p, 1000.0, n);
        return std::array<double, 3>{toneAmp(out.l, skip, 850.0), toneAmp(out.l, skip, 1000.0), toneAmp(out.l, skip, 1150.0)};
    };
    { // 1 kHz against a 150 Hz carrier
        const auto rm = ring(moder::RingMode::Ring);
        CHECK(rm[0] > 0.2 && rm[2] > 0.2 && rm[1] < 0.01, "ring: sidebands %.3f / %.3f, carrier leak %.3f", rm[0], rm[2], rm[1]);
        const auto am = ring(moder::RingMode::Am);
        CHECK(am[1] > 0.2 && am[0] > 0.05 && am[2] > 0.05, "AM: dry %.3f, sidebands %.3f / %.3f", am[1], am[0], am[2]);
        const auto up = ring(moder::RingMode::ShiftUp);
        CHECK(up[2] > 0.4 && up[0] < 0.02 * up[2] && up[1] < 0.02 * up[2], "shift up: 1150 %.3f, 850 %.3f, 1000 %.3f", up[2], up[0], up[1]);
        const auto down = ring(moder::RingMode::ShiftDown);
        CHECK(down[0] > 0.4 && down[2] < 0.02 * down[0], "shift down: 850 %.3f, 1150 %.3f", down[0], down[2]);
    }
    { // key tracked: ratio 1 at the rig's note (60) ring-modulates 261.6 Hz into 0 and 523 Hz
        moder::PathParameters p;
        auto& ins = p.at(0, 0);
        ins.kind = moder::InsertKind::Ring;
        ins.ring = {moder::RingMode::ShiftUp, true, 1.0f, 1.0f};
        PathRig rig;
        const double note = 440.0 * std::exp2((60.0 - 69.0) / 12.0);
        const auto out = rig.run(p, 300.0, n);
        CHECK(toneAmp(out.l, skip, 300.0 + note) > 0.4, "key-tracked shift missed %.1f Hz", 300.0 + note);
    }
}

void testResonatorFlangerFormant() {
    std::puts("inserts: resonator, flanger, formant");
    constexpr int n = 24000;
    constexpr size_t skip = 8000;
    const double note = 440.0 * std::exp2((60.0 - 69.0) / 12.0); // the rig plays note 60
    auto single = [&](const moder::InsertParameters& ins, double hz) {
        moder::PathParameters p;
        p.at(0, 0) = ins;
        PathRig rig;
        const auto out = rig.run(p, hz, n);
        for (float v : out.l)
            if (!std::isfinite(v) || std::abs(v) > 8.0f)
                return -1.0;
        return toneAmp(out.l, skip, hz);
    };

    { // harmonic resonator: rings at the note's partials, not between them
        moder::InsertParameters ins;
        ins.kind = moder::InsertKind::Resonator;
        ins.resonator = {moder::ResonatorMode::Harmonic, 0.0f, 400.0f, 0.5f};
        const double on = single(ins, 2.0 * note), off = single(ins, 2.5 * note);
        CHECK(on > 0.15 && off >= 0.0 && off < 0.1 * on, "resonator: partial 2 %.3f, between %.3f", on, off);
        ins.resonator.tune = 12.0f; // an octave up: the note's 2nd partial is now the resonator's 1st
        const double up = single(ins, 2.0 * note), gone = single(ins, note);
        CHECK(up > 0.15 && gone >= 0.0 && gone < 0.1 * up, "resonator tune: %.3f at 2x, %.3f at 1x", up, gone);
    }
    { // decay: a struck resonator rings longer with a longer decay
        auto tail = [](float decayMs) {
            moder::Resonator res;
            res.prepare(48000.0);
            moder::ResonatorSettings s{moder::ResonatorMode::Bar, 0.0f, decayMs, 0.5f};
            std::vector<float> x(24000, 0.0f);
            x[0] = 1.0f;
            for (size_t pos = 0; pos < x.size(); pos += 256)
                res.process(s, x.data() + pos, nullptr, 256, 60.0f);
            return rmsTail(x, 12000); // 250 ms on
        };
        const double longer = tail(2000.0f), shorter = tail(50.0f);
        CHECK(longer > 1e-6 && shorter < 1e-3 * longer, "resonator decay: 2 s tail %.2e, 50 ms tail %.2e", longer, shorter);
    }
    { // flanger without sweep: a 1 ms delay cancels 500 Hz and doubles 1 kHz (out = (x + delayed) / 2)
        moder::InsertParameters ins;
        ins.kind = moder::InsertKind::Flanger;
        ins.flanger = {0.3f, 0.0f, 1.0f, 0.0f};
        const double notch = single(ins, 500.0), peak = single(ins, 1000.0);
        CHECK(notch >= 0.0 && notch < 0.02 && peak > 0.45, "flanger: 500 Hz %.3f, 1 kHz %.3f", notch, peak);
        ins.flanger = {5.0f, 1.0f, 8.0f, 1.0f}; // full sweep and feedback stays bounded
        CHECK(single(ins, 700.0) >= 0.0, "flanger with full feedback blew up");
        ins.flanger.feedback = -1.0f;
        CHECK(single(ins, 700.0) >= 0.0, "flanger with full negative feedback blew up");
    }
    { // formant: A's first formant (650 Hz) is high, I's (290 Hz) low
        moder::InsertParameters ins;
        ins.kind = moder::InsertKind::Formant;
        ins.formant = {0.0f, 0.0f, 0.35f};
        const double a650 = single(ins, 650.0), a290 = single(ins, 290.0);
        ins.formant.vowel = 2.0f;
        const double i650 = single(ins, 650.0), i290 = single(ins, 290.0);
        CHECK(a650 > 2.0 * a290 && i290 > 2.0 * i650, "formant: A %.3f / %.3f, I %.3f / %.3f (650 / 290 Hz)", a650, a290, i650, i290);
        CHECK(a650 > 0.25 && a650 < 2.0, "formant: A at its first formant %.3f", a650);
        ins.formant = {2.7f, 12.0f, 1.0f}; // between vowels, shifted, sharp: finite
        CHECK(single(ins, 300.0) >= 0.0, "formant blew up");
    }
}

void testArpSeq() {
    std::puts("arp sequencer: steps, rests, gate, retrigger, release, arp modes");
    struct Ev {
        int at;
        bool open;
        int semis, note, shift;
    };
    std::array<moder::ArpSeqSettings, moder::kNumArpSeqs> s{};
    auto& q = s[0];
    q.timing.sync = false;
    q.timing.rateHz = 10.0f; // 4800 samples per step at 48 kHz
    q.timing.length = 4;
    q.gate = 0.5f;
    q.steps = {};
    q.steps[1] = 7;
    q.steps[2] = moder::kArpSeqRest;
    q.steps[3] = -12;

    moder::ArpSeqPlayer p;
    p.prepare(48000.0);
    std::vector<Ev> ev;
    int clock = 0;
    std::uint32_t lastCount = 0;
    auto run = [&](int n) {
        p.process(s, 120.0, n, [&](int off) {
            const auto& o = p.output(0);
            if (o.count != lastCount && o.open) // a new step that opens
                ev.push_back({clock + off, true, o.semitones, o.note, o.octaveShift});
            else if (!o.open && (ev.empty() || ev.back().open))
                ev.push_back({clock + off, false, o.semitones, o.note, o.octaveShift});
            lastCount = o.count;
        });
        clock += n;
    };
    run(1000);
    CHECK(ev.empty() && !p.output(0).open, "silent without a key");
    p.keyDown(60);
    run(4 * 4800 + 10);
    std::vector<Ev> ons;
    for (const auto& e : ev)
        if (e.open)
            ons.push_back(e);
    CHECK(ons.size() == 4, "3 steps + the next pass: %d", static_cast<int>(ons.size()));
    if (ons.size() == 4) {
        CHECK(ons[0].semis == 0 && ons[0].at == 1000 && ons[0].note == -1, "step 1 at the key @%d", ons[0].at);
        CHECK(ons[1].semis == 7 && std::abs(ons[1].at - 5800) <= 1, "step 2 +7 @%d", ons[1].at);
        CHECK(ons[2].semis == -12 && std::abs(ons[2].at - 15400) <= 1, "step 4 -12 (step 3 rests) @%d", ons[2].at);
        CHECK(ons[3].semis == 0, "wraps to step 1");
    }
    // gate 50 %: step 1's gate closes half a step in
    const auto off1 = std::find_if(ev.begin(), ev.end(), [](const Ev& e) { return !e.open; });
    CHECK(off1 != ev.end() && std::abs(off1->at - (1000 + 2400)) <= 1, "gate length");

    // Releasing the last key closes the gate at once and keeps the transposition (release tails hold pitch)
    run(4800); // into step 2 (+7)
    p.keyUp(60);
    run(64);
    CHECK(!p.output(0).open && p.output(0).semitones == 7 && p.playingStep(0) == -1, "release closes, holds +7");

    // Retrigger: a fresh key starts from step 1; a length of 1 repeats its step every pass
    q.timing.length = 1;
    q.gate = 1.0f;
    ev.clear();
    p.keyDown(50);
    run(3 * 4800);
    int count = 0;
    for (const auto& e : ev)
        count += e.open ? 1 : 0;
    CHECK(count == 3, "length 1 retriggers each step: %d", count);
    p.allKeysUp();
    run(10);

    // Arp: each step picks one held key in turn; the step semitones still apply
    q.timing.length = 2;
    q.steps[0] = 0;
    q.steps[1] = 12;
    q.mode = moder::ArpMode::Up;
    q.octaves = 2;
    ev.clear();
    p.keyDown(67);
    p.keyDown(60);
    run(4 * 4800 + 10);
    std::vector<std::pair<int, int>> picked; // note, octave shift + semitones
    for (const auto& e : ev)
        if (e.open)
            picked.push_back({e.note, e.shift + e.semis});
    const std::vector<std::pair<int, int>> up{{60, 0}, {67, 12}, {60, 12}, {67, 24}, {60, 0}};
    CHECK(picked == up, "arp up over 2 octaves (%d steps)", static_cast<int>(picked.size()));

    q.mode = moder::ArpMode::Down;
    q.octaves = 1;
    q.steps[1] = 0;
    p.allKeysUp();
    run(10);
    ev.clear();
    p.keyDown(64);
    p.keyDown(60);
    p.keyDown(67);
    run(3 * 4800 + 10);
    picked.clear();
    for (const auto& e : ev)
        if (e.open)
            picked.push_back({e.note, e.shift});
    CHECK((picked == std::vector<std::pair<int, int>>{{67, 0}, {64, 0}, {60, 0}, {67, 0}}), "arp down");

    q.mode = moder::ArpMode::UpDown;
    p.allKeysUp();
    run(10);
    ev.clear();
    p.keyDown(64);
    p.keyDown(60);
    p.keyDown(67);
    run(5 * 4800 + 10);
    std::vector<int> notes;
    for (const auto& e : ev)
        if (e.open)
            notes.push_back(e.note);
    CHECK((notes == std::vector<int>{60, 64, 67, 64, 60, 64}), "arp up/down");

    q.mode = moder::ArpMode::AsPlayed;
    p.allKeysUp();
    run(10);
    ev.clear();
    p.keyDown(64);
    p.keyDown(60);
    p.keyDown(67);
    run(3 * 4800 + 10);
    notes.clear();
    for (const auto& e : ev)
        if (e.open)
            notes.push_back(e.note);
    CHECK((notes == std::vector<int>{64, 60, 67, 64}), "arp as played");

    // The other walks over 4 keys (C E G B), 7 steps each
    auto walk = [&](moder::ArpMode mode, int repeats = 1) {
        q.mode = mode;
        q.repeats = repeats;
        p.allKeysUp();
        run(10);
        ev.clear();
        for (int k : {64, 71, 60, 67})
            p.keyDown(k);
        run(6 * 4800 + 10);
        std::vector<int> out;
        for (const auto& e : ev)
            if (e.open)
                out.push_back(e.note);
        return out;
    };
    CHECK((walk(moder::ArpMode::DownUp) == std::vector<int>{71, 67, 64, 60, 64, 67, 71}), "arp down/up");
    CHECK((walk(moder::ArpMode::UpAndDown) == std::vector<int>{60, 64, 67, 71, 71, 67, 64}), "arp up & down (ends twice)");
    CHECK((walk(moder::ArpMode::Converge) == std::vector<int>{60, 71, 64, 67, 60, 71, 64}), "arp converge");
    CHECK((walk(moder::ArpMode::Diverge) == std::vector<int>{67, 64, 71, 60, 67, 64, 71}), "arp diverge");
    CHECK((walk(moder::ArpMode::Up, 2) == std::vector<int>{60, 60, 64, 64, 67, 67, 71}), "arp repeats");
    const auto random = walk(moder::ArpMode::Random, 2);
    bool pairs = random.size() == 7;
    for (size_t k = 0; pairs && k + 1 < random.size(); k += 2)
        pairs = random[k] == random[k + 1];
    CHECK(pairs, "random repeats the same note");

    // Chance 0: every step rests (the gate never opens); 1: every step plays
    q.chance = 0.0f;
    CHECK(walk(moder::ArpMode::Up).empty(), "chance 0 rests");
    q.chance = 0.5f;
    const auto some = walk(moder::ArpMode::Up);
    CHECK(!some.empty() && some.size() < 7, "chance 50 %%: %d of 7 steps", static_cast<int>(some.size()));
    const int order[4] = {60, 64, 67, 71};
    for (size_t k = 0; k < some.size(); ++k) // a skipped step does not move the arp
        CHECK(some[k] == order[k % 4], "chance keeps the arp order");
    q.chance = 1.0f;
    q.repeats = 1;

    CHECK(std::string(moder::arpSeqNoteName(-1)) == "B" && moder::arpSeqNoteOctave(-1) == 2 && moder::arpSeqNoteOctave(12) == 4,
          "note names");
}

void testModulation() {
    std::puts("modulation: scales, LFO, envelopes, velocity, routes");
    { // knob travel round trips
        for (int p = 1; p < static_cast<int>(moder::ModParam::Count); ++p) {
            const auto s = moder::modScale(static_cast<moder::ModParam>(p));
            for (float u : {0.0f, 0.25f, 0.5f, 1.0f}) {
                const float back = s.toNorm(s.fromNorm(u));
                CHECK(std::abs(back - u) < 1e-4f, "mod scale %d does not round trip at %.2f (%f)", p, static_cast<double>(u),
                      static_cast<double>(back));
            }
        }
    }
    struct Rig {
        moder::Synth synth;
        std::vector<float> out;
        explicit Rig(const moder::SynthParameters& p, float velocity = 1.0f, int samples = 24000) {
            synth.prepare(48000.0, 512);
            synth.setParameters(p);
            synth.noteOn(57, velocity);
            out.assign(static_cast<size_t>(samples), 0.0f);
            float* ch[] = {out.data()};
            synth.render(ch, 1, 0, samples);
        }
    };
    moder::SynthParameters base;
    base.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
    auto route = [](moder::SynthParameters& p, moder::ModSource s, moder::ModParam param, float amount, int a = 0, int b = 0,
                    bool bipolar = false) {
        auto& r = p.mod.routes[static_cast<size_t>(p.mod.count++)];
        r.source = s;
        r.target = {param, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b)};
        r.amount = amount;
        r.bipolar = bipolar;
    };
    { // LFO pull: bends the pullable shapes (clamped to -1..1), random shapes ignore it; sources 4..8 map back
        moder::LfoSettings s;
        CHECK(moder::lfoPulledValue(s, 0.5, 0.0f, 0.0f) == moder::lfoShapeValue(s.shape, 0.5, 0.0f, 0.0f), "flat pull changed the sine");
        moder::lfoPullBump(s.pull, 0.25, -1.0f, 0.05);
        CHECK(std::abs(moder::lfoPulledValue(s, 0.25, 0.0f, 0.0f)) < 1e-3f, "pull did not bring the sine peak to 0");
        CHECK(std::abs(moder::lfoPulledValue(s, 0.75, 0.0f, 0.0f) + 1.0f) < 1e-3f, "pull reached the far side of the cycle");
        moder::lfoPullBump(s.pull, 0.5, 3.0f, 0.05);
        CHECK(moder::lfoPulledValue(s, 0.5, 0.0f, 0.0f) <= 1.0f, "pulled value not clamped");
        s.shape = moder::LfoShape::SampleHold;
        CHECK(moder::lfoPulledValue(s, 0.5, 0.0f, 0.3f) == 0.3f, "S&H was pulled");
        for (int l = 0; l < moder::kNumLfos; ++l)
            CHECK(moder::modSourceLfo(moder::lfoModSource(l)) == l && moder::modSourceIsBipolar(moder::lfoModSource(l)), "LFO %d source mapping", l + 1);
    }
    { // LFO 8 drives a route like LFO 1
        moder::SynthParameters p = base, q = base;
        p.lfo[0].rateHz = q.lfo[7].rateHz = 4.0f;
        route(p, moder::ModSource::Lfo1, moder::ModParam::SlotLevel, 0.5f, 0, 0, true);
        route(q, moder::ModSource::Lfo8, moder::ModParam::SlotLevel, 0.5f, 0, 0, true);
        Rig a(p), b(q);
        CHECK(maxDiff(a.out, b.out) < 1e-6f, "LFO 8 differs from LFO 1 with the same settings (%g)", maxDiff(a.out, b.out));
    }
    { // mod sequencer: steps, length wrap, swing, glide, amount; source mapping
        moder::ModSeqSettings s;
        s.length = 4;
        s.steps = {};
        s.steps[0] = 1.0f;
        s.steps[1] = 0.5f;
        s.steps[3] = 0.25f;
        CHECK(moder::modSeqStepAt(s, 0.10) == 0 && moder::modSeqStepAt(s, 0.30) == 1 && moder::modSeqStepAt(s, 0.99) == 3, "step lookup");
        CHECK(moder::modSeqValueAt(s, 0.30) == 0.5f && moder::modSeqValueAt(s, 0.80) == 0.25f, "step values");
        s.swing = 1.0f; // step 1 starts 3/4 of the way into the pair
        CHECK(moder::modSeqStepAt(s, 0.30) == 0 && moder::modSeqStepAt(s, 0.40) == 1, "swing delays the off step");
        s.swing = 0.0f;
        s.glide = 0.5f; // halfway through the glide region of step 0 -> halfway to step 1
        CHECK(std::abs(moder::modSeqValueAt(s, 0.1875) - 0.75f) < 1e-4f, "glide midpoint %g", double(moder::modSeqValueAt(s, 0.1875)));
        s.glide = 0.0f;
        s.amount = 0.5f;
        CHECK(moder::modSeqValueAt(s, 0.0) == 0.5f, "amount scales the output");
        s.length = 3; // odd length: the last step still plays
        CHECK(moder::modSeqStepAt(s, 0.9) == 2, "odd length last step");
        s.length = 4;
        s.amount = 1.0f;
        s.steps.shapes[0] = moder::ModSeqShape::RampDown; // step 0 spans phase 0..0.25
        CHECK(std::abs(moder::modSeqValueAt(s, 0.125) - 0.5f) < 1e-4f, "ramp down halfway");
        s.steps.widths[0] = 0.5f; // squeezed into the first half, 0 after
        CHECK(std::abs(moder::modSeqValueAt(s, 0.0625) - 0.5f) < 1e-4f && moder::modSeqValueAt(s, 0.2) == 0.0f, "width");
        s.steps.curves[0] = 0.5f; // bent: stays high longer before dropping
        CHECK(moder::modSeqValueAt(s, 0.0625) > 0.6f, "curve bends the ramp");
        s.steps.curves[0] = 0.0f;
        s.steps.shapes[1] = moder::ModSeqShape::Triangle;
        CHECK(std::abs(moder::modSeqValueAt(s, 0.375) - 0.5f) < 1e-4f && moder::modSeqValueAt(s, 0.26) < 0.1f, "triangle");
        s.steps = {};
        CHECK(s.steps.widths[31] == 1.0f && s.steps.shapes[31] == moder::ModSeqShape::Flat, "pattern defaults");
        for (int q = 0; q < moder::kNumModSeqs; ++q)
            CHECK(moder::modSourceModSeq(moder::modSeqSource(q)) == q && !moder::modSourceIsBipolar(moder::modSeqSource(q)),
                  "ModSeq %d source mapping", q + 1);
    }
    { // envelope sequencer: curved segments, one shot holds, loop wraps, bipolar centres, source mapping
        moder::EnvSeqSettings s;
        s.shape.count = 3;
        s.shape.points[0] = {0.0f, 0.0f, 0.6f}; // the curve bends the segment that starts here
        s.shape.points[1] = {1.0f, 1.0f, 0.0f};
        s.shape.points[2] = {2.0f, 0.5f, 0.0f};
        CHECK(std::abs(moder::envSeqLength(s.shape) - 2.0) < 1e-9, "length = last point");
        CHECK(std::abs(moder::envSeqShapeAt(s.shape, 1.5) - 0.75f) < 1e-4f, "straight segment");
        CHECK(moder::envSeqShapeAt(s.shape, 0.5) < 0.5f, "a positive curve starts slow %g", double(moder::envSeqShapeAt(s.shape, 0.5)));
        s.mode = moder::EnvSeqMode::OneShot;
        CHECK(std::abs(moder::envSeqWrap(s, 7.0) - 2.0) < 1e-9, "one shot holds the end");
        s.mode = moder::EnvSeqMode::Loop;
        CHECK(std::abs(moder::envSeqWrap(s, 5.0) - 1.0) < 1e-9, "loop wraps");
        CHECK(std::abs(moder::envSeqValueAt(s, 1.0) - 1.0f) < 1e-6f && std::abs(moder::envSeqValueAt(s, 0.0)) < 1e-6f, "unipolar");
        s.bipolar = true;
        CHECK(std::abs(moder::envSeqValueAt(s, 0.0) + 1.0f) < 1e-6f && std::abs(moder::envSeqValueAt(s, 2.0)) < 1e-6f, "bipolar");
        moder::SynthParameters p;
        p.envSeq[1].bipolar = true;
        for (int q = 0; q < moder::kNumEnvSeqs; ++q)
            CHECK(moder::modSourceEnvSeq(moder::envSeqModSource(q)) == q, "EnvSeq %d source mapping", q + 1);
        CHECK(moder::sourceIsBipolar(moder::ModSource::EnvSeq2, p) && !moder::sourceIsBipolar(moder::ModSource::EnvSeq1, p),
              "env seq polarity follows its setting");
    }
    { // envelope sequencer -> slot level: a one-shot ramp down silences the voice after its unit
        moder::SynthParameters p = base;
        p.osc[0].slots[0].level = 0.0f;
        auto& s = p.envSeq[0];
        s.sync = false;
        s.rateHz = 10.0f; // a unit = 0.1 s
        s.mode = moder::EnvSeqMode::OneShot;
        s.shape.count = 2;
        s.shape.points[0] = {0.0f, 1.0f, 0.0f};
        s.shape.points[1] = {1.0f, 0.0f, 0.0f};
        p.mod.count = 1;
        p.mod.routes[0] = {moder::ModSource::EnvSeq1, moder::ModTarget{moder::ModParam::SlotLevel, 0, 0}, 1.0f, false};
        moder::Synth synth;
        synth.prepare(48000.0, 512);
        synth.setParameters(p);
        synth.noteOn(60, 1.0f);
        std::vector<float> l(2400), r(2400);
        float* ch[] = {l.data(), r.data()};
        synth.render(ch, 2, 0, 2400); // 50 ms: half way down
        float early = 0.0f;
        for (float v : l)
            early = std::max(early, std::abs(v));
        for (int b = 0; b < 4; ++b)
            synth.render(ch, 2, 0, 2400); // 250 ms: past the end
        float late = 0.0f;
        for (float v : l)
            late = std::max(late, std::abs(v));
        CHECK(early > 0.01f && late < 1e-3f, "env seq level: early %g late %g", double(early), double(late));
    }
    { // mod sequencer -> slot level: on / off steps at 4 steps per second gate the sound
        moder::SynthParameters p = base;
        p.osc[0].slots[0].level = 0.0f;
        auto& s = p.modSeq[0];
        s.sync = false;
        s.rateHz = 4.0f;
        s.length = 2;
        s.steps[0] = 1.0f;
        s.steps[1] = 0.0f;
        route(p, moder::ModSource::ModSeq1, moder::ModParam::SlotLevel, 1.0f);
        Rig r(p);
        auto peak = [&](int from, int to) {
            float m = 0.0f;
            for (int i = from; i < to; ++i)
                m = std::max(m, std::abs(r.out[static_cast<size_t>(i)]));
            return m;
        };
        const float on = peak(2000, 10000), off = peak(14000, 22000); // step 0: 0..12000, step 1: 12000..24000
        CHECK(on > 0.05f && off < 1e-3f, "mod sequencer gate: on %g, off %g", double(on), double(off));
    }
    { // Env Gate: a mod sequencer opens / closes / retriggers the amp envelope while the key is held
        auto peakOf = [](const std::vector<float>& x, int from, int to) {
            float m = 0.0f;
            for (int i = from; i < to; ++i)
                m = std::max(m, std::abs(x[static_cast<size_t>(i)]));
            return m;
        };
        moder::SynthParameters p = base;
        p.env1.release = 0.005f;
        auto& s = p.modSeq[0];
        s.sync = false;
        s.rateHz = 4.0f; // 12000 samples per step
        s.length = 3;
        s.steps[0] = 1.0f;
        s.steps[1] = 0.0f; // closed: the envelope releases
        s.steps[2] = 1.0f;
        s.gate = 1.0f;
        route(p, moder::ModSource::ModSeq1, moder::ModParam::EnvGate, 0.5f, 0);
        Rig r(p, 1.0f, 36000);
        const float a = peakOf(r.out, 2000, 10000), b = peakOf(r.out, 14000, 22000), c = peakOf(r.out, 26000, 34000);
        CHECK(a > 0.05f && b < 1e-3f && c > 0.05f, "env gate on / off / on: %g %g %g", double(a), double(b), double(c));
        CHECK(r.synth.activeVoiceCount() == 1, "the held voice stays alive while its gate is closed");

        // Two open steps in a row with a 50 % gate: closes half way, the next step retriggers
        s.length = 2;
        s.steps[1] = 1.0f;
        s.gate = 0.5f;
        Rig g(p, 1.0f, 24000);
        const float on1 = peakOf(g.out, 1000, 5000), gap = peakOf(g.out, 8000, 11800), on2 = peakOf(g.out, 13000, 17000);
        CHECK(on1 > 0.05f && gap < 1e-3f && on2 > 0.05f, "gate length / retrigger: %g %g %g", double(on1), double(gap), double(on2));

        // Released: the gate does not reopen it
        g.synth.noteOff(57);
        std::vector<float> tail(24000, 0.0f);
        float* ch[] = {tail.data()};
        g.synth.render(ch, 1, 0, 24000);
        CHECK(peakOf(tail, 4000, 24000) < 1e-4f && g.synth.activeVoiceCount() == 0, "key-up releases a gated voice");
    }
    { // Arp sequencer on an Env Gate: transposes only the oscillators on that envelope; an arp opens only its key's voice
        auto hz = [](const std::vector<float>& x, int from) { // rising zero crossings per second
            int n = 0;
            for (size_t i = static_cast<size_t>(from) + 1; i < x.size(); ++i)
                n += x[i - 1] <= 0.0f && x[i] > 0.0f ? 1 : 0;
            return static_cast<double>(n) * 48000.0 / static_cast<double>(x.size() - static_cast<size_t>(from));
        };
        moder::SynthParameters p = base;
        p.modEnv[0] = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
        for (int o = 0; o < 2; ++o) {
            p.osc[static_cast<size_t>(o)].slots[0].table = &moder::builtinWavetable(moder::Waveform::Sine);
            p.osc[static_cast<size_t>(o)].slots[0].level = 1.0f;
        }
        p.osc[1].ampEnv = 1; // envelope 2, gated by Arp Seq 1
        route(p, moder::ModSource::ArpSeq1, moder::ModParam::EnvGate, 0.5f, 1);
        auto play = [&](const moder::SynthParameters& sp, int arpNote) {
            moder::Synth synth;
            synth.prepare(48000.0, 512);
            synth.setParameters(sp);
            moder::ArpSeqOutput out;
            out.open = true;
            out.count = 1;
            out.semitones = 12;
            out.note = arpNote;
            synth.setArpSeq(0, out);
            synth.noteOn(57, 1.0f); // 220 Hz
            std::vector<float> x(24000, 0.0f);
            float* ch[] = {x.data()};
            synth.render(ch, 1, 0, 24000);
            return x;
        };
        moder::SynthParameters only1 = p, only0 = p;
        only1.osc[0].slots[0].level = 0.0f;
        only0.osc[1].slots[0].level = 0.0f;
        const double gated = hz(play(only1, -1), 2400), key = hz(play(only0, -1), 2400);
        CHECK(std::abs(gated - 440.0) < 5.0, "the gated oscillator plays the step (+12): %.1f Hz", gated);
        CHECK(std::abs(key - 220.0) < 5.0, "the other oscillator plays the key: %.1f Hz", key);
        // The arp picked another key: this voice's gated oscillator stays closed (compared with it switched off,
        // so the start-up level smoothing of the other oscillator does not count)
        moder::SynthParameters none = only1;
        none.osc[1].slots[0].level = 0.0f;
        const auto other = play(only1, 60), silent = play(none, 60);
        float m = 0.0f;
        for (size_t i = 0; i < other.size(); ++i)
            m = std::max(m, std::abs(other[i] - silent[i]));
        CHECK(m < 1e-4f, "arp on another key: the voice's gated oscillator is silent (%g)", double(m));
        const double mine = hz(play(only1, 57), 2400);
        CHECK(std::abs(mine - 440.0) < 5.0, "arp on this key: it plays (%.1f Hz)", mine);
    }
    { // a route with nothing to do (amount 0) changes nothing, bit for bit
        moder::SynthParameters p = base;
        route(p, moder::ModSource::Lfo1, moder::ModParam::SlotLevel, 0.0f);
        Rig a(base), b(p);
        CHECK(maxDiff(a.out, b.out) == 0.0f, "an idle route changed the output (%g)", maxDiff(a.out, b.out));
    }
    { // velocity -> slot level from 0: loud at velocity 1 (and the amp env scales by velocity too)
        moder::SynthParameters q = base;
        q.osc[0].slots[0].level = 0.0f;
        route(q, moder::ModSource::Velocity, moder::ModParam::SlotLevel, 1.0f);
        Rig slot(q, 1.0f), reference(base, 1.0f);
        CHECK(std::abs(rmsTail(slot.out, 4800) - rmsTail(reference.out, 4800)) < 1e-3, "velocity -> slot level from 0 did not sound");
        moder::SynthParameters lane = base; // and a voice lane's volume from 0
        lane.voicePath.lanes[0].volume = 0.0f;
        route(lane, moder::ModSource::Velocity, moder::ModParam::LaneVolume, 1.0f, moder::kVoicePath, 0);
        Rig laneRig(lane, 1.0f);
        CHECK(std::abs(rmsTail(laneRig.out, 4800) - rmsTail(reference.out, 4800)) < 1e-3, "velocity -> lane volume from 0 did not sound");
    }
    { // a macro -> slot level from 0: silent at 0, full at 1 (macro 6, so the index mapping is exercised)
        moder::SynthParameters q = base;
        q.osc[0].slots[0].level = 0.0f;
        route(q, moder::ModSource::Macro6, moder::ModParam::SlotLevel, 1.0f);
        Rig off(q, 1.0f);
        q.macros[5] = 1.0f;
        Rig on(q, 1.0f), reference(base, 1.0f);
        CHECK(rmsTail(off.out, 4800) < 1e-4, "macro at 0 sounded (%g)", rmsTail(off.out, 4800));
        CHECK(std::abs(rmsTail(on.out, 4800) - rmsTail(reference.out, 4800)) < 1e-3, "macro at 1 -> slot level did not sound");
    }
    { // a bipolar LFO on the voice cutoff makes the level move; the unmodulated filter does not
        moder::SynthParameters p = base;
        p.voicePath.at(0, 0) = filterInsert(moder::FilterLp24, 600.0f);
        moder::SynthParameters q = p;
        q.lfo[0].rateHz = 4.0f;
        route(q, moder::ModSource::Lfo1, moder::ModParam::InsCutoff, 0.3f, moder::kVoicePath, 0, true);
        auto spread = [](const std::vector<float>& x) { // RMS over 10 ms windows: max / min
            double lo = 1e9, hi = 0.0;
            for (size_t w = 4800; w + 480 <= x.size(); w += 480) {
                double s = 0.0;
                for (size_t i = w; i < w + 480; ++i)
                    s += static_cast<double>(x[i]) * x[i];
                lo = std::min(lo, s);
                hi = std::max(hi, s);
            }
            return std::sqrt(hi / std::max(lo, 1e-12));
        };
        Rig still(p), moving(q);
        CHECK(spread(still.out) < 1.2, "unmodulated filter level moved (%.2f)", spread(still.out));
        CHECK(spread(moving.out) > 2.0, "LFO -> cutoff did not move the level (%.2f)", spread(moving.out));
        moder::SynthParameters free = q; // free-running and one-shot LFOs work too
        free.lfo[0].trigger = moder::LfoTrigger::Free;
        Rig freeRig(free);
        CHECK(spread(freeRig.out) > 2.0, "free LFO -> cutoff did not move the level");
    }
    { // envelope 2 -> pitch: +12 semitones at the peak, decaying to 0 (sustain 0)
        moder::SynthParameters p = base;
        p.osc[0].slots[0].table = &moder::builtinWavetable(moder::Waveform::Sine);
        p.modEnv[0] = {0.0f, 0.2f, 0.05f, 0.0f, 0.1f}; // hold 200 ms, then a fast decay
        route(p, moder::ModSource::Env2, moder::ModParam::OscPitch, 0.25f); // 25 % of 48 semitones = 12
        Rig r(p);
        const double note = 220.0;
        std::vector<float> early(r.out.begin() + 480, r.out.begin() + 8640), late(r.out.begin() + 14400, r.out.end());
        CHECK(toneAmp(early, 0, 2.0 * note) > 0.5 * toneAmp(early, 0, note) + 0.05, "env 2 -> pitch: no octave up early");
        CHECK(toneAmp(late, 0, note) > 0.1 && toneAmp(late, 0, 2.0 * note) < 0.02, "env 2 -> pitch: not back at the note later");

        p.envAmount[1] = 0.0f; // amount 0 silences env 2 as a source
        Rig quiet(p);
        std::vector<float> q(quiet.out.begin() + 480, quiet.out.begin() + 8640);
        CHECK(toneAmp(q, 0, note) > 0.1 && toneAmp(q, 0, 2.0 * note) < 0.02, "env 2 amount 0 still moved the pitch");
    }
    { // envelope 8 (appended source) -> pitch works like env 2
        moder::SynthParameters p = base;
        p.osc[0].slots[0].table = &moder::builtinWavetable(moder::Waveform::Sine);
        p.modEnv[6] = {0.0f, 0.2f, 0.05f, 0.0f, 0.1f};
        route(p, moder::ModSource::Env8, moder::ModParam::OscPitch, 0.25f);
        Rig r(p);
        std::vector<float> early(r.out.begin() + 480, r.out.begin() + 8640);
        CHECK(toneAmp(early, 0, 440.0) > 0.5 * toneAmp(early, 0, 220.0) + 0.05, "env 8 -> pitch: no octave up early");
    }
    { // the display offset reports the destination's sum (two routes on one destination)
        moder::SynthParameters p = base;
        route(p, moder::ModSource::Velocity, moder::ModParam::SlotPan, 0.25f);
        route(p, moder::ModSource::Velocity, moder::ModParam::SlotPan, 0.5f);
        Rig r(p, 1.0f, 960);
        int v = 0;
        while (v < moder::Synth::kMaxVoices && !r.synth.voice(v).isActive())
            ++v;
        CHECK(v < moder::Synth::kMaxVoices && std::abs(r.synth.voice(v).modOffset(1) - 0.75f) < 1e-5f, "route offset display wrong");
        CHECK(r.synth.modPlan().numTargets == 1 && r.synth.modPlan().numRoutes == 2, "routes on one destination not grouped");
    }
    { // invalid addresses are dropped, not crashed on
        moder::SynthParameters p = base;
        route(p, moder::ModSource::Lfo2, moder::ModParam::InsCutoff, 1.0f, 12, 0);
        route(p, moder::ModSource::Lfo2, moder::ModParam::SlotLevel, 1.0f, 0, 9);
        Rig r(p, 1.0f, 960);
        CHECK(r.synth.modPlan().numRoutes == 0, "invalid routes kept");
    }
    { // global destinations: only global sources reach them; a global LFO runs without notes, per control block
        moder::SynthParameters p = base;
        p.lfo[0].rateHz = 10.0f;
        route(p, moder::ModSource::Lfo1, moder::ModParam::BusFx, 1.0f, 5, 3, true);  // per-voice LFO: can't work
        route(p, moder::ModSource::Velocity, moder::ModParam::BusVolume, 1.0f, 1);    // per-voice: can't work
        route(p, moder::ModSource::Macro2, moder::ModParam::BusPan, -0.5f, 0);        // global: works
        moder::Synth s;
        s.prepare(48000.0, 512);
        s.setParameters(p);
        CHECK(!s.routeWorks(0) && !s.routeWorks(1) && s.routeWorks(2) && s.routeIsGlobal(2), "global route rules (voice LFO)");
        p.lfo[0].global = true;
        p.macros[1] = 1.0f;
        s.setParameters(p);
        CHECK(s.routeWorks(0) && s.routeIsGlobal(0) && !s.routeWorks(1), "global LFO did not reach the global destination");
        CHECK(s.modPlan().numRoutes == 0 && s.modPlan().numGlobalTargets == 2, "global routes leaked into the voice plan");
        std::vector<float> out(512, 0.0f);
        float* ch[] = {out.data()};
        float lo = 1.0f, hi = -1.0f;
        for (int b = 0; b < 20; ++b) { // no note: the global LFO runs anyway
            s.beginBlock();
            s.render(ch, 1, 0, 512);
            for (int i = 0; i < 512; i += 32) {
                lo = std::min(lo, s.globalOffsetAt(0, i));
                hi = std::max(hi, s.globalOffsetAt(0, i));
            }
            CHECK(std::abs(s.globalOffsetAt(1, 100) + 0.5f) < 1e-5f, "macro -> bus pan offset %f", double(s.globalOffsetAt(1, 100)));
        }
        CHECK(lo < -0.8f && hi > 0.8f, "global LFO did not swing the effect setting (%f..%f)", double(lo), double(hi));
        CHECK(std::abs(s.globalModOffset(0) - s.globalOffsetAt(0, 511)) < 1e-6f, "display offset is not the latest block's");
    }
    { // a global LFO: every voice reads the same value; a note retriggers it, a legato one (mono) does not
        moder::SynthParameters p = base;
        p.lfo[0].global = true;
        p.lfo[0].rateHz = 1.0f;
        route(p, moder::ModSource::Lfo1, moder::ModParam::SlotPan, 0.5f, 0, 0, true);
        moder::Synth s;
        s.prepare(48000.0, 512);
        s.setParameters(p);
        std::vector<float> out(4800, 0.0f);
        float* ch[] = {out.data()};
        s.noteOn(57, 1.0f);
        s.render(ch, 1, 0, 4800);
        const double before = s.globalLfoPhase(0);
        CHECK(before > 0.05, "global LFO did not run (%f)", before);
        s.noteOn(60, 1.0f); // poly: retriggers
        s.render(ch, 1, 0, 32);
        CHECK(s.globalLfoPhase(0) < 0.01, "a note did not retrigger the global LFO (%f)", s.globalLfoPhase(0));
        s.render(ch, 1, 0, 4800);
        float first = 2.0f;
        bool same = true;
        for (int v = 0; v < moder::Synth::kMaxVoices; ++v)
            if (s.voice(v).isActive()) {
                const float o = s.voice(v).modOffset(0);
                same = same && (first > 1.5f || std::abs(o - first) < 1e-6f);
                first = o;
            }
        CHECK(same && first < 1.5f, "voices read different global LFO values");

        p.voiceMode = moder::VoiceMode::Mono;
        s.setParameters(p);
        s.allNotesOff();
        s.render(ch, 1, 0, 4800);
        s.noteOn(48, 1.0f); // from silence: retriggers
        s.render(ch, 1, 0, 4800);
        const double held = s.globalLfoPhase(0);
        s.noteOn(50, 1.0f); // legato: carries on
        s.render(ch, 1, 0, 32);
        CHECK(s.globalLfoPhase(0) > held, "a legato note retriggered the global LFO (%f after %f)", s.globalLfoPhase(0), held);
    }
}

void testMultiOscillator() {
    std::puts("synth: several oscillators, voice path");
    auto render = [](const moder::SynthParameters& p) {
        moder::Synth synth;
        synth.prepare(48000.0, 512);
        synth.setParameters(p);
        synth.noteOn(57, 1.0f);
        std::vector<float> out(9600);
        float* ch[] = {out.data()};
        synth.render(ch, 1, 0, 9600);
        return rmsTail(out, 4800);
    };
    moder::SynthParameters one;
    one.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
    moder::SynthParameters second = one;
    second.osc[0].slots = {};
    second.osc[1].slots[0].table = &moder::builtinWavetable(moder::Waveform::Saw);
    second.osc[1].slots[0].level = 1.0f;
    moder::SynthParameters both = one;
    both.osc[1].slots[0] = second.osc[1].slots[0];
    const double a = render(one), b = render(second), c = render(both);
    CHECK(std::abs(a - b) < 1e-4, "osc 2 alone (%f) differs from osc 1 alone (%f)", b, a);
    CHECK(std::abs(c - 2.0 * a) < 1e-3, "two identical oscillators did not add up: %f vs 2 x %f", c, a);

    moder::SynthParameters muted = both;
    muted.osc[1].muted = true;
    CHECK(std::abs(render(muted) - a) < 1e-4, "muted osc still sounded");

    moder::SynthParameters filtered = one; // voice path low-pass well below the note: almost silent
    filtered.voicePath.at(0, 0) = filterInsert(moder::FilterLp24, 20.0f);
    CHECK(render(filtered) < 0.05 * a, "voice path filter had no effect");
    moder::SynthParameters otherLane = filtered; // the slot feeds voice lane 2 instead: the lane 1 filter is bypassed
    otherLane.osc[0].slots[0].lanes = 0b10;
    CHECK(std::abs(render(otherLane) - a) < 1e-4, "slot on lane 2 still went through lane 1");
    moder::SynthParameters bothLanes = one; // a slot on two (empty) lanes is there twice
    bothLanes.osc[0].slots[0].lanes = 0b11;
    CHECK(std::abs(render(bothLanes) - 2.0 * a) < 1e-3, "slot on two lanes did not double");
    moder::SynthParameters noLane = one; // a slot on no lane is silent
    noLane.osc[0].slots[0].lanes = 0;
    CHECK(render(noLane) < 1e-9, "slot on no lane sounded");
    moder::SynthParameters twoOscs = both; // two oscillators' slots on different voice lanes: only one is filtered
    twoOscs.voicePath.at(0, 0) = filterInsert(moder::FilterLp24, 20.0f);
    twoOscs.osc[1].slots[0].lanes = 0b100;
    CHECK(std::abs(render(twoOscs) - a) < 0.05 * a, "osc 2's slot on voice lane 3 went through voice lane 1 (%f vs %f)", render(twoOscs), a);
}

} // namespace

// Amplitude of the partial at hz (single-bin DFT over a whole number of cycles of base, the lowest partial
// spacing (default: hz), so the other partials don't leak in).
double partialAmp(const std::vector<float>& x, double fs, double hz, size_t from = 0, double base = 0.0) {
    const double b = base > 0.0 ? base : hz;
    const auto len = static_cast<size_t>(std::floor(static_cast<double>(x.size() - from) * b / fs) * fs / b);
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const double ph = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / fs;
        re += x[from + i] * std::cos(ph);
        im += x[from + i] * std::sin(ph);
    }
    return len > 0 ? 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(len) : 0.0;
}

void testDx7() {
    std::puts("dx7: sysex parsing, voice conversion, output levels, envelopes, velocity, transpose, feedback");
    namespace dx = moder::dx7;
    const double fs = 48000.0;
    const auto* sine = &moder::builtinWavetable(moder::Waveform::Sine);

    { // a square LFO (FUNK BASS2: speed 44, AM) ramps its edges instead of stepping: no clicks
        dx::Lfo lfo;
        lfo.set(44, 0, 3, true, fs);
        lfo.keyDown(0.0);
        double prev = -1.0, maxStep = 0.0, lo = 1.0, hi = 0.0;
        for (int i = 0; i < 48000; ++i) {
            double v = 0.0, d = 0.0;
            lfo.process(v, d);
            if (prev >= 0.0)
                maxStep = std::max(maxStep, std::abs(v - prev));
            prev = v;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        CHECK(maxStep < 0.02, "square LFO step %g", maxStep);
        CHECK(lo < 0.01 && hi > 0.99, "square LFO range %g..%g", lo, hi);
    }

    { // a packed bank: header, 32 voices, checksum; fields land where they should
        std::vector<std::uint8_t> sx = {0xF0, 0x43, 0x00, 0x09, 0x20, 0x00};
        for (int v = 0; v < 32; ++v) {
            std::array<std::uint8_t, 128> p{};
            p[0] = 10; p[7] = 20;                               // OP6 R1, L4
            p[11] = 2 | (3 << 2);                               // OP6 curves
            p[12] = 5 | (9 << 3);                               // OP6 rate scale, detune
            p[13] = 1 | (6 << 2);                               // OP6 AMS, velocity
            p[14] = 88;                                         // OP6 output level
            p[15] = 1 | (17 << 1);                              // OP6 fixed, coarse
            p[16] = 42;
            p[5 * 17 + 14] = 77;                                // OP1 output level
            p[110] = 21; p[111] = 6 | (1 << 3);                 // algorithm 22, feedback 6, key sync
            p[116] = 1 | (4 << 1) | (5 << 4);                   // LFO sync, sine, PMS 5
            p[117] = 36;
            const char* name = "TEST VOICE";
            for (int i = 0; i < 10; ++i)
                p[static_cast<size_t>(118 + i)] = static_cast<std::uint8_t>(name[i]);
            p[118] = static_cast<std::uint8_t>('A' + v % 26);
            sx.insert(sx.end(), p.begin(), p.end());
        }
        sx.push_back(0);
        sx.push_back(0xF7);
        const auto voices = dx::parseSysex(sx.data(), sx.size());
        CHECK(voices.size() == 32, "bank: %zu voices", voices.size());
        if (voices.size() == 32) {
            const auto& v = voices[3];
            CHECK(dx::voiceName(v) == "DEST VOICE", "bank: name '%s'", dx::voiceName(v).c_str());
            CHECK(v[0] == 10 && v[7] == 20 && v[dx::OpLeftCurve] == 2 && v[dx::OpRightCurve] == 3, "bank: rates / curves");
            CHECK(v[dx::OpRateScale] == 5 && v[dx::OpDetune] == 9 && v[dx::OpAmpModSens] == 1 && v[dx::OpVelSens] == 6, "bank: packed bits");
            CHECK(v[dx::OpOutputLevel] == 88 && v[dx::OpMode] == 1 && v[dx::OpCoarse] == 17 && v[dx::OpFine] == 42, "bank: oscillator");
            CHECK(v[static_cast<size_t>(dx::opBase(0) + dx::OpOutputLevel)] == 77, "bank: OP1 is stored last");
            CHECK(v[dx::Algorithm] == 21 && v[dx::Feedback] == 6 && v[dx::OscSync] == 1, "bank: algorithm / feedback");
            CHECK(v[dx::LfoSync] == 1 && v[dx::LfoWave] == 4 && v[dx::PitchModSens] == 5 && v[dx::Transpose] == 36, "bank: lfo");
        }
        std::vector<std::uint8_t> bare(sx.begin() + 6, sx.begin() + 6 + 4096); // headerless VMEM
        CHECK(dx::parseSysex(bare.data(), bare.size()).size() == 32, "bare bank");
        std::vector<std::uint8_t> single = {0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B};
        const auto init = dx::initVoice();
        single.insert(single.end(), init.begin(), init.end());
        single.push_back(0);
        single.push_back(0xF7);
        const auto one = dx::parseSysex(single.data(), single.size());
        CHECK(one.size() == 1 && dx::voiceName(one[0]) == "INIT VOICE", "single voice dump");
        CHECK(dx::parseSysex(single.data(), 20).empty(), "truncated dump: nothing");
    }

    auto render = [&](const moder::FmSettings& set, double hz, float velocity, int len, int releaseAt = -1) {
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r = constantSlot(sine, 1.0f);
        r.fm = &set;
        r.fmAmount = set.amount;
        r.fmFeedback = set.feedback;
        for (size_t k = 0; k < r.fmLevel.size(); ++k)
            r.fmLevel[k] = set.ops[k].level;
        r.oversample = 1;
        auto osc = std::make_unique<moder::SlotOscillator>();
        osc->prepare(fs, 64);
        osc->setFrequency(hz);
        osc->resetPhase();
        osc->noteOn(velocity);
        std::vector<float> l(static_cast<size_t>(len), 0.0f), rr(static_cast<size_t>(len), 0.0f);
        for (int i = 0; i < len; i += 64) {
            if (releaseAt >= 0 && i == releaseAt)
                osc->noteOff();
            osc->render(l.data() + i, rr.data() + i, std::min(64, len - i), slots);
        }
        return l;
    };
    auto rms = [](const std::vector<float>& x, size_t from, size_t to) {
        double s = 0.0;
        for (size_t i = from; i < to; ++i)
            s += static_cast<double>(x[i]) * x[i];
        return std::sqrt(s / static_cast<double>(std::max<size_t>(1, to - from)));
    };
    const int n = 1 << 14;

    { // init voice: one sine at full level
        moder::FmSettings set;
        dx::toFmSettings(dx::initVoice(), set);
        CHECK(set.dx.on && set.out[0] > 0.0f, "init voice: dx mode, operator 1 heard");
        const auto x = render(set, 440.0, 1.0f, n);
        CHECK(std::abs(partialAmp(x, fs, 440.0) - 1.0) < 0.03, "init voice: fundamental %.4f", partialAmp(x, fs, 440.0));
        CHECK(partialAmp(x, fs, 880.0) < 3e-3, "init voice: 2nd harmonic %.4f", partialAmp(x, fs, 880.0)); // (the attack's step)
        // output level 90 is 9 * 32 / 256 octaves of level (~6.8 dB) below 99
        auto v = dx::initVoice();
        v[static_cast<size_t>(dx::opBase(0) + dx::OpOutputLevel)] = 90;
        moder::FmSettings quiet;
        dx::toFmSettings(v, quiet);
        const double ratio = partialAmp(render(quiet, 440.0, 1.0f, n), fs, 440.0) / partialAmp(x, fs, 440.0);
        CHECK(std::abs(ratio - std::exp2(-9.0 * 32.0 / 256.0)) < 0.02, "output level 90: %.4f", ratio);
        // transpose +12: an octave up
        v = dx::initVoice();
        v[dx::Transpose] = 36;
        moder::FmSettings up;
        dx::toFmSettings(v, up);
        const auto u = render(up, 440.0, 1.0f, n);
        CHECK(partialAmp(u, fs, 880.0) > 0.9 && partialAmp(u, fs, 440.0) < 0.01, "transpose: %.3f at 880", partialAmp(u, fs, 880.0));
    }
    { // envelope: decay to L2 0, release to L4 0
        auto v = dx::initVoice();
        const int b = dx::opBase(0);
        v[static_cast<size_t>(b + dx::OpR2)] = 60;
        v[static_cast<size_t>(b + dx::OpL2)] = 0;
        v[static_cast<size_t>(b + dx::OpL3)] = 0;
        moder::FmSettings set;
        dx::toFmSettings(v, set);
        const auto x = render(set, 440.0, 1.0f, 1 << 16);
        const double early = rms(x, 0, 2048), late = rms(x, x.size() - 4096, x.size());
        CHECK(early > 0.3 && late < 0.1 * early, "decay: %.4f -> %.4f", early, late);
        v = dx::initVoice();
        v[static_cast<size_t>(b + dx::OpR4)] = 70;
        dx::toFmSettings(v, set);
        const auto r = render(set, 440.0, 1.0f, 1 << 16, 4096);
        const double held = rms(r, 0, 4096), after = rms(r, r.size() - 4096, r.size());
        CHECK(held > 0.5 && after < 0.05 * held, "release: %.4f -> %.4f", held, after);
        const double rel = dx::releaseSeconds({99, 99, 99, 70}, {99, 99, 99, 0}, 99 << 5, 0);
        CHECK(rel > 0.02 && rel < 5.0, "release time estimate %.3f s", rel);
    }
    { // velocity sensitivity 7: soft notes are quieter, sensitivity 0: not
        auto v = dx::initVoice();
        v[static_cast<size_t>(dx::opBase(0) + dx::OpVelSens)] = 7;
        moder::FmSettings set;
        dx::toFmSettings(v, set);
        const double soft = partialAmp(render(set, 440.0, 0.3f, n), fs, 440.0), hard = partialAmp(render(set, 440.0, 1.0f, n), fs, 440.0);
        CHECK(soft < 0.5 * hard, "velocity 7: %.4f vs %.4f", soft, hard); // (as on a DX7, a hard note is louder than with 0)
        dx::toFmSettings(dx::initVoice(), set);
        const double flatSoft = partialAmp(render(set, 440.0, 0.3f, n), fs, 440.0), flatHard = partialAmp(render(set, 440.0, 1.0f, n), fs, 440.0);
        CHECK(std::abs(flatSoft - flatHard) < 0.01, "velocity 0: %.4f vs %.4f", flatSoft, flatHard);
    }
    { // retrigger while sounding (repeated notes, stolen voices): no step in the output
        auto v = dx::initVoice();
        v[static_cast<size_t>(dx::opBase(0) + dx::OpR1)] = 66; // a FUNK BASS-like carrier: medium attack, slow decay
        v[static_cast<size_t>(dx::opBase(0) + dx::OpR2)] = 38;
        v[static_cast<size_t>(dx::opBase(0) + dx::OpL2)] = 0;
        moder::FmSettings set;
        dx::toFmSettings(v, set);
        moder::SlotRamps slots{};
        slots[0] = constantSlot(sine, 1.0f);
        slots[0].fm = &set;
        slots[0].fmAmount = 1.0f;
        slots[0].fmFeedback = 1.0f;
        for (size_t k = 0; k < 6; ++k)
            slots[0].fmLevel[k] = 1.0f;
        slots[0].oversample = 1;
        auto osc = std::make_unique<moder::SlotOscillator>();
        osc->prepare(fs, 64);
        osc->setFrequency(110.0);
        osc->resetPhase();
        osc->noteOn(1.0f);
        const int len = 1 << 14, at = 6400; // retrigger ~133 ms in, mid-cycle
        std::vector<float> l(static_cast<size_t>(len)), r(static_cast<size_t>(len));
        for (int i = 0; i < len; i += 64) {
            if (i == at) { // as Voice::noteOn does for a voice that is still sounding
                osc->resetPhase();
                osc->noteOn(1.0f);
            }
            osc->render(l.data() + i, r.data() + i, 64, slots);
        }
        float before = 0.0f, across = 0.0f;
        for (int i = 1; i < len; ++i) {
            const float d = std::abs(l[static_cast<size_t>(i)] - l[static_cast<size_t>(i - 1)]);
            (i >= at - 2 && i <= at + 2 ? across : before) = std::max(i >= at - 2 && i <= at + 2 ? across : before, d);
        }
        CHECK(across < 1.5f * before + 1e-3f, "retrigger step %.4f vs largest step otherwise %.4f", across, before);
    }
    { // algorithm 1 with modulators and feedback 7, LFO on: harmonics, finite, bounded
        auto v = dx::initVoice();
        v[dx::Feedback] = 7;
        v[static_cast<size_t>(dx::opBase(1) + dx::OpOutputLevel)] = 80; // 2 -> 1
        v[static_cast<size_t>(dx::opBase(5) + dx::OpOutputLevel)] = 99; // 6 feeds back into itself, 6 -> 5 -> 4 -> 3 (silent 5, 4)
        v[dx::LfoPmd] = 50;
        v[dx::LfoAmd] = 50;
        v[static_cast<size_t>(dx::opBase(0) + dx::OpAmpModSens)] = 3;
        v[dx::LfoSpeed] = 70;
        moder::FmSettings set;
        dx::toFmSettings(v, set);
        CHECK(std::abs(set.mod[5][5] - 1.0f) < 1e-6f, "feedback 7 = full cell");
        CHECK(dx::feedbackFromCell(set.mod[5][5]) == 7 && dx::feedbackFromCell(dx::feedbackCell(3)) == 3, "feedback round trip");
        const auto x = render(set, 220.0, 1.0f, n);
        bool finite = true;
        float peak = 0.0f;
        for (float s : x) {
            finite = finite && std::isfinite(s);
            peak = std::max(peak, std::abs(s));
        }
        CHECK(finite && peak < 2.5f, "fm voice: finite %d, peak %.3f", finite ? 1 : 0, peak);
        CHECK(partialAmp(x, fs, 440.0) > 0.01, "fm voice: harmonics %.4f", partialAmp(x, fs, 440.0));
    }
}

void testFmImport() {
    std::puts("fm import: .opm text banks, .tfi / .vgi patches, 4-op algorithms onto classic ones");
    namespace dx = moder::dx7;
    namespace fi = moder::fmimport;
    const std::string opm = "//comment\n@:0 Win Lead\nLFO:   0  64  64  2    0\n// PAN FL CON AMS PMS SLOT NE\n"
                            "CH: 64  7   4   0   0  127  0\n"
                            "M1: 20   6   0  6   2  24  0   1   6   0      0\n"
                            "C1: 20  18   0  8   0   0  0   1   4   0      0\n"
                            "M2: 20   9   0  9   1  24  0   0   2   0      0\n"
                            "C2: 31  18   5  8   0  10  0   3   0   2      0\n"
                            "@:1 CH2\nCH: 64 0 7 0 0 127 0\n";
    const auto patches = fi::parseOpm(opm);
    CHECK(patches.size() == 2 && patches[0].name == "Win Lead" && patches[0].algorithm == 4 && patches[0].feedback == 7,
          "opm: %d patches", static_cast<int>(patches.size()));
    CHECK(patches[0].ops[0].dt1 == -2 && patches[0].ops[3].mul == 3 && patches[0].ops[3].dt2 == 2, "opm: operator fields");
    CHECK(patches[0].model == moder::FmChipModel::Arcade4 && patches[0].voice.amd == 64 && patches[0].voice.lfoWave == 2, "opm: arcade, lfo");
    const auto v = fi::toClassic(patches[0]);
    // algorithm 4 (two pairs) = classic 5; M1 = op 6 (feedback), C1 = op 5, M2 = op 4, C2 = op 3; ops 1, 2 silent
    CHECK(v[dx::Algorithm] == 4 && v[dx::Feedback] == 7, "opm: algorithm %d feedback %d", v[dx::Algorithm], v[dx::Feedback]);
    CHECK(v[static_cast<size_t>(dx::opBase(0) + dx::OpOutputLevel)] == 0 && v[static_cast<size_t>(dx::opBase(1) + dx::OpOutputLevel)] == 0,
          "opm: unused operators silent");
    CHECK(v[static_cast<size_t>(dx::opBase(5) + dx::OpOutputLevel)] == 75 && v[static_cast<size_t>(dx::opBase(4) + dx::OpOutputLevel)] == 99,
          "opm: total level to output level");
    const auto* c2 = v.data() + dx::opBase(2);
    CHECK(c2[dx::OpCoarse] == 3 && c2[dx::OpFine] == 57 && c2[dx::OpR1] == 99 && c2[dx::OpL3] == 0 && c2[dx::OpR3] > 0,
          "opm: ratio, attack, decay 2");
    CHECK(fi::toClassic(patches[1])[dx::Algorithm] == 31 && dx::voiceName(v) == "Win Lead", "opm: all-carrier algorithm, name");
    // routing: feedback on M1 (engine op 6), every modulation from a higher operator to a lower one, carriers per algorithm
    static constexpr std::array<int, 8> carriers4 = {1, 1, 1, 1, 2, 3, 3, 4};
    for (int a = 0; a < 8; ++a) {
        fi::ChipPatch p;
        p.algorithm = a;
        p.feedback = 7;
        moder::FmMatrix mod{};
        std::array<float, moder::kNumFmOps> out{};
        fi::routing(p, mod, out);
        int heard = 0;
        bool downward = true;
        for (int t = 0; t < 6; ++t) {
            heard += out[static_cast<size_t>(t)] > 0.0f ? 1 : 0;
            for (int f = 0; f < 6; ++f)
                if (f != t && mod[static_cast<size_t>(t)][static_cast<size_t>(f)] > 0.0f)
                    downward = downward && f > t;
        }
        CHECK(std::abs(mod[5][5] - 1.0f) < 1e-6f && downward && heard == carriers4[static_cast<size_t>(a)],
              "alg %d: feedback %.2f, downward %d, %d carriers", a, double(mod[5][5]), downward ? 1 : 0, heard);
    }

    std::vector<std::uint8_t> tfi(42, 0);
    tfi[0] = 2;
    tfi[1] = 5;
    for (int i = 0; i < 4; ++i) {
        auto* o = tfi.data() + 2 + i * 10;
        o[0] = 1; o[1] = 3; o[2] = static_cast<std::uint8_t>(i == 3 ? 0 : 30); o[4] = 31; o[7] = 10; o[9] = 10;
    }
    const auto tv = fi::parseFile(".tfi", tfi.data(), tfi.size(), "PATCH");
    CHECK(tv.size() == 1 && tv[0].model == moder::FmChipModel::Console4 && tv[0].algorithm == 2 && tv[0].feedback == 5
              && tv[0].ops[0].ssg == 10 && tv[0].name == "PATCH" && fi::toClassic(tv[0])[dx::Feedback] == 5, "tfi patch");
    std::vector<std::uint8_t> vgi(47, 0);
    vgi[0] = 7;
    vgi[2] = 0x23;
    const auto vv = fi::parseFile(".vgi", vgi.data(), vgi.size(), "V");
    CHECK(vv.size() == 1 && vv[0].voice.pms == 3 && vv[0].voice.ams == 2 && fi::parseFile(".vgi", vgi.data(), 40, "V").empty(), "vgi patch");
    // .sbi: 2-op PC, the chip's register bytes
    std::vector<std::uint8_t> sbi(52, 0);
    std::memcpy(sbi.data(), "SBI\x1a", 4);
    std::memcpy(sbi.data() + 4, "ORGAN", 5);
    sbi[36] = 0x21;           // mod: EGT, MUL 1
    sbi[37] = 0xA2;           // car: AM, EGT, MUL 2
    sbi[38] = 0x8F;           // mod: KSL bits 2, TL 15
    sbi[40] = 0xF2;           // mod: AR 15, DR 2
    sbi[43] = 0x5A;           // car: SL 5, RR 10
    sbi[44] = 1; sbi[45] = 6; // waves
    sbi[46] = 0x0B;           // FB 5, AM connection
    const auto sv = fi::parseFile(".sbi", sbi.data(), sbi.size(), "X");
    CHECK(sv.size() == 1 && sv[0].model == moder::FmChipModel::Pc && sv[0].name == "ORGAN" && sv[0].algorithm == 1 && sv[0].feedback == 5
              && sv[0].ops[0].tl == 15 && sv[0].ops[0].ar == 15 && sv[0].ops[0].ksl == 1 && sv[0].ops[1].am && sv[0].ops[1].mul == 2
              && sv[0].ops[1].sl == 5 && sv[0].ops[1].rr == 10 && sv[0].ops[0].wave == 1 && sv[0].ops[1].wave == 6 && sv[0].numOps() == 2,
          "sbi patch");
    // the library's packed form round-trips
    fi::ChipPatch back;
    CHECK(fi::unpack(fi::pack(sv[0]), back) && back.name == "ORGAN" && back.ops[1].wave == 6 && back.feedback == 5 && back.model == moder::FmChipModel::Pc
              && fi::unpack(fi::pack(patches[0]), back) && back.ops[0].dt1 == -2 && back.voice.amd == 64,
          "packed round trip");
    fi::Packed zero{};
    CHECK(!fi::unpack(zero, back), "a classic voice's empty chip slot is not a chip patch");

    // .y12: a console register dump
    std::vector<std::uint8_t> y12(128, 0);
    for (int i = 0; i < 4; ++i) {
        auto* o = y12.data() + i * 16;
        o[0] = static_cast<std::uint8_t>(0x50 | (i + 1)); // DT -1, MUL i + 1
        o[1] = static_cast<std::uint8_t>(i * 10);          // TL
        o[2] = 0x9F;                                        // KS 2, AR 31
        o[3] = 0x85;                                        // AM, D1R 5
        o[4] = 3;                                           // D2R
        o[5] = 0x4A;                                        // SL 4, RR 10
        o[6] = 0x0C;                                        // looping envelope
    }
    y12[64] = 5;
    y12[65] = 6;
    std::memcpy(y12.data() + 80, "SLAP BASS", 9);
    const auto yv = fi::parseFile(".y12", y12.data(), y12.size(), "Y");
    CHECK(yv.size() == 1 && yv[0].algorithm == 5 && yv[0].feedback == 6 && yv[0].name == "SLAP BASS" && yv[0].ops[2].mul == 3
              && yv[0].ops[2].dt1 == -1 && yv[0].ops[3].tl == 30 && yv[0].ops[0].ks == 2 && yv[0].ops[0].am && yv[0].ops[0].d2r == 3
              && yv[0].ops[0].sl == 4 && yv[0].ops[0].rr == 10 && yv[0].ops[0].ssg == 12,
          "y12 patch");
    // .dmp: tracker FM instrument, version 11
    std::vector<std::uint8_t> dmp = {11, 2, 1, 3, 4, 6, 1};
    for (int i = 0; i < 4; ++i)
        for (int b : {2, 20 + i, 31, 8, 5, 7, 1, 1, 4, 2, 0})
            dmp.push_back(static_cast<std::uint8_t>(b));
    const auto dv = fi::parseFile(".dmp", dmp.data(), dmp.size(), "D");
    CHECK(dv.size() == 1 && dv[0].model == moder::FmChipModel::Console4 && dv[0].algorithm == 6 && dv[0].feedback == 4 && dv[0].voice.pms == 3
              && dv[0].voice.ams == 1 && dv[0].ops[1].tl == 21 && dv[0].ops[0].mul == 2 && dv[0].ops[0].dt1 == 1 && dv[0].ops[0].d2r == 2,
          "dmp patch");
    dmp[1] = 8; // the arcade chip's system id
    CHECK(fi::parseFile(".dmp", dmp.data(), dmp.size(), "D")[0].model == moder::FmChipModel::Arcade4, "dmp: arcade system");
    // .op2: 175 PC instruments and names
    std::vector<std::uint8_t> op2(8 + 175 * 68, 0);
    std::memcpy(op2.data(), "#OPL_II#", 8);
    auto* in0 = op2.data() + 8 + 4;
    in0[0] = 0x21; in0[1] = 0xF3; in0[2] = 0x45; in0[3] = 2; in0[4] = 0x40; in0[5] = 0x10; in0[6] = 0x0E;
    in0[7] = 0x01; in0[8] = 0xF5; in0[9] = 0x7F; in0[12] = 0x00;
    std::memcpy(op2.data() + 8 + 175 * 36, "Acoustic Grand", 14);
    const auto ov = fi::parseFile(".op2", op2.data(), op2.size(), "O");
    CHECK(ov.size() == 175 && ov[0].name == "Acoustic Grand" && ov[0].model == moder::FmChipModel::Pc && ov[0].ops[0].ar == 15
              && ov[0].ops[0].d1r == 3 && ov[0].ops[0].sl == 4 && ov[0].ops[0].wave == 2 && ov[0].ops[0].tl == 16 && ov[0].ops[0].ksl == 2
              && ov[0].feedback == 7 && ov[0].algorithm == 0 && ov[1].name.empty() == false,
          "op2 bank: %d instruments", static_cast<int>(ov.size()));
    // .vgm: patches keyed on by the chips; a volume change alone is the same patch
    std::vector<std::uint8_t> vgm(0x40, 0);
    std::memcpy(vgm.data(), "Vgm ", 4);
    vgm[0x08] = 0x50; vgm[0x09] = 0x01; // version 1.50
    vgm[0x34] = 0x0C;                   // data at 0x40
    auto w = [&](std::uint8_t cmd, std::uint8_t reg, std::uint8_t val) { vgm.insert(vgm.end(), {cmd, reg, val}); };
    w(0x52, 0xB0, 0x3A);             // ch 1: feedback 7, algorithm 2
    w(0x52, 0x30, 0x71);             // M1: DT -3, MUL 1
    w(0x52, 0x34, 0x02);             // M2 (register slot 4): MUL 2
    w(0x52, 0x50, 0x1F);             // M1: AR 31
    w(0x52, 0x4C, 0x10);             // C2 TL 16
    w(0x52, 0x28, 0xF0);             // key on ch 1
    vgm.insert(vgm.end(), {0x61, 0x00, 0x10});
    w(0x52, 0x28, 0x00);
    w(0x52, 0x4C, 0x30);             // only the carrier's volume changes
    w(0x52, 0x28, 0xF0);
    w(0x52, 0xB0, 0x07);             // algorithm 7: a new patch
    w(0x52, 0x28, 0xF0);
    w(0x54, 0x20, 0xC4);             // arcade chip ch 1: algorithm 4
    w(0x54, 0x40, 0x05);             // M1 MUL 5
    w(0x54, 0x08, 0x78);             // key on
    w(0x5A, 0xC0, 0x0A);             // PC chip ch 1: feedback 5, FM
    w(0x5A, 0xB0, 0x20);             // key on
    vgm.push_back(0x66);
    const auto gv = fi::parseFile(".vgm", vgm.data(), vgm.size(), "SONIC");
    CHECK(gv.size() == 4, "vgm: %d patches", static_cast<int>(gv.size()));
    if (gv.size() == 4) {
        CHECK(gv[0].model == moder::FmChipModel::Console4 && gv[0].algorithm == 2 && gv[0].feedback == 7 && gv[0].ops[0].dt1 == -3
                  && gv[0].ops[2].mul == 2 && gv[0].ops[0].ar == 31 && gv[0].ops[3].tl == 0 && gv[0].name == "SONIC 1",
              "vgm: console patch (register slots to operators, carrier level folded)");
        CHECK(gv[1].algorithm == 7 && gv[2].model == moder::FmChipModel::Arcade4 && gv[2].algorithm == 4 && gv[2].ops[0].mul == 5
                  && gv[3].model == moder::FmChipModel::Pc && gv[3].feedback == 5,
              "vgm: further patches, arcade and PC chips");
    }
}

void testFmChip() {
    std::puts("fm chip models: envelope generator, looping envelopes, tables, waveforms, LFO, render, character, model conversion");
    namespace fc = moder::fmchip;
    namespace fi = moder::fmimport;
    using M = moder::FmChipModel;
    const double fs = 48000.0;
    const auto* sine = &moder::builtinWavetable(moder::Waveform::Sine);

    CHECK(fc::Envelope::increment(0, 0) == 0 && fc::Envelope::increment(63, 5) == 8 && fc::Envelope::increment(48, 3) == 1
              && fc::Envelope::increment(52, 0) == 2 && fc::Envelope::increment(4, 1) == 0 && fc::Envelope::increment(4, 1u << 10) == 1,
          "rate increments");
    CHECK(fc::keyCode(60) == 16 && fc::keyCode(0) == 0 && fc::keyCode(127) == 30, "key codes");
    CHECK(std::abs(fc::mulRatio(M::Pc, 11) - 10.0) < 1e-9 && fc::mulRatio(M::Arcade4, 0) == 0.5 && std::abs(fc::dt2Ratio(1) - 1.41) < 1e-9, "multipliers");
    CHECK(fc::dt1Hz(M::Console4, 3, 31) > fc::dt1Hz(M::Console4, 3, 0) && fc::dt1Hz(M::Console4, -2, 20) < 0.0 && fc::dt1Hz(M::Pc, 3, 31) == 0.0,
          "detune 1 table");

    auto seconds = [&](int samples) { return samples / fs; };
    { // attack 31 = instant; decay to the sustain level and hold (D2R 0); release to silence; faster rates are faster
        moder::FmOperator::Chip c;
        c.ar = 31; c.d1r = 20; c.sl = 4; c.d2r = 0; c.rr = 8;
        fc::Envelope e;
        e.init(c, M::Arcade4, 16, fs, false);
        const int first = e.process();
        int i = 0, reached = -1;
        for (; i < 48000 * 4; ++i)
            if (e.process() >= (4 << 5) && reached < 0) { reached = i; break; }
        int held = 0;
        for (int j = 0; j < 4800; ++j)
            held = e.process();
        CHECK(first == 0 && reached > 0 && held >= (4 << 5) && held < (4 << 5) + 8 && e.state() == fc::Envelope::Sustain,
              "decay 1 to sustain: first %d, %.3f s, held %d", first, seconds(reached), held);
        c.d1r = 24;
        fc::Envelope f;
        f.init(c, M::Arcade4, 16, fs, false);
        int fast = 0;
        for (; fast < 48000 * 4; ++fast)
            if (f.process() >= (4 << 5))
                break;
        CHECK(fast < reached * 0.4, "4 rate steps faster: %.3f s vs %.3f s", seconds(fast), seconds(reached));
        e.keyOff();
        int rel = 0;
        for (; rel < 48000 * 10; ++rel)
            if (e.process() >= 1023)
                break;
        CHECK(rel > 0 && rel < 48000 * 10, "release reaches silence in %.3f s", seconds(rel));
        CHECK(fc::gain(0) == 1.0f && std::abs(fc::gain(64) - 0.5f) < 1e-6f && fc::gain(1023) == 0.0f, "attenuation to gain");
    }
    { // a slow attack is exponential: it covers the loud end quickest
        moder::FmOperator::Chip c;
        c.ar = 12;
        fc::Envelope e;
        e.init(c, M::Console4, 0, fs, false);
        int half = -1, full = -1;
        for (int i = 0; i < 48000 * 20 && full < 0; ++i) {
            const int a = e.process();
            if (half < 0 && a <= 512)
                half = i;
            if (a == 0)
                full = i;
        }
        CHECK(half > 0 && full > half, "attack: half way %.3f s, full %.3f s", seconds(half), seconds(full));
    }
    { // looping envelope (console, 8 = repeating saw down): keeps coming back up while held; 9 holds at the bottom
        moder::FmOperator::Chip c;
        c.ar = 31; c.d1r = 26; c.sl = 15; c.ssg = 8;
        fc::Envelope e;
        e.init(c, M::Console4, 16, fs, false);
        int rises = 0, prev = 0;
        for (int i = 0; i < 48000; ++i) {
            const int a = e.process();
            if (a + 200 < prev)
                ++rises;
            prev = a;
        }
        CHECK(rises >= 3, "repeating envelope restarts %d times", rises);
        c.ssg = 9;
        fc::Envelope h;
        h.init(c, M::Console4, 16, fs, false);
        int last = 0;
        rises = 0;
        prev = 0;
        for (int i = 0; i < 48000; ++i) {
            last = h.process();
            if (last + 200 < prev)
                ++rises;
            prev = last;
        }
        CHECK(rises == 0 && last >= 0x200, "holding envelope stays down (%d)", last);
        c.ssg = 8; // off on the other models
        fc::Envelope o;
        o.init(c, M::Arcade4, 16, fs, false);
        for (int i = 0; i < 48000; ++i)
            last = o.process();
        CHECK(last >= 0x3e0, "no looping envelope on the arcade model (%d)", last);
    }
    { // waveforms
        CHECK(std::abs(fc::wave(0.25, 0) - 1.0f) < 1e-5f && fc::wave(0.75, 1) == 0.0f && fc::wave(0.75, 2) > 0.99f
                  && fc::wave(0.1, 6) == 1.0f && fc::wave(0.6, 6) == -1.0f && fc::wave(0.3, 3) == 0.0f && fc::wave(0.7, 4) == 0.0f,
              "waveforms");
    }
    { // LFO: the console's fixed rates, the arcade's waves; depths from the sensitivity tables
        moder::FmChipVoice v;
        v.lfoFreq = 6;
        fc::Lfo l;
        l.set(v, M::Console4, fs);
        float am = 0.0f, pm = 0.0f, lo = 1.0f, hi = -1.0f;
        std::uint32_t rnd = 1;
        for (int i = 0; i < 4800; ++i) {
            l.process(am, pm, rnd);
            lo = std::min(lo, pm);
            hi = std::max(hi, pm);
        }
        CHECK(lo < -0.95f && hi > 0.95f, "console LFO at 48 Hz swings %.2f .. %.2f in 0.1 s", double(lo), double(hi));
        v.ams = 3;
        v.pms = 7;
        CHECK(std::abs(fc::amDepth(v, M::Console4) * 0.09375f - 11.8f) < 0.01f && std::abs(fc::pmCents(v, M::Console4) - 80.0f) < 1e-3f,
              "console sensitivities");
    }

    // ---- rendering ---------------------------------------------------------------------------
    auto settingsOf = [](const fi::ChipPatch& p) {
        moder::FmSettings f;
        fi::routing(p, f.mod, f.out);
        for (auto& op : f.ops)
            op.level = 0.0f;
        for (int i = 0; i < p.numOps(); ++i) {
            auto& op = f.ops[static_cast<size_t>(fi::engineOp(i))];
            op.chip = p.ops[static_cast<size_t>(i)];
            op.level = 1.0f;
        }
        f.dx.on = true;
        f.dx.model = p.model;
        f.dx.chip = p.voice;
        return f;
    };
    auto render = [&](const moder::FmSettings& set, double hz, int len, int releaseAt = -1) {
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r = constantSlot(sine, 1.0f);
        r.fm = &set;
        r.fmAmount = 1.0f;
        r.fmFeedback = 1.0f;
        for (size_t k = 0; k < r.fmLevel.size(); ++k)
            r.fmLevel[k] = set.ops[k].level;
        r.oversample = 1;
        auto osc = std::make_unique<moder::SlotOscillator>();
        osc->prepare(fs, 64);
        osc->setFrequency(hz);
        osc->resetPhase();
        osc->noteOn(1.0f);
        std::vector<float> l(static_cast<size_t>(len), 0.0f), rr(static_cast<size_t>(len), 0.0f);
        for (int i = 0; i < len; i += 64) {
            if (releaseAt >= 0 && i == releaseAt)
                osc->noteOff();
            osc->render(l.data() + i, rr.data() + i, std::min(64, len - i), slots);
        }
        return l;
    };
    auto peakOf = [](const std::vector<float>& x, size_t from, size_t to) {
        float p = 0.0f;
        for (size_t i = from; i < to && i < x.size(); ++i)
            p = std::max(p, std::abs(x[i]));
        return p;
    };
    const int n = 1 << 15;
    { // a lone carrier (algorithm 7, only C2 audible): a sine at the note, MUL 2 an octave up; TL 64 = -48 dB
        fi::ChipPatch p;
        p.algorithm = 7;
        for (auto& o : p.ops)
            o.tl = 127;
        p.ops[3].tl = 0;
        p.ops[3].mul = 2;
        auto set = settingsOf(p);
        const auto x = render(set, 220.0, n);
        CHECK(partialAmp(x, fs, 440.0, 8192, 20.0) > 0.3 && partialAmp(x, fs, 220.0, 8192, 20.0) < 0.01,
              "carrier at MUL 2: %.3f at 440 Hz", partialAmp(x, fs, 440.0, 8192, 20.0));
        p.ops[3].tl = 64;
        const auto q = render(settingsOf(p), 220.0, n);
        const double ratio = partialAmp(q, fs, 440.0, 8192, 20.0) / partialAmp(x, fs, 440.0, 8192, 20.0);
        CHECK(ratio > 0.0035 && ratio < 0.0045, "TL 64 = -48 dB: ratio %.5f", ratio);
    }
    { // a modulator adds sidebands; feedback 7 on a lone M1 turns it bright; everything finite and bounded
        fi::ChipPatch p;
        p.algorithm = 0;
        p.feedback = 7;
        for (auto& o : p.ops)
            o.tl = 10;
        const auto x = render(settingsOf(p), 220.0, n);
        bool finite = true;
        for (float s : x)
            finite = finite && std::isfinite(s);
        // (the carrier alone would be 0.21 at 220 Hz: modulation moves its energy into sidebands)
        CHECK(finite && peakOf(x, 0, x.size()) < 1.01f && partialAmp(x, fs, 220.0, 8192, 20.0) < 0.15
                  && partialAmp(x, fs, 440.0, 8192, 20.0) > 0.005,
              "serial algorithm with feedback: sidebands (%.3f at 220, %.3f at 440)", partialAmp(x, fs, 220.0, 8192, 20.0),
              partialAmp(x, fs, 440.0, 8192, 20.0));
        // character: clipped and quantised (the console's 9-bit ladder)
        p.model = moder::FmChipModel::Console4;
        auto set = settingsOf(p);
        set.dx.chip.character = true;
        const auto c = render(set, 220.0, 4096);
        int offGrid = 0;
        for (float s : c) { // y = output(...) * 0.5 * equal-power pan at centre (sqrt 1): on the grid of (k + 0.5) / 512
            const double g = static_cast<double>(s) * 512.0 - 0.5;
            if (std::abs(g - std::round(g)) > 1e-3 && std::abs(s) > 1e-6f)
                ++offGrid;
        }
        CHECK(offGrid == 0, "character: %d samples off the DAC grid", offGrid);
    }
    { // the PC model: a square-wave carrier has strong odd harmonics; half sine has even ones
        fi::ChipPatch p;
        p.model = moder::FmChipModel::Pc;
        p.algorithm = 1; // AM: both heard
        p.ops[0].tl = 63;
        p.ops[1].wave = 6;
        auto x = render(settingsOf(p), 200.0, n);
        const double f1 = partialAmp(x, fs, 200.0, 8192, 20.0), f3 = partialAmp(x, fs, 600.0, 8192, 20.0);
        CHECK(f3 > 0.25 * f1 && f1 > 0.1, "square: 3rd harmonic %.3f of %.3f", f3, f1);
        p.ops[1].wave = 1;
        x = render(settingsOf(p), 200.0, n);
        CHECK(partialAmp(x, fs, 400.0, 8192, 20.0) > 0.1 * partialAmp(x, fs, 200.0, 8192, 20.0), "half sine: 2nd harmonic");
    }
    { // a note off releases a chip voice
        fi::ChipPatch p;
        p.algorithm = 7;
        for (auto& o : p.ops)
            o.tl = 127;
        p.ops[3].tl = 0;
        p.ops[3].rr = 10;
        const auto x = render(settingsOf(p), 220.0, n, 8192);
        CHECK(peakOf(x, 2048, 8192) > 0.2f && peakOf(x, n - 4096, n) < 0.01f, "release: %.3f then %.4f", peakOf(x, 2048, 8192), peakOf(x, n - 4096, n));
    }
    { // model conversion: rates halve onto the PC scale and come back; classic operators become chip registers
        moder::FmOperator::Chip c;
        c.ar = 31; c.d1r = 20; c.d2r = 0; c.tl = 100; c.ks = 3;
        const auto pc = fi::convertChip(c, M::Arcade4, M::Pc);
        const auto back = fi::convertChip(pc, M::Pc, M::Arcade4);
        CHECK(pc.ar == 15 && pc.d1r == 10 && pc.tl == 63 && pc.ks == 1 && pc.sustain && back.ar == 31 && back.d1r == 20, "PC conversion");
        moder::FmOperator::Dx d;
        d.rate = {99, 60, 30, 70};
        d.level = {99, 80, 0, 0};
        d.outputLevel = 90;
        const auto k = fi::chipFromClassic(d, 3, M::Arcade4);
        CHECK(k.ar == 31 && k.tl == 9 && k.mul == 3 && k.sl == 4 && k.d2r > 0 && k.d1r > 0 && k.rr > 0, "classic to chip");
    }
}

void testFm() {
    std::puts("fm slot: routing, sine, index, envelopes, feedback, velocity, unison, matrix, release");
    const double fs = 48000.0;
    const int n = 1 << 14;
    const auto* sine = &moder::builtinWavetable(moder::Waveform::Sine);

    for (int a = 0; a < moder::kNumFmAlgorithms; ++a) { // presets: something heard
        moder::FmSettings set;
        moder::applyFmAlgorithm(a, set.mod, set.out);
        float heard = 0.0f;
        for (float o : set.out)
            heard += o;
        CHECK(heard > 0.0f, "algorithm %d has no carrier", a + 1);
    }

    auto render = [&](const moder::FmSettings& set, double hz, float velocity = 1.0f, int len = n, int releaseAt = -1) {
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r = constantSlot(sine, 1.0f);
        r.fm = &set;
        r.fmAmount = set.amount;
        r.fmFeedback = set.feedback;
        for (size_t k = 0; k < r.fmLevel.size(); ++k)
            r.fmLevel[k] = set.ops[k].level;
        r.oversample = 1;
        auto osc = std::make_unique<moder::SlotOscillator>();
        osc->prepare(fs, 64);
        osc->setFrequency(hz);
        osc->resetPhase();
        osc->noteOn(velocity);
        std::vector<float> l(static_cast<size_t>(len), 0.0f), rr(static_cast<size_t>(len), 0.0f);
        for (int i = 0; i < len; i += 64) {
            if (releaseAt >= 0 && i == releaseAt)
                osc->noteOff();
            osc->render(l.data() + i, rr.data() + i, std::min(64, len - i), slots);
        }
        return l;
    };

    { // default: one sine at the slot's pitch
        moder::FmSettings set;
        const auto x = render(set, 440.0);
        CHECK(std::abs(partialAmp(x, fs, 440.0) - 1.0) < 0.01, "fm default: fundamental %.4f", partialAmp(x, fs, 440.0));
        CHECK(partialAmp(x, fs, 880.0) < 1e-3, "fm default: 2nd harmonic %.4f", partialAmp(x, fs, 880.0));
    }
    { // a modulator makes sidebands (ratio 1: harmonics), more with more amount
        moder::FmSettings set; // 2 -> 1
        set.mod[0][1] = 1.0f;
        set.ops[1].level = 0.05f; // small index: sidebands grow with it (past ~1.8 rad the Bessel curves turn)
        const double h2 = partialAmp(render(set, 220.0), fs, 440.0);
        set.amount = 0.5f;
        const double h2half = partialAmp(render(set, 220.0), fs, 440.0);
        set.amount = 0.0f;
        const double h2off = partialAmp(render(set, 220.0), fs, 440.0);
        CHECK(h2 > 0.05 && h2 > 1.5 * h2half && h2off < 1e-3, "fm index: 2nd harmonic %.4f / %.4f / %.4f (amount 1 / 0.5 / 0)", h2,
              h2half, h2off);
        // the modulator itself is not heard: ratio 3.5 makes partials at 220 * (1 +- 3.5k), none at 770
        set.amount = 1.0f;
        set.ops[1].level = 0.25f;
        set.ops[1].ratio = 3.5f;
        const auto y = render(set, 220.0);
        CHECK(partialAmp(y, fs, 770.0, 0, 110.0) < 1e-3 && partialAmp(y, fs, 990.0, 0, 110.0) > 0.05,
              "fm: modulator heard (%.4f) / no sideband (%.4f)", partialAmp(y, fs, 770.0, 0, 110.0), partialAmp(y, fs, 990.0, 0, 110.0));
    }
    { // the modulator's envelope: bright at the start, a sine once it has decayed
        moder::FmSettings set;
        set.mod[0][1] = 1.0f;
        set.ops[1].level = 0.25f;
        set.ops[1].env = {0.0f, 0.0f, 0.05f, 0.0f, 0.1f};
        const auto x = render(set, 220.0);
        const double early = partialAmp(std::vector<float>(x.begin(), x.begin() + 960), fs, 440.0);
        const double late = partialAmp(x, fs, 440.0, static_cast<size_t>(n / 2), 220.0);
        CHECK(early > 0.05 && late < 1e-3, "fm envelope: 2nd harmonic %.4f early, %.4f late", early, late);
    }
    { // feedback turns a sine into a saw-like spectrum
        moder::FmSettings set;
        set.out = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}; // 6 alone, its own feedback
        set.mod[5][5] = 1.0f;
        set.feedback = 0.0f;
        const double off = partialAmp(render(set, 220.0), fs, 440.0);
        set.feedback = 1.0f;
        const auto x = render(set, 220.0);
        bool fin = true;
        for (float v : x)
            fin = fin && std::isfinite(v) && std::abs(v) <= 1.0f + 1e-4f;
        CHECK(fin && off < 1e-3 && partialAmp(x, fs, 440.0) > 0.05, "fm feedback: 2nd harmonic %.4f -> %.4f", off, partialAmp(x, fs, 440.0));
    }
    { // velocity sensitivity
        moder::FmSettings set;
        set.ops[0].velocity = 1.0f;
        const double soft = partialAmp(render(set, 440.0, 0.5f), fs, 440.0);
        set.ops[0].velocity = 0.0f;
        const double flat = partialAmp(render(set, 440.0, 0.5f), fs, 440.0);
        CHECK(std::abs(soft - 0.5) < 0.01 && std::abs(flat - 1.0) < 0.01, "fm velocity: %.4f / %.4f", soft, flat);
    }
    { // release: the operator's own envelope ends the sound after note off
        moder::FmSettings set;
        set.ops[0].env = {0.0f, 0.0f, 0.0f, 1.0f, 0.02f};
        const auto x = render(set, 440.0, 1.0f, n, 4096);
        float tail = 0.0f;
        for (size_t i = 4096 + 2400; i < x.size(); ++i)
            tail = std::max(tail, std::abs(x[i]));
        CHECK(partialAmp(x, fs, 440.0, 0) > 0.1 && tail == 0.0f, "fm release: tail %g", static_cast<double>(tail));
    }
    { // every preset, and every cell at full, a high note: finite and bounded
        moder::FmSettings set;
        set.feedback = 1.0f;
        for (auto& op : set.ops) {
            op.level = 1.0f;
            op.ratio = 7.0f;
        }
        for (int a = 0; a <= moder::kNumFmAlgorithms; ++a) {
            if (a < moder::kNumFmAlgorithms) {
                moder::applyFmAlgorithm(a, set.mod, set.out);
            } else {
                for (auto& row : set.mod)
                    row.fill(1.0f);
                set.out.fill(1.0f);
            }
            const auto x = render(set, 2000.0, 1.0f, 4096);
            bool fin = true;
            for (float v : x)
                fin = fin && std::isfinite(v) && std::abs(v) <= 6.5f;
            CHECK(fin, "fm routing %d at full blew up", a + 1);
        }
    }
    { // a backward route (1 -> 2, heard 2) modulates too, a sample late
        moder::FmSettings set;
        set.out = {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        set.ops[0].level = 0.05f;
        const double off = partialAmp(render(set, 220.0), fs, 440.0);
        set.mod[1][0] = 1.0f;
        const double on = partialAmp(render(set, 220.0), fs, 440.0);
        CHECK(off < 1e-3 && on > 0.05, "fm backward route: 2nd harmonic %.4f -> %.4f", off, on);
    }
    { // unison: detuned copies of the whole operator set, spread in stereo, power kept in the same ballpark
        moder::FmSettings set;
        set.mod[0][1] = 1.0f;
        set.ops[1].level = 0.05f;
        auto play = [&](int voices, float spread) {
            moder::SlotRamps slots{};
            auto& r = slots[0];
            r = constantSlot(sine, 1.0f);
            r.fm = &set;
            r.fmAmount = set.amount;
            r.fmFeedback = set.feedback;
            for (size_t k = 0; k < r.fmLevel.size(); ++k)
                r.fmLevel[k] = set.ops[k].level;
            r.oversample = 1;
            r.unison = voices;
            r.detuneCents = 25.0f;
            r.spread = spread;
            auto osc = std::make_unique<moder::SlotOscillator>();
            osc->prepare(fs, 64);
            osc->setFrequency(440.0);
            osc->resetPhase();
            osc->noteOn(1.0f);
            std::pair<std::vector<float>, std::vector<float>> out{std::vector<float>(static_cast<size_t>(n)), std::vector<float>(static_cast<size_t>(n))};
            for (int i = 0; i < n; i += 64)
                osc->render(out.first.data() + i, out.second.data() + i, 64, slots);
            return out;
        };
        auto rms = [](const std::vector<float>& v) {
            double q = 0.0;
            for (float x : v)
                q += double(x) * x;
            return std::sqrt(q / double(v.size()));
        };
        const auto one = play(1, 0.0f), mono = play(7, 0.0f), wide = play(7, 1.0f);
        float diff = 0.0f, lr = 0.0f, monoLr = 0.0f;
        for (size_t i = 0; i < one.first.size(); ++i) {
            diff = std::max(diff, std::abs(mono.first[i] - one.first[i]));
            lr = std::max(lr, std::abs(wide.first[i] - wide.second[i]));
            monoLr = std::max(monoLr, std::abs(mono.first[i] - mono.second[i]));
        }
        const double ratio = rms(mono.first) / rms(one.first);
        CHECK(diff > 0.05f && lr > 0.05f && monoLr < 1e-6f && ratio > 0.3 && ratio < 2.0,
              "fm unison: diff %.3f, L/R %.3f (spread 1) %.6f (spread 0), rms ratio %.3f", double(diff), double(lr), double(monoLr), ratio);
    }
    { // in the synth: the matrix moves FM amount (velocity -> amount, from 0)
        auto synthRender = [&](float velocity) {
            moder::SynthParameters p;
            p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
            auto& slot = p.osc[0].slots[0];
            slot.table = sine;
            slot.fm = true;
            slot.fmSettings.mod[0][1] = 1.0f;
            slot.fmSettings.ops[1].level = 0.25f;
            slot.fmSettings.amount = 0.0f;
            auto& r = p.mod.routes[static_cast<size_t>(p.mod.count++)];
            r.source = moder::ModSource::Velocity;
            r.target = {moder::ModParam::SlotFmAmount, 0, 0};
            r.amount = 1.0f;
            auto synth = std::make_unique<moder::Synth>();
            synth->prepare(fs, 512);
            synth->setParameters(p);
            synth->noteOn(57, velocity);
            std::vector<float> out(static_cast<size_t>(n), 0.0f);
            float* ch[] = {out.data()};
            synth->render(ch, 1, 0, n);
            return out;
        };
        const double loud = partialAmp(synthRender(1.0f), fs, 440.0, 4096);
        const double quiet = partialAmp(synthRender(0.01f), fs, 440.0, 4096);
        CHECK(loud > 20.0 * quiet && loud > 0.01, "fm matrix: 2nd harmonic %.5f (velocity 1) vs %.5f (velocity 0.01)", loud, quiet);
    }
}

void testVco64() {
    std::puts("VCO64 slot");
    const double fs = 48000.0, hz = 220.0;
    const int n = 1 << 14;
    const auto* sine = &moder::builtinWavetable(moder::Waveform::Sine);
    auto play = [&](const moder::Vco64Settings& vs, float width) {
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r.table = sine;
        r.vco64 = &vs;
        r.vcoRingSemis = vs.ringSemis; // (as Synth copies them, for the matrix to move)
        r.vcoRingHz = vs.ringHz;
        r.levelStart = r.levelEnd = 1.0f;
        r.widthStart = r.widthEnd = width;
        r.unison = 5; // (ignored: VCO64 has its own unison)
        r.detuneCents = 15.0f;
        r.spread = 1.0f;
        return renderStereo(slots, fs, hz, n);
    };
    auto rms = [](const std::vector<float>& v, size_t from) {
        double q = 0.0;
        for (size_t i = from; i < v.size(); ++i)
            q += double(v[i]) * v[i];
        return std::sqrt(q / double(v.size() - from));
    };
    auto mean = [](const std::vector<float>& v, size_t from) {
        double m = 0.0;
        for (size_t i = from; i < v.size(); ++i)
            m += v[i];
        return m / double(v.size() - from);
    };
    const size_t settle = 8192; // past the DC blocker's start

    moder::Vco64Settings saw;
    saw.wave = moder::kVco64Saw;
    const auto s = play(saw, 0.5f);
    const double f1 = partialAmp(s.l, fs, hz, settle), f2 = partialAmp(s.l, fs, 2.0 * hz, settle, hz);
    CHECK(f1 > 0.2 && f2 > 0.3 * f1 && f2 < 0.8 * f1, "saw: partials 1 %.3f, 2 %.3f", f1, f2);
    CHECK(std::abs(mean(s.l, settle)) < 0.02, "saw: DC %.4f", mean(s.l, settle));
    CHECK(maxDiff(s.l, s.r) < 1e-6f, "saw: centred mono");

    moder::Vco64Settings pulse;
    pulse.wave = moder::kVco64Pulse;
    const auto sq = play(pulse, 0.5f), narrow = play(pulse, 0.25f);
    const double sq2 = partialAmp(sq.l, fs, 2.0 * hz, settle, hz), sq1 = partialAmp(sq.l, fs, hz, settle);
    const double nr2 = partialAmp(narrow.l, fs, 2.0 * hz, settle, hz);
    CHECK(sq1 > 0.3 && sq2 < 0.05 * sq1 && nr2 > 0.2 * sq1, "pulse: square 2nd %.4f of 1st %.3f, 25 %% 2nd %.3f", sq2, sq1, nr2);

    moder::Vco64Settings tri;
    tri.wave = moder::kVco64Triangle;
    moder::Vco64Settings ring = tri;
    ring.ring = true;
    ring.ringSemis = 7.0f;
    const auto t = play(tri, 0.5f), rm = play(ring, 0.5f);
    CHECK(maxDiff(t.l, rm.l) > 0.3f && rms(rm.l, settle) > 0.1, "ring: changes the triangle (%.3f), rms %.3f", double(maxDiff(t.l, rm.l)), rms(rm.l, settle));
    { // Fixed: the ring at a set frequency; at the note's +7 semitones it plays what Track +7 plays
        moder::Vco64Settings fixed = ring;
        fixed.ringFixed = true;
        fixed.ringHz = static_cast<float>(hz * std::exp2(7.0 / 12.0));
        const auto fx = play(fixed, 0.5f);
        std::vector<float> d(fx.l.size());
        for (size_t i = 0; i < d.size(); ++i)
            d[i] = fx.l[i] - rm.l[i];
        CHECK(rms(d, settle) < 0.05 * rms(rm.l, settle), "ring fixed: at the tracked pitch, rms diff %.4f of %.4f", rms(d, settle), rms(rm.l, settle));
        fixed.ringHz = 1000.0f;
        const auto other = play(fixed, 0.5f);
        CHECK(maxDiff(other.l, fx.l) > 0.3f, "ring fixed: the frequency moves it");
    }
    { // the matrix moves Ring Pitch (velocity -> +12 st on top of 0)
        auto synthRender = [&](float velocity) {
            moder::SynthParameters p;
            p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
            auto& slot = p.osc[0].slots[0];
            slot.table = sine;
            slot.level = 1.0f;
            slot.vco64 = true;
            slot.vco64Settings.wave = moder::kVco64Triangle;
            slot.vco64Settings.ring = true;
            slot.vco64Settings.ringSemis = 0.0f;
            auto& r = p.mod.routes[static_cast<size_t>(p.mod.count++)];
            r.source = moder::ModSource::Velocity;
            r.target = {moder::ModParam::SlotVcoRing, 0, 0};
            r.amount = 0.25f; // a quarter of -24..24: +12 st at full velocity
            auto synth = std::make_unique<moder::Synth>();
            synth->prepare(fs, 512);
            synth->setParameters(p);
            synth->noteOn(57, velocity);
            std::vector<float> out(static_cast<size_t>(n), 0.0f);
            float* ch[] = {out.data()};
            synth->render(ch, 1, 0, n);
            return out;
        };
        const auto lo = synthRender(0.0f), hi = synthRender(1.0f);
        CHECK(maxDiff(lo, hi) > 0.1f && rms(hi, settle) > 0.01, "ring pitch from the matrix: diff %.3f", double(maxDiff(lo, hi)));
    }

    for (int w = 1; w <= moder::kNumVco64Waves; ++w) {
        moder::Vco64Settings c;
        c.wave = w;
        const auto o = play(c, 0.5f);
        bool finite = true;
        for (float v : o.l)
            finite = finite && std::isfinite(v) && std::abs(v) < 4.0f;
        CHECK(finite && rms(o.l, settle) > 0.01, "wave %d: rms %.4f", w, rms(o.l, settle));
    }

    // Unison (VCO64's own): copies +/- detune summed as they are, mono; at detune 0 three voices are three times one
    {
        auto with = [&](int voices, float detune) {
            moder::Vco64Settings u = saw;
            u.voices = voices;
            u.detuneSemis = detune;
            return play(u, 0.5f);
        };
        const auto one = with(1, 0.3f), two = with(2, 0.3f), three = with(3, 0.3f), still = with(3, 0.0f), many = with(9, 0.3f);
        std::vector<float> triple(one.l.size());
        for (size_t i = 0; i < triple.size(); ++i)
            triple[i] = 3.0f * one.l[i];
        CHECK(maxDiff(still.l, triple) < 1e-4f, "unison: detune 0 sums in phase (%.6f)", double(maxDiff(still.l, triple)));
        CHECK(maxDiff(three.l, three.r) < 1e-6f, "unison: mono (no spread)");
        CHECK(maxDiff(two.l, one.l) > 0.05f && maxDiff(three.l, two.l) > 0.05f, "unison: each copy adds a detuned voice");
        CHECK(maxDiff(many.l, three.l) < 1e-6f, "unison: at most three voices");
        CHECK(maxDiff(one.l, s.l) < 1e-6f, "unison: the slot's own unison settings are ignored");
    }

    // Arp (VCO64Arp's): the held notes, low to high, by one voice; one note just plays
    {
        auto synthRender = [&](std::initializer_list<int> notes, int arpMode) {
            moder::SynthParameters p;
            p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 0.1f};
            auto& slot = p.osc[0].slots[0];
            slot.table = sine;
            slot.level = 0.5f;
            slot.vco64 = true;
            slot.vco64Settings.wave = moder::kVco64Saw;
            slot.vco64Settings.arp = arpMode;
            slot.vco64Settings.arpSpeed = 0.5f; // 8 Hz
            auto synth = std::make_unique<moder::Synth>();
            synth->prepare(fs, 512);
            synth->setParameters(p);
            for (int note : notes)
                synth->noteOn(note, 1.0f);
            std::vector<float> out(static_cast<size_t>(1 << 16), 0.0f);
            float* ch[] = {out.data()};
            synth->render(ch, 1, 0, static_cast<int>(out.size()));
            return out;
        };
        auto noteHz = [](int note) { return 440.0 * std::exp2((note - 69) / 12.0); };
        const auto chord = synthRender({64, 57, 60}, moder::kVco64ArpUp), plain = synthRender({64, 57, 60}, moder::kVco64ArpOff);
        const double rArp = rms(chord, settle), rPlain = rms(plain, settle);
        CHECK(rArp > 0.05 && rArp < 0.75 * rPlain, "arp: one voice's level (%.3f) vs the chord's (%.3f)", rArp, rPlain);
        // Step by step (8 Hz: 6000 samples a step): the loudest of the held notes, low to high from the lowest
        auto loudest = [&](const std::vector<float>& x, int step) {
            const std::vector<float> seg(x.begin() + step * 6000 + 500, x.begin() + (step + 1) * 6000 - 500);
            int best = -1;
            double bestAmp = 0.0;
            for (int note : {57, 60, 64, 67}) // (67: not held, must never win)
                if (const double a = partialAmp(seg, fs, noteHz(note)); a > bestAmp) {
                    bestAmp = a;
                    best = note;
                }
            return best;
        };
        std::vector<int> steps;
        for (int k = 0; k < 6; ++k)
            steps.push_back(loudest(chord, k));
        CHECK((steps == std::vector<int>{57, 60, 64, 57, 60, 64}), "arp up: steps %d %d %d %d %d %d", steps[0], steps[1], steps[2], steps[3],
              steps[4], steps[5]);
        { // Latch: released keys stay in the chord; the arp carries on in a held voice, then rings out; a new press starts afresh
            moder::SynthParameters p;
            p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 3.0f}; // (3 s release: the ring-out)
            auto& slot = p.osc[0].slots[0];
            slot.table = sine;
            slot.level = 0.5f;
            slot.vco64 = true;
            slot.vco64Settings.wave = moder::kVco64Saw;
            slot.vco64Settings.arp = moder::kVco64ArpUp;
            slot.vco64Settings.arpSpeed = 0.5f; // 8 Hz: 6000 samples a step
            auto synth = std::make_unique<moder::Synth>();
            synth->prepare(fs, 512);
            synth->setParameters(p);
            std::vector<float> out(static_cast<size_t>(6000 * 12), 0.0f);
            float* ch[] = {out.data()};
            auto play = [&](int fromStep, int steps) { synth->render(ch, 1, fromStep * 6000, steps * 6000); };
            synth->noteOn(57, 1.0f); // (57's voice is the oldest: it plays the arp)
            synth->noteOn(60, 1.0f);
            synth->noteOn(64, 1.0f);
            play(0, 2);
            synth->noteOff(57); // the arp's own key: it moves to a held voice
            synth->noteOff(60);
            play(2, 3);
            synth->noteOff(64); // nothing held: the latched chord rings out
            play(5, 3);
            synth->noteOn(62, 1.0f); // pressed after all were let go: a chord of its own
            play(8, 4);
            std::vector<int> got;
            for (int k = 0; k < 12; ++k)
                got.push_back(loudest(out, k));
            const std::vector<int> want{57, 60, 64, 57, 60, 64, 57, 60, -2, -2, -2, -2};
            bool ok = true;
            for (int k = 0; k < 8; ++k)
                ok = ok && got[size_t(k)] == want[size_t(k)];
            std::vector<float> tail(out.begin() + 8 * 6000 + 500, out.end());
            const double newNote = partialAmp(tail, fs, noteHz(62)), oldNote = partialAmp(tail, fs, noteHz(57));
            CHECK(ok && newNote > 4.0 * oldNote, "arp latch: steps %d %d %d %d %d %d %d %d, then 62 %.4f vs 57 %.4f", got[0], got[1], got[2],
                  got[3], got[4], got[5], got[6], got[7], newNote, oldNote);
        }
        { // Mono: a note after the last was let go restarts the table; an overlapping (legato) one carries on
            auto monoRun = [&](bool overlap) {
                moder::SynthParameters p;
                p.voiceMode = moder::VoiceMode::Mono;
                p.env1 = {0.0f, 0.0f, 0.0f, 1.0f, 1.0f}; // (1 s release: still sounding at the new note)
                auto& slot = p.osc[0].slots[0];
                slot.table = sine;
                slot.level = 0.5f;
                slot.vco64 = true;
                slot.vco64Settings.wave = moder::kVco64Saw;
                slot.vco64Settings.tableOn = true;
                slot.vco64Settings.tableLength = 4;
                slot.vco64Settings.tableSpeed = 0.5f; // 8 Hz: 6000 samples a row
                slot.vco64Settings.rows[1].semis = 7;
                slot.vco64Settings.rows[2].semis = 3;
                slot.vco64Settings.rows[3].semis = 10;
                auto synth = std::make_unique<moder::Synth>();
                synth->prepare(fs, 512);
                synth->setParameters(p);
                std::vector<float> out(static_cast<size_t>(6000 * 3), 0.0f);
                float* ch[] = {out.data()};
                synth->noteOn(57, 1.0f);
                synth->render(ch, 1, 0, 9000); // into row 1
                if (!overlap)
                    synth->noteOff(57);
                synth->noteOn(57, 1.0f);
                if (overlap)
                    synth->noteOff(57); // (the first press's key)
                synth->render(ch, 1, 9000, 9000);
                const std::vector<float> seg(out.begin() + 9000 + 300, out.begin() + 9000 + 2700); // 50 ms after the new note
                return partialAmp(seg, fs, noteHz(64)) / std::max(1.0e-9, partialAmp(seg, fs, noteHz(57)));
            };
            const double fresh = monoRun(false);
            CHECK(fresh < 0.5, "mono table: a detached note restarts at row 0 (row 1 / row 0 %.3f)", fresh);
        }
        const auto one = synthRender({60}, moder::kVco64ArpPingPong), oneOff = synthRender({60}, moder::kVco64ArpOff);
        CHECK(maxDiff(one, oneOff) < 1e-5f, "arp: a single note just plays (%.6f)", double(maxDiff(one, oneOff)));
        for (int mode : {moder::kVco64ArpDown, moder::kVco64ArpPingPong}) {
            const auto o = synthRender({64, 57, 60}, mode);
            CHECK(rms(o, settle) > 0.05 && rms(o, settle) < 0.75 * rPlain && maxDiff(o, chord) > 0.05f, "arp mode %d plays its own order", mode);
        }
        // The steps themselves
        int idx = 0, dir = 1;
        std::vector<int> seq;
        for (int k = 0; k < 6; ++k) {
            moder::vco64::arpStep(moder::kVco64ArpPingPong, 3, idx, dir);
            seq.push_back(idx);
        }
        CHECK((seq == std::vector<int>{1, 2, 1, 0, 1, 2}), "arp ping-pong order");
    }

    // Table: rows add semitones / override wave and width, stepped by its own clock
    {
        int idx = 0, dir = 1;
        bool done = false;
        std::vector<int> seq;
        for (int k = 0; k < 4; ++k) {
            moder::vco64::tableStep(moder::kVco64TableOneShot, 3, idx, dir, done);
            seq.push_back(idx);
        }
        CHECK((seq == std::vector<int>{1, 2, 2, 2}) && done, "table one-shot holds the last row");
        idx = 0, dir = 1, done = false, seq.clear();
        for (int k = 0; k < 5; ++k) {
            moder::vco64::tableStep(moder::kVco64TablePingPong, 3, idx, dir, done);
            seq.push_back(idx);
        }
        CHECK((seq == std::vector<int>{1, 2, 1, 0, 1}), "table ping-pong order");

        // Off = the table ignored; one row +12 everywhere = an octave up
        moder::Vco64Settings base = saw, up = saw;
        up.tableOn = true;
        for (auto& r : up.rows)
            r.semis = 12;
        const auto plain = play(base, 0.5f), oct = play(up, 0.5f);
        const double p1 = partialAmp(oct.l, fs, hz, settle), p2 = partialAmp(oct.l, fs, 2.0 * hz, settle, hz);
        CHECK(p1 < 0.02 && p2 > 0.2, "table +12: an octave up (220 %.3f, 440 %.3f)", p1, p2);
        moder::Vco64Settings unused = up;
        unused.tableOn = false;
        CHECK(maxDiff(play(unused, 0.5f).l, plain.l) < 1e-6f, "table off: rows ignored");
        // Wave and width overrides: a row of pulse 50 % on a saw slot plays the square
        moder::Vco64Settings sqRow = saw;
        sqRow.tableOn = true;
        for (auto& r : sqRow.rows) {
            r.wave = moder::kVco64Pulse;
            r.pw = 0; // (0: the slot width, 50 % here)
        }
        CHECK(maxDiff(play(sqRow, 0.5f).l, sq.l) < 1e-5f, "table wave row: plays the pulse");
        for (auto& r : sqRow.rows)
            r.pw = -4; // 0.5 - 4/14
        const auto nr = play(sqRow, 0.5f);
        CHECK(partialAmp(nr.l, fs, 2.0 * hz, settle, hz) > 0.2 * sq1, "table pw row: narrows the pulse");
        // Stepping: rows 0 / +7 alternate at 10 Hz -> both pitches present
        moder::Vco64Settings alt = saw;
        alt.tableOn = true;
        alt.tableLength = 2;
        alt.tableSpeed = static_cast<float>(std::log2(10.0 / 0.5) / 8.0);
        alt.rows[1].semis = 7;
        const auto a = play(alt, 0.5f);
        const double a0 = partialAmp(a.l, fs, hz, settle), a7 = partialAmp(a.l, fs, hz * std::exp2(7.0 / 12.0), settle);
        CHECK(a0 > 0.05 && a7 > 0.05, "table steps: both rows sound (%.3f, %.3f)", a0, a7);
        // Noise rows: the chip's LFSR noise (not periodic at the note: little energy at 220 Hz vs the saw, but loud)
        moder::Vco64Settings noisy = saw;
        noisy.tableOn = true;
        for (auto& r : noisy.rows)
            r.wave = moder::kVco64Noise;
        const auto nz = play(noisy, 0.5f);
        CHECK(rms(nz.l, settle) > 0.1 && partialAmp(nz.l, fs, hz, settle) < 0.3 * f1, "table noise row: noise (rms %.3f, 220 Hz %.3f)",
              rms(nz.l, settle), partialAmp(nz.l, fs, hz, settle));
        bool finite = true;
        for (float x : nz.l)
            finite = finite && std::isfinite(x);
        CHECK(finite, "table noise: finite");
        // The step reported for the editor
        moder::SamplePlayheads heads;
        {
            moder::SlotRamps slots{};
            auto& r = slots[0];
            r.table = sine;
            r.vco64 = &alt;
            r.levelStart = r.levelEnd = 1.0f;
            r.widthStart = r.widthEnd = 0.5f;
            r.playheads = &heads;
            heads.beginBlock();
            renderStereo(slots, fs, hz, 2400); // 50 ms at 10 Hz: row 0 still
        }
        CHECK(!heads.heads(0).empty() && heads.heads(1).empty(), "table: reports the step playing");
    }

    // Auto oversampling: a high saw (1234.5 Hz) folds its 39th harmonic (48145.5 Hz) onto 145.5 Hz without it
    {
        auto high = [&](int oversample) {
            moder::SlotRamps slots{};
            auto& r = slots[0];
            r.table = sine;
            r.vco64 = &saw;
            r.levelStart = r.levelEnd = 1.0f;
            r.oversample = oversample;
            return renderStereo(slots, fs, 1234.5, 1 << 16).l; // (the wave repeats every 32000 samples: all partials on 1.5 Hz)
        };
        const auto plain = high(1), autoOs = high(0);
        const double fund = partialAmp(autoOs, fs, 1234.5, settle);
        const double aliasPlain = partialAmp(plain, fs, 145.5, settle, 1.5), aliasAuto = partialAmp(autoOs, fs, 145.5, settle, 1.5);
        CHECK(fund > 0.2 && aliasAuto < 0.1 * aliasPlain && aliasAuto < 1e-3 * fund,
              "auto oversampling: alias at 145.5 Hz %.6f (auto) vs %.6f (off), fundamental %.3f", aliasAuto, aliasPlain, fund);
    }
}

// A multisample slot ramp at full level, centre pan.
moder::SlotRamp multisampleSlot(const moder::Multisample* ms) {
    moder::SlotRamp r;
    r.table = &moder::builtinWavetable(moder::Waveform::Sine); // marks the slot active
    r.multisample = ms;
    r.levelStart = r.levelEnd = 1.0f;
    return r;
}

moder::SampleBuffer dcSample(float value, int frames, double rate = 48000.0) {
    moder::SampleBuffer b;
    b.left.assign(static_cast<size_t>(frames), value);
    b.sampleRate = rate;
    return b;
}

// Builds a multisample from SFZ text; samples are looked up by path in `buffers` (a single buffer serves every path).
std::shared_ptr<const moder::Multisample> buildSfz(const char* text, const std::map<std::string, moder::SampleBuffer>& buffers) {
    const auto f = moder::parseSfz(text);
    if (!f)
        return nullptr;
    return moder::buildMultisample(moder::sfzToMap(*f), [&](const std::string& path, std::string& e) -> std::shared_ptr<const moder::SampleBuffer> {
        if (auto it = buffers.find(path); it != buffers.end())
            return std::make_shared<moder::SampleBuffer>(it->second);
        if (buffers.size() == 1)
            return std::make_shared<moder::SampleBuffer>(buffers.begin()->second);
        e = "not found";
        return nullptr;
    });
}

void testMultisample() {
    std::puts("multisample");
    using moder::parseSfzNote;
    CHECK(parseSfzNote("c4") == 60 && parseSfzNote("C#4") == 61 && parseSfzNote("db4") == 61 && parseSfzNote("a-1") == 9,
          "note names");
    CHECK(parseSfzNote("64") == 64 && parseSfzNote("x4") == -1 && parseSfzNote("200") == -1, "plain numbers");

    // Parsing: inheritance, comments, spaces in paths, backslashes, ignored opcodes
    {
        const char* text = R"(
// a comment
<control> default_path=Samples\
<global> volume=-6 ampeg_release=0.5
<group> lovel=1 hivel=64 /* block
comment */ lokey=c4 hikey=c5
<region> sample=Soft Strings\A 3.wav pitch_keycenter=a3
<region> sample=b.wav key=72 volume=0
<group> lovel=65
<region> sample=c.wav
)";
        std::string err;
        const auto f = moder::parseSfz(text, &err);
        CHECK(f.has_value(), "parse: %s", err.c_str());
        if (f) {
            CHECK(f->defaultPath == "Samples/", "default_path '%s'", f->defaultPath.c_str());
            CHECK(f->regions.size() == 3, "%zu regions", f->regions.size());
            if (f->regions.size() == 3) {
                const auto& r0 = f->regions[0].opcodes;
                CHECK(r0.at("sample") == "Soft Strings/A 3.wav", "sample with spaces '%s'", r0.at("sample").c_str());
                CHECK(r0.at("volume") == "-6" && r0.at("hivel") == "64" && r0.at("lokey") == "c4", "inherits global and group");
                CHECK(f->regions[1].opcodes.at("volume") == "0", "region overrides global");
                CHECK(!f->regions[2].opcodes.contains("hivel") && f->regions[2].opcodes.at("lovel") == "65",
                      "a new group drops the previous group's opcodes");
            }
            CHECK(std::any_of(f->warnings.begin(), f->warnings.end(), [](const std::string& w) { return w.find("ampeg_release") != std::string::npos; }),
                  "unsupported opcode listed");
        }
        CHECK(!moder::parseSfz("<region sample=a.wav", &err).has_value(), "unclosed header fails");
        CHECK(!moder::parseSfz("<region> lokey=1", &err).has_value(), "region without sample fails");
    }

    // Regions: defaults, clamping, loop modes, layers and velocity zones
    {
        const auto msp = buildSfz(R"(
<group> lokey=0 hikey=127
<region> sample=soft.wav hivel=63 loop_start=10 loop_end=89
<region> sample=hard.wav lovel=64 offset=5 end=500 loop_mode=loop_sustain loop_start=20 loop_end=60
<group> lokey=60 hikey=60
<region> sample=pad.wav pan=-100 volume=-6.0206
)", {{"soft.wav", dcSample(0.25f, 100)}, {"hard.wav", dcSample(0.5f, 100)}, {"pad.wav", dcSample(0.125f, 100)}});
        CHECK(msp != nullptr && msp->samples.size() == 3, "build");
        const auto& ms = *msp;
        if (ms.regions.size() == 3) {
            const auto& soft = ms.regions[0];
            CHECK(soft.loop == moder::SampleLoop::Continuous && soft.loopStart == 10 && soft.loopEnd == 89 && soft.end == 99,
                  "loop points without a mode loop");
            const auto& hard = ms.regions[1];
            CHECK(hard.start == 5 && hard.end == 99 && hard.loop == moder::SampleLoop::Sustain, "end clamped to the sample");
            CHECK(std::abs(ms.regions[2].gain - 0.5f) < 1e-4f && ms.regions[2].pan == -1.0f, "volume and pan");
            CHECK(ms.layers == 2 && ms.velocityZones == 2, "layers %d zones %d", ms.layers, ms.velocityZones);
        }

        // Playback: velocity picks the zone, the extra group layers on key 60 (panned hard left).
        auto play = [&](double hz, float velocity) {
            moder::SlotOscillator osc;
            osc.prepare(48000.0, 64);
            osc.setFrequency(hz);
            osc.noteOn(velocity);
            moder::SlotRamps slots{};
            slots[0] = multisampleSlot(&ms);
            Stereo out{std::vector<float>(64, 0.0f), std::vector<float>(64, 0.0f)};
            osc.render(out.l.data(), out.r.data(), 64, slots);
            return out;
        };
        const double c4 = 440.0 * std::exp2((60 - 69) / 12.0), d4 = 440.0 * std::exp2((62 - 69) / 12.0);
        auto soft = play(d4, 0.3f), hard = play(d4, 0.9f), layered = play(c4, 0.3f);
        CHECK(std::abs(soft.l[10] - 0.25f) < 1e-5f && std::abs(soft.r[10] - 0.25f) < 1e-5f, "soft zone %g", double(soft.l[10]));
        CHECK(std::abs(hard.l[10] - 0.5f) < 1e-5f, "hard zone %g", double(hard.l[10]));
        // pad: 0.125 * 0.5 gain, hard left = sqrt(2) on the left, 0 on the right
        CHECK(std::abs(layered.l[10] - (0.25f + 0.0625f * std::sqrt(2.0f))) < 1e-4f && std::abs(layered.r[10] - 0.25f) < 1e-4f,
              "layer %g / %g", double(layered.l[10]), double(layered.r[10]));

        // Unison: an octave stack plays a second copy at twice the rate; the voices share the slot's power
        {
            moder::SampleBuffer sine;
            sine.sampleRate = 48000.0;
            for (int i = 0; i < 4800; ++i)
                sine.left.push_back(static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * i / 48000.0)));
            const auto tone = buildSfz("<region> sample=s.wav pitch_keycenter=69", {{"s.wav", sine}});
            auto renderTone = [&](int stack) {
                moder::SlotOscillator osc;
                osc.prepare(48000.0, 2048);
                osc.setFrequency(440.0);
                osc.noteOn(1.0f);
                moder::SlotRamps slots{};
                slots[0] = multisampleSlot(tone.get());
                slots[0].stack = stack;
                std::vector<float> l(2048, 0.0f), r(2048, 0.0f);
                osc.render(l.data(), r.data(), 2048, slots);
                return l;
            };
            auto magnitude = [](const std::vector<float>& x, double hz) {
                std::complex<double> acc;
                for (size_t i = 0; i < x.size(); ++i)
                    acc += static_cast<double>(x[i]) * std::polar(1.0, -2.0 * std::numbers::pi * hz * static_cast<double>(i) / 48000.0);
                return std::abs(acc) / static_cast<double>(x.size());
            };
            const auto plain = renderTone(0), stacked = renderTone(1);
            CHECK(magnitude(plain, 880.0) < 0.01 && magnitude(stacked, 880.0) > 0.1, "octave stack adds 880 Hz: %g -> %g",
                  magnitude(plain, 880.0), magnitude(stacked, 880.0));
            CHECK(magnitude(stacked, 440.0) > 0.1, "root still plays %g", magnitude(stacked, 440.0));
        }
    }

    // Pitch: at the key centre the sample plays as is, an octave up at twice the rate; loops and ends.
    {
        std::shared_ptr<const moder::Multisample> msp;
        moder::SampleBuffer ramp;
        ramp.sampleRate = 48000.0;
        for (int i = 0; i < 400; ++i)
            ramp.left.push_back(static_cast<float>(i) / 400.0f);
        auto regions = [&](const char* text) { msp = buildSfz(text, {{"r.wav", ramp}}); };
        auto render = [&](double hz, int n, int releaseAt = -1) {
            moder::SlotOscillator osc;
            osc.prepare(48000.0, n);
            osc.setFrequency(hz);
            osc.noteOn(1.0f);
            moder::SlotRamps slots{};
            slots[0] = multisampleSlot(msp.get());
            std::vector<float> l(static_cast<size_t>(n), 0.0f), r(static_cast<size_t>(n), 0.0f);
            const int first = releaseAt > 0 ? releaseAt : n;
            osc.render(l.data(), r.data(), first, slots);
            if (first < n) {
                osc.noteOff();
                osc.render(l.data() + first, r.data() + first, n - first, slots);
            }
            return l;
        };
        regions("<region> sample=r.wav pitch_keycenter=69");
        auto unity = render(440.0, 300);
        CHECK(std::abs(unity[123] - 123.0f / 400.0f) < 1e-5f, "unity %g", double(unity[123]));
        auto up = render(880.0, 100);
        CHECK(std::abs(up[50] - 100.0f / 400.0f) < 1e-5f, "octave up %g", double(up[50]));
        regions("<region> sample=r.wav pitch_keycenter=69 tune=1200");
        CHECK(std::abs(render(440.0, 100)[50] - 100.0f / 400.0f) < 1e-5f, "tune");
        regions("<region> sample=r.wav pitch_keycenter=69");
        auto ended = render(440.0, 600);
        CHECK(ended[399] > 0.99f && ended[450] == 0.0f, "no_loop stops at the end: %g", double(ended[450]));
        regions("<region> sample=r.wav pitch_keycenter=69 loop_mode=loop_continuous loop_start=100 loop_end=199");
        auto looped = render(440.0, 1000);
        CHECK(std::abs(looped[250] - 150.0f / 400.0f) < 1e-5f && std::abs(looped[950] - 150.0f / 400.0f) < 1e-5f,
              "loop %g %g", double(looped[250]), double(looped[950]));
        // Without a crossfade the ramp jumps back a quarter at the seam; a 50-frame crossfade makes it continuous
        auto maxStep = [](const std::vector<float>& x, int from, int to) {
            float m = 0.0f;
            for (int i = from; i < to; ++i)
                m = std::max(m, std::abs(x[static_cast<size_t>(i + 1)] - x[static_cast<size_t>(i)]));
            return m;
        };
        CHECK(maxStep(looped, 150, 900) > 0.2f, "seam jump without crossfade %g", double(maxStep(looped, 150, 900)));
        regions("<region> sample=r.wav pitch_keycenter=69 loop_mode=loop_continuous loop_start=100 loop_end=199 loop_crossfade=0.00104167");
        CHECK(msp->regions[0].crossfade == 50, "crossfade %d frames", msp->regions[0].crossfade);
        auto faded = render(440.0, 1000);
        CHECK(maxStep(faded, 150, 900) < 0.02f, "seam step with crossfade %g", double(maxStep(faded, 150, 900)));
        CHECK(std::abs(faded[120] - 120.0f / 400.0f) < 1e-5f, "first pass before the fade untouched %g", double(faded[120]));
        regions("<region> sample=r.wav pitch_keycenter=69 loop_mode=loop_continuous loop_start=20 loop_end=199 loop_crossfade=1");
        CHECK(msp->regions[0].crossfade == 20, "crossfade limited to the audio before the loop: %d", msp->regions[0].crossfade);
        regions("<region> sample=r.wav pitch_keycenter=69 loop_mode=loop_sustain loop_start=100 loop_end=199");
        auto sustain = render(440.0, 1200, 550); // released at 550 = 150 in the loop: plays 150..399 and stops
        CHECK(std::abs(sustain[500] - 100.0f / 400.0f) < 1e-5f, "sustain loops while held %g", double(sustain[500]));
        CHECK(std::abs(sustain[700] - 300.0f / 400.0f) < 1e-5f && sustain[850] == 0.0f, "released: plays out %g %g",
              double(sustain[700]), double(sustain[850]));
    }

    // Maps: samples shared by regions with the same points, split when the points differ; missing samples go silent;
    // an edited map with as many zones keeps the playing note's playhead.
    {
        const auto f = moder::parseSfz("<region> sample=a.wav lokey=0 hikey=59\n<region> sample=a.wav lokey=60\n"
                                       "<region> sample=a.wav loop_start=5 loop_end=50 key=70\n<region> sample=gone.wav key=80");
        auto map = moder::sfzToMap(*f);
        CHECK(map.samples.size() == 3 && map.zones.size() == 4 && map.zones[0].sample == 0 && map.zones[1].sample == 0 &&
                  map.zones[2].sample == 1 && map.samples[1].loop == moder::SampleLoop::Continuous,
              "map samples %zu", map.samples.size());
        moder::SampleBuffer ramp;
        ramp.sampleRate = 48000.0;
        for (int i = 0; i < 400; ++i)
            ramp.left.push_back(static_cast<float>(i) / 400.0f);
        auto source = [&](const std::string& path, std::string& e) -> std::shared_ptr<const moder::SampleBuffer> {
            if (path != "a.wav") {
                e = "not found";
                return nullptr;
            }
            return std::make_shared<moder::SampleBuffer>(ramp);
        };
        std::string err;
        const auto ms = moder::buildMultisample(map, source, &err);
        CHECK(ms && ms->regions.size() == 4 && ms->regions[3].sample == -1 && ms->samples[2] == nullptr &&
                  std::any_of(ms->warnings.begin(), ms->warnings.end(), [](const std::string& w) { return w.find("gone.wav") != std::string::npos; }),
              "missing sample silent");
        CHECK(ms && ms->samples[0] == ms->samples[1], "one buffer per file");
        CHECK(!moder::buildMultisample(map, source, &err, true) && err.find("gone.wav") != std::string::npos, "requireAll: %s", err.c_str());

        // Live edit: zone 1 (key 60..) plays; halve its level mid-note: the playhead carries on
        map.zones[1].root = 69;
        auto before = moder::buildMultisample(map, source);
        map.zones[1].gainDb = -6.0206f;
        auto after = moder::buildMultisample(map, source);
        moder::SlotOscillator osc;
        osc.prepare(48000.0, 100);
        osc.setFrequency(440.0);
        osc.noteOn(1.0f);
        moder::SlotRamps slots{};
        slots[0] = multisampleSlot(before.get());
        std::vector<float> l(200, 0.0f), r(200, 0.0f);
        osc.render(l.data(), r.data(), 100, slots);
        slots[0] = multisampleSlot(after.get());
        osc.render(l.data() + 100, r.data() + 100, 100, slots);
        CHECK(std::abs(l[150] - 0.5f * 150.0f / 400.0f) < 1e-4f, "edited zone plays on at the new level: %g", double(l[150]));
    }

    // Loading: an SFZ file next to its WAV, a sample used twice is decoded once.
    {
        const fs::path dir = fs::temp_directory_path() / "moder_test_sfz";
        fs::create_directories(dir / "sub");
        {
            std::vector<std::int16_t> pcm(256, 16384);
            std::FILE* fp = std::fopen((dir / "sub" / "a.wav").string().c_str(), "wb");
            auto w32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, fp); };
            auto w16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, fp); };
            const auto dataBytes = static_cast<std::uint32_t>(pcm.size() * 2);
            std::fwrite("RIFF", 1, 4, fp); w32(36 + dataBytes); std::fwrite("WAVE", 1, 4, fp);
            std::fwrite("fmt ", 1, 4, fp); w32(16); w16(1); w16(1); w32(44100); w32(88200); w16(2); w16(16);
            std::fwrite("data", 1, 4, fp); w32(dataBytes); std::fwrite(pcm.data(), 2, pcm.size(), fp);
            std::fclose(fp);
            std::FILE* sfz = std::fopen((dir / "inst.sfz").string().c_str(), "wb");
            std::fputs("<control> default_path=sub/\n<region> sample=a.wav hikey=59\n<region> sample=a.wav lokey=60\n", sfz);
            std::fclose(sfz);
        }
        std::string err;
        const auto ms = moder::loadMultisample(dir / "inst.sfz", moder::readWavDecoder(), &err);
        CHECK(ms && ms->samples.size() == 1 && ms->samples[0] && ms->regions.size() == 2, "load: %s", err.c_str());
        if (ms)
            CHECK(ms->name == "inst" && ms->samples[0]->sampleRate == 44100.0 && std::abs(ms->samples[0]->left[0] - 0.5f) < 1e-4f, "sample data");
        std::FILE* bad = std::fopen((dir / "bad.sfz").string().c_str(), "wb");
        std::fputs("<region> sample=missing.wav\n", bad);
        std::fclose(bad);
        CHECK(!moder::loadMultisample(dir / "bad.sfz", moder::readWavDecoder(), &err) && err.find("missing.wav") != std::string::npos,
              "missing sample error: %s", err.c_str());
        fs::remove_all(dir);
    }
}

// Spectral slots: a sine analysed and re-synthesised lands at the played pitch and level; lenses cut; the pool runs out quietly.
static std::shared_ptr<const moder::SpectralSource> sineSource(double hz, double fs, double seconds) {
    const int n = static_cast<int>(fs * seconds);
    moder::Multisample ms;
    auto buf = std::make_shared<moder::SampleBuffer>();
    buf->sampleRate = fs;
    for (int i = 0; i < n; ++i)
        buf->left.push_back(0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / fs)));
    ms.samples.push_back(buf);
    moder::SampleRegion r;
    r.end = n - 1;
    ms.regions.push_back(r);
    return moder::analyzeSpectral(ms, true);
}

struct SpectralRun {
    double hz = 0.0, rms = 0.0;
};
static SpectralRun runSpectral(const moder::SpectralSource& src, const moder::SpectralSettings& set, double playHz, int unison = 1) {
    constexpr double fs = 48000.0;
    constexpr int block = 64, blocks = 600;
    moder::SpectralPool pool;
    pool.prepare();
    moder::SlotOscillator osc;
    osc.prepare(fs, block);
    osc.setSpectralPool(&pool);
    osc.setFrequency(playHz);
    osc.noteOn(1.0f);
    moder::SlotRamps slots{};
    auto& r = slots[0];
    r.table = &moder::builtinWavetable(moder::Waveform::Sine);
    r.levelStart = r.levelEnd = 1.0f;
    r.spectral = &src;
    r.spectralSettings = &set;
    r.unison = unison;
    r.detuneCents = 20.0f;
    std::vector<float> out;
    std::vector<float> l(block), rr(block);
    for (int b = 0; b < blocks; ++b) {
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(rr.begin(), rr.end(), 0.0f);
        osc.render(l.data(), rr.data(), block, slots);
        out.insert(out.end(), l.begin(), l.end());
    }
    SpectralRun res;
    const size_t from = out.size() / 3; // past the start
    int crossings = 0;
    double sum = 0.0;
    for (size_t i = from; i < out.size(); ++i) {
        sum += static_cast<double>(out[i]) * out[i];
        if (i > from && out[i - 1] < 0.0f && out[i] >= 0.0f)
            ++crossings;
    }
    const double seconds = static_cast<double>(out.size() - from) / fs;
    res.hz = crossings / seconds;
    res.rms = std::sqrt(sum / static_cast<double>(out.size() - from));
    return res;
}

static void testSpectral() {
    std::puts("spectral");
    const auto src = sineSource(440.0, 44100.0, 2.0);
    CHECK(src->frames.size() == 1 && src->frames[0]->frames > 10, "frames %d", src->frames.empty() ? 0 : src->frames[0]->frames);
    {
        const auto& f = *src->frames[0];
        const int mid = f.frames / 2;
        int best = 1;
        for (int k = 1; k < moder::kSpectralBins; ++k)
            if (f.amp(mid, k) > f.amp(mid, best))
                best = k;
        const double hz = f.bin(mid, best) * f.binHz();
        CHECK(std::abs(hz - 440.0) < 1.0, "peak at %.2f Hz", hz);
        CHECK(std::abs(f.amp(mid, best) - 0.5f) < 0.08f, "peak amplitude %.3f", static_cast<double>(f.amp(mid, best)));
    }
    moder::SpectralSettings set;
    set.root = 69; // A4: plays the sample at its pitch
    {
        const auto r = runSpectral(*src, set, 440.0);
        CHECK(std::abs(r.hz - 440.0) < 6.0, "plays %.1f Hz", r.hz);
        CHECK(std::abs(r.rms - 0.5 / std::sqrt(2.0)) < 0.08, "rms %.3f", r.rms);
        const auto up = runSpectral(*src, set, 660.0);
        CHECK(std::abs(up.hz - 660.0) < 8.0, "a fifth up plays %.1f Hz", up.hz);
        auto fixed = set;
        fixed.keyTrack = 0.0f;
        const auto still = runSpectral(*src, fixed, 660.0);
        CHECK(std::abs(still.hz - 440.0) < 6.0, "no key track plays %.1f Hz", still.hz);
    }
    {
        auto cut = set;
        cut.lenses[0].type = moder::LensType::Cut;
        cut.lenses[0].t0 = 0.0f;
        cut.lenses[0].t1 = 1.0f;
        cut.lenses[0].f0 = moder::spectralHzToY(200.0f);
        cut.lenses[0].f1 = moder::spectralHzToY(1000.0f);
        cut.lenses[0].feather = 0.0f;
        const auto r = runSpectral(*src, cut, 440.0);
        CHECK(r.rms < 0.02, "cut leaves rms %.4f", r.rms);
        auto keep = cut;
        keep.lenses[0].type = moder::LensType::Keep;
        CHECK(runSpectral(*src, keep, 440.0).rms > 0.25, "keep");
        keep.lenses[0].f0 = moder::spectralHzToY(2000.0f);
        keep.lenses[0].f1 = moder::spectralHzToY(5000.0f);
        CHECK(runSpectral(*src, keep, 440.0).rms < 0.02, "keep elsewhere removes it");
    }
    {
        auto wash = set;
        wash.diffuse = 1.0f;
        wash.contrast = 0.5f;
        wash.play = moder::SpectralPlay::Freeze;
        const auto r = runSpectral(*src, wash, 440.0, 5);
        CHECK(std::isfinite(r.rms) && r.rms > 0.05 && r.rms < 2.0, "diffuse unison rms %.3f", r.rms);
    }
    {
        // Loop crossfade: a tone for the first half, silence after; looping 0.2..0.8 the silent end fades into the
        // tone before the loop start instead of jumping back to it
        moder::Multisample ms;
        auto buf = std::make_shared<moder::SampleBuffer>();
        buf->sampleRate = 44100.0;
        for (int i = 0; i < 88200; ++i)
            buf->left.push_back(i < 44100 ? 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * i / 44100.0)) : 0.0f);
        ms.samples.push_back(buf);
        moder::SampleRegion reg;
        reg.end = 88199;
        ms.regions.push_back(reg);
        const auto half = moder::analyzeSpectral(ms, true);
        auto loop = set;
        loop.speed = 4.0f;
        loop.loopLength = 0.6f;
        loop.loopFade = 0.0f;
        const double hard = runSpectral(*half, loop, 440.0).rms; // (Position 0: runSpectral leaves index at 0)
        loop.loopFade = 0.8f;
        const double soft = runSpectral(*half, loop, 440.0).rms;
        CHECK(std::isfinite(soft) && soft > hard * 1.08, "crossfaded loop end carries the tone: %.3f vs %.3f", soft, hard);
    }
    {
        // Painted Cut over the sine's band silences it; erased, it plays again; painted Boost raises it
        auto paint = std::make_unique<moder::SpectralPaint>();
        auto painted = set;
        painted.paint = paint.get();
        const float y = moder::spectralHzToY(440.0f);
        for (float t = 0.0f; t <= 1.0f; t += 0.01f)
            paint->dab(static_cast<int>(moder::LensType::Cut), t, y, 0.02f, 0.06f, 1.0f, 0.8f, false);
        CHECK(runSpectral(*src, painted, 440.0).rms < 0.03, "painted cut");
        for (float t = 0.0f; t <= 1.0f; t += 0.01f)
            paint->dab(static_cast<int>(moder::LensType::Cut), t, y, 0.02f, 0.06f, 1.0f, 0.8f, true);
        CHECK(paint->used.load() == 0u, "erased paint is empty");
        CHECK(runSpectral(*src, painted, 440.0).rms > 0.25, "erased cut plays");
        paint->dab(static_cast<int>(moder::LensType::Boost), 0.5f, y, 1.0f, 0.1f, 1.0f, 1.0f, false);
        CHECK(runSpectral(*src, painted, 440.0).rms > 0.6, "painted boost");
    }
    {
        moder::SpectralPool pool;
        pool.prepare();
        std::vector<moder::SpectralVoice*> got;
        for (int k = 0; k < moder::SpectralPool::kVoices + 2; ++k)
            got.push_back(pool.claim());
        CHECK(got[moder::SpectralPool::kVoices] == nullptr, "pool exhausted");
        pool.release(got[0]);
        CHECK(pool.claim() != nullptr, "released state is reused");
    }
}

// A one-zone multisample of `buffer` (root C4, covering every key).
std::shared_ptr<const moder::Multisample> oneZone(const moder::SampleBuffer& buffer) {
    moder::SampleMap map;
    map.name = "zone";
    map.samples.push_back(moder::MapSample{.path = "x.wav"});
    map.zones.push_back(moder::MapZone{});
    return moder::buildMultisample(map, [&](const std::string&, std::string&) { return std::make_shared<moder::SampleBuffer>(buffer); });
}

void testWaveChain() {
    std::puts("wavechain");
    constexpr double sr = 48000.0;
    moder::WaveChain chain;
    chain.sources.push_back(oneZone(dcSample(0.5f, 96000)));  // 0: +0.5
    chain.sources.push_back(oneZone(dcSample(-0.5f, 96000))); // 1: -0.5
    moder::SampleBuffer ramp;
    ramp.sampleRate = sr;
    for (int i = 0; i < 96000; ++i)
        ramp.left.push_back(static_cast<float>(i) * 1.0e-5f);
    chain.sources.push_back(oneZone(ramp)); // 2: value = frame * 1e-5 (shows the playback rate)
    chain.names = {"pos", "neg", "ramp"};

    moder::WaveChainChunk c;
    c.sampleRate = sr;
    c.levelStart = c.levelEnd = 1.0f;
    auto render = [&](moder::WaveChainVoice& v, const moder::WaveChainSettings& set, int n) {
        std::vector<float> l(static_cast<size_t>(n)), r(static_cast<size_t>(n));
        int done = 0;
        while (done < n) { // in blocks of 256, as a host would
            const int len = std::min(256, n - done);
            v.render(chain, set, c, l.data() + done, r.data() + done, nullptr, len);
            done += len;
        }
        return l;
    };
    auto twoSteps = [](moder::WaveChainPlay play) {
        moder::WaveChainSettings set;
        set.numSteps = 2;
        set.play = play;
        set.loopStart = 0;
        set.loopEnd = 1;
        set.steps[0].source = 0;
        set.steps[0].seconds = 0.010f;
        set.steps[1].source = 1;
        set.steps[1].seconds = 0.010f;
        return set;
    };

    // Loop: +, -, + again; the steps switch on the sample (with a short declick)
    {
        const auto set = twoSteps(moder::WaveChainPlay::Loop);
        moder::WaveChainVoice v;
        v.noteOn();
        const auto out = render(v, set, 1440);
        CHECK(std::abs(out[100] - 0.5f) < 1.0e-4f, "step 1 plays source 0: %f", out[100]);
        CHECK(std::abs(out[700] + 0.5f) < 1.0e-4f, "step 2 plays source 1: %f", out[700]);
        CHECK(std::abs(out[1100] - 0.5f) < 1.0e-4f, "loops back to step 1: %f", out[1100]);
        CHECK(out[481] > -0.45f && out[540] < out[481], "the old step fades out over the declick (%f, %f)", out[481], out[540]);
    }
    // Once: the last step plays on after the chain ends
    {
        const auto set = twoSteps(moder::WaveChainPlay::Once);
        moder::WaveChainVoice v;
        v.noteOn();
        const auto out = render(v, set, 4800);
        CHECK(std::abs(out[4000] + 0.5f) < 1.0e-4f, "once: the last step plays out: %f", out[4000]);
        CHECK(v.step() == 1, "once: stays on the last step (%d)", v.step());
    }
    // A full crossfade into step 2: half way through it, both steps are at half level and cancel out
    {
        auto set = twoSteps(moder::WaveChainPlay::Once);
        set.steps[1].fade = 1.0f;
        moder::WaveChainVoice v;
        v.noteOn();
        const auto out = render(v, set, 960);
        CHECK(std::abs(out[720]) < 0.02f, "crossfade midpoint: %f", out[720]);
        CHECK(std::abs(out[959] + 0.5f) < 0.02f, "crossfade ends on the new step: %f", out[959]);
    }
    // Rests are silent
    {
        auto set = twoSteps(moder::WaveChainPlay::Once);
        set.steps[1].source = -1;
        moder::WaveChainVoice v;
        v.noteOn();
        const auto out = render(v, set, 960);
        CHECK(std::abs(out[800]) < 1.0e-6f, "rest: %f", out[800]);
    }
    // Fixed pitch ignores the played note, key tracking follows it
    {
        moder::WaveChainSettings set;
        set.numSteps = 1;
        set.steps[0].source = 2;
        set.steps[0].seconds = 1.0f;
        c.playedNote = 72.0; // an octave above the root
        for (const bool track : {false, true}) {
            set.steps[0].keyTrack = track;
            set.steps[0].fixedKey = 60;
            moder::WaveChainVoice v;
            v.noteOn();
            const auto out = render(v, set, 101);
            const float want = (track ? 200.0f : 100.0f) * 1.0e-5f;
            CHECK(std::abs(out[100] - want) < 1.0e-5f, "%s: frame %f (want %f)", track ? "key tracked" : "fixed", out[100] / 1.0e-5f, want / 1.0e-5f);
        }
        set.steps[0].keyTrack = false;
        set.steps[0].fixedKey = 72; // a fixed key above the root plays the sample up an octave on every key
        c.playedNote = 40.0;
        moder::WaveChainVoice v;
        v.noteOn();
        const auto out = render(v, set, 101);
        CHECK(std::abs(out[100] - 200.0e-5f) < 1.0e-5f, "fixed key 72: frame %f", out[100] / 1.0e-5f);
        set.steps[0].start = 0.5f; // start offset: half way into the sample
        moder::WaveChainVoice w;
        w.noteOn();
        const auto half = render(w, set, 101); // (past the step's 0.5 ms declick fade in)
        CHECK(std::abs(half[100] - (0.47999f + 100 * 2.0e-5f)) < 1.0e-3f, "start offset: %f", half[100]);
        CHECK(std::abs(half[0]) < 0.05f, "a step starts from silence (declick): %f", half[0]);
        c.playedNote = 60.0;
    }
    // Step order: Ping-Pong bounces inside the range; Loop leaves it after release and ends
    {
        auto order = [&](moder::WaveChainSettings set, int count, int releaseAfter) {
            for (int k = 0; k < set.numSteps; ++k) {
                set.steps[static_cast<size_t>(k)].source = 0;
                set.steps[static_cast<size_t>(k)].seconds = 0.01f;
            }
            moder::WaveChainVoice v;
            v.noteOn();
            std::vector<int> seen;
            for (int i = 0; i < count; ++i) {
                if (i == releaseAfter)
                    v.noteOff();
                std::vector<float> l(480), r(480);
                seen.push_back(v.step());
                v.render(chain, set, c, l.data(), r.data(), nullptr, 480);
            }
            seen.push_back(v.step());
            return seen;
        };
        moder::WaveChainSettings pp;
        pp.numSteps = 4;
        pp.play = moder::WaveChainPlay::PingPong;
        pp.loopStart = 0;
        pp.loopEnd = 3;
        const auto a = order(pp, 7, 100);
        const std::vector<int> wantA{-1, 1, 2, 3, 2, 1, 0, 1};
        CHECK(a == wantA, "ping-pong order %d %d %d %d %d %d %d %d", a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);

        moder::WaveChainSettings lp;
        lp.numSteps = 3;
        lp.play = moder::WaveChainPlay::Loop;
        lp.loopStart = lp.loopEnd = 0;
        const auto b = order(lp, 6, 2);
        const std::vector<int> wantB{-1, 0, 0, 1, 2, 2, 2};
        CHECK(b == wantB, "loop then release %d %d %d %d %d %d %d", b[0], b[1], b[2], b[3], b[4], b[5], b[6]);
    }
    // A new chain published under a playing step (a sound added): the step moves over to the new chain's sound,
    // and the old chain can be freed
    {
        moder::WaveChainSettings set;
        set.numSteps = 1;
        set.steps[0].source = 0;
        set.steps[0].seconds = 1.0f;
        auto before = std::make_unique<moder::WaveChain>();
        before->sources.push_back(oneZone(dcSample(0.5f, 96000)));
        moder::WaveChainVoice v;
        v.noteOn();
        std::vector<float> l(256), r(256);
        v.render(*before, set, c, l.data(), r.data(), nullptr, 256);
        moder::WaveChain after;
        after.sources.push_back(oneZone(dcSample(0.25f, 96000)));
        before.reset(); // freed, as the loader does two blocks after publishing
        std::fill(l.begin(), l.end(), 0.0f);
        v.render(after, set, c, l.data(), r.data(), nullptr, 256);
        CHECK(std::abs(l[100] - 0.25f) < 1.0e-4f, "plays the new chain's sound: %f", l[100]);
    }
    // Oscillator sources (wavetables): a phase accumulator at the step's pitch, Start picks the frame
    {
        std::vector<float> sine(2048), square(2048);
        for (int i = 0; i < 2048; ++i) {
            sine[static_cast<size_t>(i)] = static_cast<float>(std::sin(2.0 * std::numbers::pi * i / 2048.0));
            square[static_cast<size_t>(i)] = i < 1024 ? 0.8f : -0.8f;
        }
        moder::WaveChain osc;
        osc.sources.push_back(nullptr);
        osc.tables.push_back(moder::makeWavetable("sine-square", {sine, square}));
        moder::WaveChainSettings set;
        set.numSteps = 1;
        set.steps[0].source = 0;
        set.steps[0].seconds = 1.0f;
        auto crossings = [&](bool track, int fixedKey, double played, float start) {
            set.steps[0].keyTrack = track;
            set.steps[0].fixedKey = fixedKey;
            set.steps[0].start = start;
            c.playedNote = played;
            moder::WaveChainVoice v;
            v.noteOn();
            std::vector<float> l(4800), r(4800);
            v.render(osc, set, c, l.data(), r.data(), nullptr, 4800);
            int n = 0;
            float peak = 0.0f;
            for (size_t i = 1; i < l.size(); ++i) {
                n += (l[i - 1] < 0.0f) != (l[i] < 0.0f) ? 1 : 0;
                peak = std::max(peak, std::abs(l[i]));
            }
            return std::pair<int, float>{n, peak};
        };
        // 0.1 s: C4 crosses zero ~52 times, C5 ~105
        const auto fixed = crossings(false, 60, 72.0, 0.0f);
        const auto tracked = crossings(true, 60, 72.0, 0.0f);
        CHECK(std::abs(fixed.first - 52) <= 2, "fixed C4 oscillator: %d crossings", fixed.first);
        CHECK(std::abs(tracked.first - 105) <= 2, "key-tracked oscillator at C5: %d crossings", tracked.first);
        CHECK(fixed.second > 0.5f, "it sounds (%f)", fixed.second);
        const auto squareFrame = crossings(false, 60, 60.0, 1.0f); // Start 100 %: the last frame
        CHECK(std::abs(squareFrame.first - 52) <= 2 && squareFrame.second > fixed.second * 0.9f, "the square frame: %d, peak %f",
              squareFrame.first, squareFrame.second);

        // The macros: Wave shifts the frame live, Rate scales every step length
        auto squareness = [&](float waveMacro, float rateMacro, double* length) {
            set.steps[0].keyTrack = false;
            set.steps[0].start = 0.0f; // the sine frame
            c.macros = {rateMacro, waveMacro, 0.5f, 0.5f};
            moder::WaveChainVoice v;
            v.noteOn();
            std::vector<float> l(4800), r(4800);
            v.render(osc, set, c, l.data(), r.data(), nullptr, 4800);
            float peak = 0.0f;
            for (float x : l)
                peak = std::max(peak, std::abs(x));
            int high = 0;
            for (size_t i = 480; i < l.size(); ++i)
                high += std::abs(l[i]) > 0.7f * peak ? 1 : 0;
            if (length != nullptr)
                *length = v.stepLength();
            return static_cast<float>(high) / static_cast<float>(l.size() - 480);
        };
        double asSet = 0.0, faster = 0.0;
        const float sineShape = squareness(0.5f, 0.5f, &asSet);
        const float shifted = squareness(1.0f, 1.0f, &faster); // Wave +100 %: the square frame; Rate x4
        CHECK(sineShape < 0.6f && shifted > 0.85f, "Wave macro moves the frame: %f -> %f", sineShape, shifted);
        CHECK(std::abs(asSet - 1.0) < 1.0e-6 && std::abs(faster - 0.25) < 1.0e-6, "Rate macro: %f s -> %f s", asSet, faster);
        c.macros = {0.5f, 0.5f, 0.5f, 0.5f};
        CHECK(std::abs(moder::chainMacroFade(0.3f, 0.5f) - 0.3f) < 1.0e-6f && moder::chainMacroFade(0.3f, 0.0f) == 0.0f
                  && std::abs(moder::chainMacroFade(0.3f, 1.0f) - 1.0f) < 1.0e-6f && std::abs(moder::chainMacroRate(0.0f) - 0.25) < 1.0e-9,
              "X-Fade and Rate macro curves");
        c.playedNote = 60.0;
    }
    // Tempo sync: four sixteenths at 120 BPM are half a second; Rate speeds every step up
    {
        moder::WaveChainSettings set;
        set.sync = true;
        set.bpm = 120.0;
        set.steps[0].sixteenths = 4.0f;
        CHECK(std::abs(set.stepSeconds(0) - 0.5) < 1.0e-9, "synced length %f", set.stepSeconds(0));
        set.rate = 2.0f;
        CHECK(std::abs(set.stepSeconds(0) - 0.25) < 1.0e-9, "rate x2 %f", set.stepSeconds(0));
    }
    // In a slot: Index picks the start step
    {
        moder::WaveChainSettings set = twoSteps(moder::WaveChainPlay::Loop);
        moder::SlotOscillator osc;
        osc.prepare(sr, 256);
        moder::WaveChainPool pool;
        osc.setWaveChainPool(&pool);
        osc.setFrequency(261.6255653);
        osc.resetPhase();
        osc.noteOn(1.0f);
        moder::SlotRamps slots{};
        auto& s = slots[0];
        s.table = &moder::builtinWavetable(moder::Waveform::Sine);
        s.waveChain = &chain;
        s.waveChainSettings = &set;
        s.levelStart = s.levelEnd = 1.0f;
        s.indexStart = s.indexEnd = 1.0f; // the last step
        std::vector<float> l(256), r(256);
        osc.render(l.data(), r.data(), 256, slots);
        CHECK(l[100] < -0.3f, "index starts on step 2: %f", l[100]);
        CHECK(pool.inUse() == 1, "the slot took one chain state (%d)", pool.inUse());
        s.waveChain = nullptr; // switched to another type: the state goes back to the pool
        osc.render(l.data(), r.data(), 256, slots);
        CHECK(pool.inUse() == 0, "released (%d)", pool.inUse());
    }
}

void testGranular() {
    std::puts("granular");
    constexpr double sr = 48000.0;
    // Windows and pitch quantising
    CHECK(std::abs(moder::grainWindow(moder::GrainWindow::Hann, 0.0f, 0.5f) - 1.0f) < 1.0e-3f, "hann peaks in the middle");
    CHECK(moder::grainWindow(moder::GrainWindow::Hann, 0.0f, 0.0f) == 0.0f && moder::grainWindow(moder::GrainWindow::Gauss, 0.0f, 0.999f) < 0.01f,
          "windows close at the ends");
    CHECK(moder::grainWindow(moder::GrainWindow::Hann, 0.8f, 0.86f) > 0.99f, "skew moves the peak later");
    CHECK(moder::grainWindow(moder::GrainWindow::Perc, 0.0f, 0.05f) > moder::grainWindow(moder::GrainWindow::Perc, 0.0f, 0.6f), "perc decays");
    for (int w = 0; w < static_cast<int>(moder::GrainWindow::Count); ++w)
        CHECK(moder::grainWindow(static_cast<moder::GrainWindow>(w), 0.0f, 0.999f) < 0.2f, "window %d closes", w);
    CHECK(moder::quantiseGrainPitch(moder::GrainQuant::Octaves, 7.0f) == 12.0f, "octaves");
    CHECK(moder::quantiseGrainPitch(moder::GrainQuant::Fifths, 5.0f) == 7.0f, "fifths");
    CHECK(moder::quantiseGrainPitch(moder::GrainQuant::Fifths, -4.0f) == -5.0f, "fifths below");
    CHECK(moder::quantiseGrainPitch(moder::GrainQuant::Minor, 4.2f) == 5.0f, "minor scale");
    CHECK(moder::quantiseGrainPitch(moder::GrainQuant::Semitones, 2.4f) == 2.0f, "semitones");

    moder::SampleBuffer ramp; // value = frame * 1e-5: shows where grains read
    ramp.sampleRate = sr;
    for (int i = 0; i < 96000; ++i)
        ramp.left.push_back(static_cast<float>(i) * 1.0e-5f);
    moder::GranularSource rampSrc{.name = "ramp", .single = true, .ms = oneZone(ramp)};
    moder::GranularSource dcSrc{.name = "dc", .single = true, .ms = oneZone(dcSample(0.5f, 96000))};

    moder::GranularChunk c;
    c.sampleRate = sr;
    c.levelStart = c.levelEnd = 1.0f;
    c.playedNote = 60.0;
    auto quiet = [] {
        moder::GranularSettings s;
        s.spray = 0.0f;
        s.jitter = 0.0f;
        s.panRand = 0.0f;
        return s;
    };
    auto render = [&](moder::GranularVoice& v, const moder::GranularSource& src, const moder::GranularSettings& set, int n) {
        std::vector<float> l(static_cast<size_t>(n)), r(static_cast<size_t>(n));
        for (int done = 0; done < n; done += 256)
            v.render(src, set, c, l.data() + done, r.data() + done, nullptr, std::min(256, n - done));
        return l;
    };

    // A steady cloud: grains overlap about Density deep, and the output is steady
    {
        auto set = quiet();
        set.scan = moder::GrainScan::Freeze;
        moder::GranularVoice v;
        v.noteOn();
        const auto out = render(v, dcSrc, set, 24000);
        CHECK(v.activeGrains() >= 4 && v.activeGrains() <= 6, "density 4 overlaps about 4 grains: %d", v.activeGrains());
        float lo = 1.0e9f, hi = 0.0f;
        for (size_t i = 12000; i < out.size(); ++i) {
            lo = std::min(lo, out[i]);
            hi = std::max(hi, out[i]);
        }
        CHECK(lo > 0.1f && hi < 1.5f && hi - lo < 0.5f * hi, "a steady level (%f .. %f)", lo, hi);
    }
    // Key tracking: an octave up reads twice as fast; reverse grains read backwards
    for (const bool reverse : {false, true}) {
        auto set = quiet();
        set.scan = moder::GrainScan::Freeze;
        set.maxGrains = 1;
        set.sizeMs = 200.0f;
        set.reverse = reverse ? 1.0f : 0.0f;
        c.posStart = c.posEnd = 0.5f;
        c.playedNote = 72.0;
        moder::GranularVoice v;
        v.noteOn();
        render(v, rampSrc, set, 1);
        std::array<moder::GranularVoice::GrainView, 4> g{};
        CHECK(v.grains(g.data(), 4) == 1, "one grain");
        const float p0 = g[0].position;
        render(v, rampSrc, set, 480);
        v.grains(g.data(), 4);
        const float moved = (g[0].position - p0) * 95999.0f;
        CHECK(std::abs(moved - (reverse ? -960.0f : 960.0f)) < 4.0f, "an octave up moves 2 frames per sample (%s): %f", reverse ? "reverse" : "forward", moved);
        if (!reverse)
            CHECK(std::abs(p0 - 0.5f) < 1.0e-3f, "the grain starts at Position: %f", p0);
        c.playedNote = 60.0;
        c.posStart = c.posEnd = 0.0f;
    }
    // Sync: one grain per sixteenth at 120 bpm (8 a second)
    {
        auto set = quiet();
        set.scan = moder::GrainScan::Freeze;
        set.emit = moder::GrainEmit::Sync;
        set.rateSixteenths = 1.0f;
        set.bpm = 120.0;
        set.sizeMs = 20.0f;
        set.window = moder::GrainWindow::Rect;
        moder::GranularVoice v;
        v.noteOn();
        const auto out = render(v, dcSrc, set, 48000);
        int onsets = 0;
        for (size_t i = 1; i < out.size(); ++i)
            onsets += out[i - 1] == 0.0f && out[i] != 0.0f ? 1 : 0;
        onsets += out[0] != 0.0f ? 1 : 0;
        CHECK(onsets == 8, "8 grains in a second: %d", onsets);
    }
    // The scan head moves at Speed through the sample (2 s long) and loops
    {
        auto set = quiet();
        set.scan = moder::GrainScan::Loop;
        set.speed = 1.0f;
        moder::GranularVoice v;
        v.noteOn();
        render(v, dcSrc, set, 24000);
        CHECK(std::abs(v.position() - 0.25f) < 0.01f, "half a second in: 25%%: %f", v.position());
        render(v, dcSrc, set, 96000);
        CHECK(std::abs(v.position() - 0.25f) < 0.01f, "looped round: %f", v.position());
        set.scan = moder::GrainScan::PingPong;
        set.loopLength = 0.5f;
        moder::GranularVoice p;
        p.noteOn();
        render(p, dcSrc, set, 72000); // 1.5 s: up to 50 % at 1 s, back to 25 %
        CHECK(std::abs(p.position() - 0.25f) < 0.01f, "ping-pong turns at the loop end: %f", p.position());
    }
    // Max grains caps the cloud; the Density macro scales it
    {
        auto set = quiet();
        set.scan = moder::GrainScan::Freeze;
        set.density = 16.0f;
        set.maxGrains = 3;
        moder::GranularVoice v;
        v.noteOn();
        render(v, dcSrc, set, 9600);
        CHECK(v.activeGrains() == 3, "capped at 3: %d", v.activeGrains());
        set.maxGrains = 64;
        set.density = 2.0f;
        c.macros[1] = 1.0f; // x4
        moder::GranularVoice w;
        w.noteOn();
        render(w, dcSrc, set, 9600);
        CHECK(w.activeGrains() >= 7 && w.activeGrains() <= 9, "the macro quadruples the density: %d", w.activeGrains());
        c.macros[1] = 0.5f;
    }
    // Pitch emission: grains at the played frequency
    {
        auto set = quiet();
        set.scan = moder::GrainScan::Freeze;
        set.emit = moder::GrainEmit::Pitch;
        set.sizeMs = 2.0f;
        set.window = moder::GrainWindow::Rect;
        c.playedNote = 69.0 - 24.0; // 110 Hz: a grain every 436 samples
        moder::GranularVoice v;
        v.noteOn();
        const auto out = render(v, dcSrc, set, 48000);
        int onsets = 0;
        for (size_t i = 1; i < out.size(); ++i)
            onsets += out[i - 1] == 0.0f && out[i] != 0.0f ? 1 : 0;
        CHECK(std::abs(onsets - 109) <= 2, "110 grains a second: %d", onsets + 1);
        c.playedNote = 60.0;
    }
    // Randomness stays in range and stays finite
    {
        moder::GranularSettings set;
        set.spray = 1.0f;
        set.pitchRand = 24.0f;
        set.panRand = 1.0f;
        set.levelRand = 1.0f;
        set.sizeRand = 1.0f;
        set.reverse = 0.5f;
        set.jitter = 1.0f;
        set.glide = 12.0f;
        c.macros = {1.0f, 1.0f, 1.0f, 1.0f};
        moder::GranularVoice v;
        v.noteOn();
        const auto out = render(v, rampSrc, set, 48000);
        bool finite = true;
        float peak = 0.0f;
        for (const float x : out) {
            finite = finite && std::isfinite(x);
            peak = std::max(peak, std::abs(x));
        }
        CHECK(finite && peak > 0.01f && peak < 4.0f, "chaos is finite and bounded: %f", peak);
        c.macros = {0.5f, 0.5f, 0.5f, 0.5f};
    }
    // No clicks: the largest sample-to-sample jump stays tiny where grains run off the sample, across the loop seam
    // (a ramp jumps from its end back to 0 there) and when a sounding note is retriggered
    {
        auto maxJump = [](const std::vector<float>& x, size_t from = 1) {
            float j = 0.0f;
            for (size_t i = std::max<size_t>(from, 1); i < x.size(); ++i)
                j = std::max(j, std::abs(x[i] - x[i - 1]));
            return j;
        };
        auto set = quiet();
        set.sizeMs = 200.0f;
        set.window = moder::GrainWindow::Rect; // (the flattest window: an edge cut would show fully)
        c.posStart = c.posEnd = 0.97f;         // grains run past the end of the 2 s sample
        for (const auto scan : {moder::GrainScan::Freeze, moder::GrainScan::Once, moder::GrainScan::PingPong}) {
            set.scan = scan;
            moder::GranularVoice v;
            v.noteOn();
            const auto out = render(v, dcSrc, set, 48000);
            CHECK(maxJump(out) < 0.01f, "grains fade at the sample's end (scan %d): %f", static_cast<int>(scan), maxJump(out));
        }
        set.reverse = 1.0f; // reversed grains an octave up run off the start
        set.scan = moder::GrainScan::Freeze;
        c.posStart = c.posEnd = 0.01f;
        c.playedNote = 72.0;
        {
            moder::GranularVoice v;
            v.noteOn();
            const auto out = render(v, dcSrc, set, 48000);
            CHECK(maxJump(out) < 0.01f, "reversed grains fade at the sample's start: %f", maxJump(out));
        }
        c.playedNote = 60.0;
        set.reverse = 0.0f;
        set.window = moder::GrainWindow::Hann;
        set.scan = moder::GrainScan::Loop;
        c.posStart = c.posEnd = 0.9f;
        for (const float seam : {0.05f, 0.0f}) {
            set.seamFade = seam;
            moder::GranularVoice v;
            v.noteOn();
            const auto out = render(v, rampSrc, set, 96000); // the head crosses the seam
            CHECK(maxJump(out) < 0.01f, "the loop seam (x-fade %g) doesn't click: %f", static_cast<double>(seam), maxJump(out));
        }
        set.seamFade = 0.05f;
        {
            moder::GranularVoice v;
            v.noteOn();
            auto out = render(v, dcSrc, set, 9600);
            v.noteOn(); // retrigger while grains sound
            const auto more = render(v, dcSrc, set, 4800);
            out.insert(out.end(), more.begin(), more.end());
            CHECK(maxJump(out, 9000) < 0.01f, "a retrigger fades the old grains: %f", maxJump(out, 9000));
        }
        c.posStart = c.posEnd = 0.0f;
    }
    // Through the oscillator: the slot plays, and reports its head and grains
    {
        moder::SlotOscillator osc;
        osc.prepare(sr, 256);
        moder::GranularPool pool;
        osc.setGranularPool(&pool);
        osc.setFrequency(261.6255653005986);
        auto set = quiet();
        moder::SlotRamps slots{};
        auto& slot = slots[0];
        slot.table = &moder::builtinWavetable(moder::Waveform::Sine);
        slot.granular = &dcSrc;
        slot.granularSettings = &set;
        slot.levelStart = slot.levelEnd = 1.0f;
        slot.warpEnd = {0.5f, 0.5f, 0.5f, 0.5f};
        moder::SamplePlayheads heads;
        slot.playheads = &heads;
        osc.noteOn(1.0f);
        std::vector<float> l(256), r(256);
        float peak = 0.0f;
        for (int b = 0; b < 40; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            heads.beginBlock();
            osc.render(l.data(), r.data(), 256, slots);
            for (const float x : l)
                peak = std::max(peak, std::abs(x));
        }
        CHECK(peak > 0.05f, "the granular slot sounds: %f", peak);
        CHECK(pool.inUse() == 1 && osc.granularVoice(0) != nullptr, "it took state from the pool");
        CHECK(heads.heads(0).size() == 1 && !heads.heads(moder::kGrainHeadTag).empty(), "head and grains reported");
    }
}

// The display's impulse response: a 24 dB low-pass at 1 kHz passes the bass, cuts the top, peaks with resonance,
// and the ladders stay finite at full resonance.
void testFilterImpulseResponse() {
    std::puts("filter impulse response");
    constexpr int n = 8192;
    constexpr double rate = 48000.0;
    auto magAt = [](const std::vector<float>& ir, double hz) {
        std::vector<std::complex<double>> spec(ir.begin(), ir.end());
        moder::Fft(n).forward(spec.data());
        return std::abs(spec[static_cast<size_t>(std::lround(hz / rate * n))]);
    };
    std::vector<float> ir(n);
    moder::FilterSettings s;
    s.type = moder::FilterLp24;
    s.cutoff = 1000.0f;
    moder::FilterSlot::impulseResponse(s, rate, ir.data(), n);
    const double pass = magAt(ir, 100.0), stop = magAt(ir, 10000.0);
    CHECK(std::abs(pass - 1.0) < 0.05, "passband %f\n", pass);
    CHECK(stop < 0.001, "stopband %f (24 dB/oct: ~-80 dB)\n", stop);
    s.res = 0.9f;
    moder::FilterSlot::impulseResponse(s, rate, ir.data(), n);
    CHECK(magAt(ir, 1000.0) > 2.0, "resonant peak %f\n", magAt(ir, 1000.0));
    for (int type : {moder::FilterJunoLp, moder::FilterMoogLp24, moder::FilterMs20Lp, moder::FilterSteinerLp,
                     moder::FilterJp4Lp, moder::FilterCombPos}) {
        s.type = type;
        s.res = 1.0f;
        moder::FilterSlot::impulseResponse(s, rate, ir.data(), n);
        bool finite = true;
        for (float v : ir)
            finite = finite && std::isfinite(v) && std::abs(v) < 1.0e4f;
        CHECK(finite, "type %d blew up at full resonance\n", type);
    }
}

// Cutoff modulation (a snappy envelope opening a closed filter) follows within the block; only knob
// moves glide. A 5 kHz sine through an LP24 at 20 Hz, opened 10 octaves after the first block.
void testFilterModulationIsFast() {
    std::puts("filter: modulation bypasses the knob glide");
    constexpr double rate = 48000.0;
    constexpr int block = 32, n = 48 * 12;
    auto run = [&](bool viaMod) {
        moder::FilterSlot f;
        f.prepare(rate);
        moder::FilterSettings s;
        s.type = moder::FilterLp24;
        s.cutoff = 20.0f;
        std::vector<float> x(n);
        for (int i = 0; i < n; ++i)
            x[static_cast<size_t>(i)] = static_cast<float>(std::sin(2.0 * M_PI * 5000.0 * i / rate));
        for (int at = 0; at < n; at += block) {
            if (at > 0) {
                if (viaMod)
                    s.cutoffModOct = 10.0f;
                else
                    s.cutoff = 20000.0f;
            }
            f.process(s, x.data() + at, nullptr, block, 60.0f);
        }
        double sum = 0.0; // 2..12 ms
        for (int i = 96; i < n; ++i)
            sum += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
        return std::sqrt(2.0 * sum / (n - 96)); // 1 = the sine at full level
    };
    const double mod = run(true), knob = run(false);
    CHECK(mod > 0.85, "modulated cutoff opened slowly: level %f over 2..12 ms\n", mod);
    CHECK(knob < 0.5, "knob moves should still glide: level %f over 2..12 ms\n", knob);
}

void testPhysical() {
    std::puts("physical: tuning, odd harmonics, decay, held exciters, stability, slot integration");
    using moder::PhysExciter;
    using moder::PhysResonator;
    const double fs = 48000.0;
    auto play = [&](const moder::PhysicalSettings& ps, double hz, int n, float vel = 0.8f) {
        auto v = std::make_unique<moder::PhysicalVoice>();
        v->restart(false);
        const moder::PhysicalMacros m = ps.macros();
        std::vector<float> l(static_cast<size_t>(n)), r(static_cast<size_t>(n));
        for (int at = 0; at < n; at += 256) {
            const int k = std::min(256, n - at);
            v->render(ps, m, hz, fs, vel, 1.0f, 1.0f, 0.0f, 0.0f, l.data() + at, r.data() + at, nullptr, k);
        }
        return l;
    };
    auto peakHz = [&](const std::vector<float>& x, double around, size_t from) {
        double best = 0.0, at = around;
        for (double f = around * 0.97; f <= around * 1.03; f += around * 0.0005) {
            const double a = partialAmp(x, fs, f, from, around);
            if (a > best) {
                best = a;
                at = f;
            }
        }
        return at;
    };
    auto rms = [](const std::vector<float>& x, size_t from, size_t to) {
        double q = 0.0;
        for (size_t i = from; i < to; ++i)
            q += double(x[i]) * x[i];
        return std::sqrt(q / double(to - from));
    };

    // String pluck: in tune at low and high pitches (loop filter / allpass delays compensated)
    for (const double hz : {110.0, 440.0, 1760.0})
        for (const float mat : {0.0f, 0.6f}) {
            moder::PhysicalSettings ps;
            ps.decay = 0.8f;
            ps.material = mat;
            const auto x = play(ps, hz, 24000);
            const double f = peakHz(x, hz, 2400);
            CHECK(std::abs(f / hz - 1.0) < 0.004, "string %.0f Hz material %.1f: fundamental at %.2f Hz", hz, mat, f);
        }

    // Tube: odd harmonics
    {
        moder::PhysicalSettings ps;
        ps.resonator = PhysResonator::Tube;
        ps.decay = 0.8f;
        ps.tone = 0.9f;
        const auto x = play(ps, 220.0, 24000);
        const double h1 = partialAmp(x, fs, 220.0, 2400), h2 = partialAmp(x, fs, 440.0, 2400, 220.0), h3 = partialAmp(x, fs, 660.0, 2400, 220.0);
        CHECK(h1 > 0.01 && h2 < 0.25 * h1 && h3 > h2, "tube: partials 1 %.4f, 2 %.4f, 3 %.4f", h1, h2, h3);
    }

    // Decay: a short one is near silent after half a second, a long one isn't
    {
        moder::PhysicalSettings shortD, longD;
        shortD.decay = 0.1f;
        longD.decay = 0.9f;
        for (const auto res : {PhysResonator::String, PhysResonator::Modal}) {
            shortD.resonator = longD.resonator = res;
            const auto a = play(shortD, 220.0, 48000), b = play(longD, 220.0, 48000);
            const double ea = rms(a, 24000, 48000), eb = rms(b, 24000, 48000);
            CHECK(ea < 0.05 * eb && eb > 0.01, "decay (%d): short %.5f, long %.5f", (int) res, ea, eb);
        }
    }

    // Modal harmonic material: the fundamental where it should be
    {
        moder::PhysicalSettings ps;
        ps.resonator = PhysResonator::Modal;
        ps.exciter = PhysExciter::Strike;
        ps.decay = 0.7f;
        const auto x = play(ps, 330.0, 24000);
        CHECK(std::abs(peakHz(x, 330.0, 1200) / 330.0 - 1.0) < 0.002, "modal: fundamental");
    }

    // Held exciters keep sounding; every combination stays finite and bounded, at extreme settings too (every
    // bridge, and with knob 1: three courses, full body / tension / spread)
    for (int e = 0; e < moder::kNumPhysExciters; ++e)
        for (int r = 0; r < moder::kNumPhysResonators; ++r)
            for (int b = 0; b < moder::kNumPhysBridges; ++b)
                for (const float knob : {0.0f, 1.0f}) {
                    moder::PhysicalSettings ps;
                    ps.exciter = static_cast<PhysExciter>(e);
                    ps.resonator = static_cast<PhysResonator>(r);
                    ps.bridge = static_cast<moder::PhysBridge>(b);
                    ps.courses = knob > 0.5f ? moder::kMaxPhysCourses : 1;
                    ps.decay = ps.tone = ps.position = ps.material = ps.force = ps.body = ps.tension = ps.spread = knob;
                    for (const double hz : {30.0, 2000.0}) {
                        const auto x = play(ps, hz, 48000, 1.0f);
                        bool ok = true;
                        float pk = 0.0f;
                        for (const float v : x) {
                            ok = ok && std::isfinite(v);
                            pk = std::max(pk, std::abs(v));
                        }
                        CHECK(ok && pk <= 2.0f, "exciter %d resonator %d bridge %d knobs %.0f at %.0f Hz: peak %.3f", e, r, b, knob, hz, pk);
                    }
                    if (b == 0 && knob == 1.0f && (e == static_cast<int>(PhysExciter::Bow) || e == static_cast<int>(PhysExciter::Blow)
                                                   || e == static_cast<int>(PhysExciter::Noise))) {
                        ps.force = 0.7f;
                        ps.position = 0.2f;
                        ps.tone = 0.6f;
                        ps.material = 0.0f;
                        ps.body = ps.tension = 0.0f;
                        ps.courses = 1;
                        const auto x = play(ps, 220.0, 48000);
                        CHECK(rms(x, 36000, 48000) > 0.01, "held exciter %d resonator %d: still sounding (%.4f)", e, r, rms(x, 36000, 48000));
                    }
                }

    // Courses: in tune with no spread; spread splits the note into detuned strings either side of it
    {
        moder::PhysicalSettings ps;
        ps.decay = 0.9f;
        ps.courses = 2;
        ps.spread = 0.0f;
        const auto same = play(ps, 220.0, 48000);
        CHECK(std::abs(peakHz(same, 220.0, 2400) / 220.0 - 1.0) < 0.004, "courses: two unison strings in tune");
        ps.spread = 1.0f; // +-12.5 cents
        const auto x = play(ps, 220.0, 96000);
        const double up = 220.0 * std::pow(2.0, 12.5 / 1200.0), down = 220.0 * std::pow(2.0, -12.5 / 1200.0);
        const double aUp = partialAmp(x, fs, up, 4800), aDown = partialAmp(x, fs, down, 4800), aMid = partialAmp(x, fs, 220.0, 4800);
        CHECK(aUp > 2.0 * aMid && aDown > 2.0 * aMid, "courses: spread strings at %.4f / %.4f, the note between %.4f", aUp, aDown, aMid);
    }

    // Tension: a loud pluck starts sharp and settles back to the note
    {
        auto pitchAt = [&](const std::vector<float>& x, size_t from, size_t len, double hz) {
            // the autocorrelation peak near the period (parabolic interpolation)
            const double p0 = fs / hz;
            const int lo = static_cast<int>(p0 * 0.8), hi = static_cast<int>(p0 * 1.05) + 1;
            std::vector<double> c(static_cast<size_t>(hi + 2), 0.0);
            for (int lag = lo - 1; lag <= hi + 1; ++lag)
                for (size_t i = from; i < from + len; ++i)
                    c[static_cast<size_t>(lag)] += double(x[i]) * x[i + static_cast<size_t>(lag)];
            int best = lo;
            for (int lag = lo; lag <= hi; ++lag)
                if (c[static_cast<size_t>(lag)] > c[static_cast<size_t>(best)])
                    best = lag;
            const double ym = c[static_cast<size_t>(best - 1)], y0 = c[static_cast<size_t>(best)], yp = c[static_cast<size_t>(best + 1)];
            const double den = ym - 2.0 * y0 + yp;
            return fs / (best + (den != 0.0 ? 0.5 * (ym - yp) / den : 0.0));
        };
        moder::PhysicalSettings ps;
        ps.decay = 0.5f;
        ps.tone = 0.3f;
        ps.force = 1.0f;
        ps.tension = 1.0f;
        const auto x = play(ps, 220.0, 48000, 1.0f);
        const double early = pitchAt(x, 480, 2400, 220.0), late = pitchAt(x, 28800, 4800, 220.0);
        CHECK(early > late * 1.02 && std::abs(late / 220.0 - 1.0) < 0.01, "tension: starts at %.1f Hz, settles at %.1f Hz", early, late);
        ps.tension = 0.0f;
        const auto flat = play(ps, 220.0, 48000, 1.0f);
        const double e0 = pitchAt(flat, 480, 2400, 220.0);
        CHECK(std::abs(e0 / 220.0 - 1.0) < 0.01, "tension off: starts in tune (%.1f Hz)", e0);
    }

    // Bridge: Buzz moves energy up into the middle harmonics (and stays in tune); Body changes the colour
    {
        auto midOverLow = [&](const std::vector<float>& x) {
            double lo = 0.0, mid = 0.0;
            for (int h = 1; h < 20; ++h) {
                const double a = partialAmp(x, fs, 147.0 * h, 4800, 147.0);
                (h < 6 ? lo : mid) += a * a;
            }
            return std::sqrt(mid / std::max(lo, 1e-12));
        };
        moder::PhysicalSettings ps;
        ps.decay = 0.7f;
        ps.tone = 0.5f;
        const auto flat = play(ps, 147.0, 24000);
        ps.bridge = moder::PhysBridge::Buzz;
        const auto buzz = play(ps, 147.0, 24000);
        const double rf = midOverLow(flat), rb = midOverLow(buzz);
        CHECK(rb > 1.25 * rf, "bridge: buzz harmonics 6..19 / 1..5 at %.3f vs flat %.3f", rb, rf);
        const double fb = peakHz(play(ps, 147.0, 48000), 147.0, 24000);
        CHECK(std::abs(fb / 147.0 - 1.0) < 0.004, "bridge: buzz stays in tune (%.2f Hz)", fb);
        ps.bridge = moder::PhysBridge::Flat;
        ps.body = 0.66f;
        const auto body = play(ps, 147.0, 24000);
        double diff = 0.0;
        for (size_t i = 0; i < body.size(); ++i)
            diff = std::max(diff, double(std::abs(body[i] - flat[i])));
        CHECK(diff > 0.01, "body: colours the sound (max difference %.4f)", diff);
    }

    // Through the slot oscillator, with a pool: sounds; without one: silent
    {
        moder::PhysicalSettings ps;
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r.table = &moder::builtinWavetable(moder::Waveform::Sine);
        r.physical = &ps;
        r.phys = ps.macros();
        r.levelStart = r.levelEnd = 1.0f;
        auto pool = std::make_unique<moder::PhysicalPool>();
        auto osc = std::make_unique<moder::SlotOscillator>();
        osc->prepare(fs, 256);
        osc->setPhysicalPool(pool.get());
        osc->resetPhase();
        osc->setFrequency(220.0);
        std::vector<float> l(4096), rr(4096);
        for (int at = 0; at < 4096; at += 256)
            osc->render(l.data() + at, rr.data() + at, 256, slots);
        CHECK(rms(l, 0, 4096) > 0.01 && pool->inUse() == 1, "slot: sounds (%.4f), one state claimed", rms(l, 0, 4096));
        slots[0].physical = nullptr; // switched to another type: the state goes back
        osc->render(l.data(), rr.data(), 256, slots);
        CHECK(pool->inUse() == 0, "slot: state released");
    }
}

void testPhaseDist() {
    std::puts("Phase distortion slot");
    namespace pd = moder::pd;
    // No warp: every non-resonant wave is the plain cosine
    for (int w = 0; w < 5; ++w) {
        double err = 0.0;
        for (int i = 0; i < 64; ++i) {
            const double x = i / 64.0;
            err = std::max(err, std::abs(pd::sample(w, x, 0.0) - std::cos(pd::kTwoPi * x)));
        }
        CHECK(err < 1e-9, "wave %d at DCW 0 is a cosine (err %.2e)", w, err);
    }
    for (int w : {0, 1, 2, 3, 4, 5, 6, 7}) // continuous across the cycle reset (the resonant windows included)
        CHECK(std::abs(pd::sample(w, 0.0, 0.8) - pd::sample(w, 0.999999, 0.8)) < 0.02, "wave %d wraps (%.3f / %.3f)", w,
              pd::sample(w, 0.0, 0.8), pd::sample(w, 0.999999, 0.8));

    // Envelope: rises to step 0, holds at the sustain step, released goes on to the end
    moder::PdEnvelope e;
    e.rate = {99, 99, 99, 0, 0, 0, 0, 0};
    e.level = {99, 50, 0, 0, 0, 0, 0, 0};
    e.sustain = 1;
    e.end = 2;
    pd::EnvState es;
    es.start(false);
    double v = es.advance(e, 0.5, 1.0);
    CHECK(std::abs(v - 50.0) < 1e-6, "env holds at the sustain level (%.2f)", v);
    v = es.advance(e, 2.0, 1.0);
    CHECK(std::abs(v - 50.0) < 1e-6 && !es.finished(), "env still held");
    es.release(e);
    v = es.advance(e, 0.5, 1.0);
    CHECK(v < 1e-6 && es.finished(), "env released to the end (%.2f)", v);
    { // released before the sustain: skips to the step after it
        pd::EnvState early;
        early.start(false);
        e.rate[0] = 0; // slow attack
        early.advance(e, 0.1, 1.0);
        early.release(e);
        CHECK(early.step == 2, "early release goes to the step after the sustain (%d)", early.step);
    }

    const double fs = 48000.0, hz = 220.0;
    const int n = 1 << 14;
    const auto* sine = &moder::builtinWavetable(moder::Waveform::Sine);
    auto voice = [](int wave, int dcw) {
        moder::PdSettings s = moder::PdSettings::init();
        auto& l = s.lines[0];
        l.wave1 = wave;
        l.dcw.rate = {99, 0, 0, 0, 0, 0, 0, 0};
        l.dcw.level = {static_cast<std::uint8_t>(dcw), 0, 0, 0, 0, 0, 0, 0};
        l.dcw.sustain = 0;
        l.dcw.end = 1;
        return s;
    };
    auto play = [&](const moder::PdSettings& ps, float warp = 0.0f) {
        moder::SlotRamps slots{};
        auto& r = slots[0];
        r.table = sine;
        r.pd = &ps;
        r.pdWarp = warp;
        r.levelStart = r.levelEnd = 1.0f;
        return renderStereo(slots, fs, hz, n);
    };
    const size_t settle = 8192;
    const auto sineOut = play(voice(0, 0)), sawOut = play(voice(0, 99));
    const double s1 = partialAmp(sineOut.l, fs, hz, settle), s2 = partialAmp(sineOut.l, fs, 2.0 * hz, settle, hz);
    const double w1 = partialAmp(sawOut.l, fs, hz, settle), w2 = partialAmp(sawOut.l, fs, 2.0 * hz, settle, hz);
    CHECK(s1 > 0.3 && s2 < 0.01 * s1, "DCW 0: a sine (1st %.3f, 2nd %.4f)", s1, s2);
    CHECK(w2 > 0.25 * w1, "DCW 99 saw: harmonics (1st %.3f, 2nd %.3f)", w1, w2);
    const auto warped = play(voice(0, 0), 1.0f);
    CHECK(partialAmp(warped.l, fs, 2.0 * hz, settle, hz) > 0.25 * w1, "the Warp offset adds to the DCW");
    { // resonant: energy moves up to the resonance as the DCW rises
        const auto lo = play(voice(5, 0)), hi = play(voice(5, 99));
        const double lo8 = partialAmp(lo.l, fs, 8.0 * hz, settle, hz), hi8 = partialAmp(hi.l, fs, 8.0 * hz, settle, hz);
        CHECK(hi8 > 4.0 * lo8 + 0.01, "reso: the 8th partial grows with the DCW (%.4f -> %.4f)", lo8, hi8);
    }
    { // 1+1' with a detune: a second, detuned line
        auto two = voice(0, 0);
        two.lineMode = moder::kPdLine11;
        two.detuneNote = 7;
        const auto t = play(two);
        const double fifth = partialAmp(t.l, fs, hz * std::exp2(7.0 / 12.0), settle, hz * 0.5);
        CHECK(fifth > 0.2, "1+1': the detuned line sounds a fifth up (%.3f)", fifth);
        CHECK(std::abs(moder::pd::detuneSemis(two) - 7.0) < 1e-9, "detune semis");
    }
    { // alternating waves: the second wave on every other cycle (a sub-octave appears)
        auto alt = voice(0, 99);
        alt.lines[0].wave2 = 1;
        const auto a = play(alt);
        CHECK(partialAmp(a.l, fs, 0.5 * hz, settle, hz * 0.25) > 0.02, "wave 1 + wave 2 alternate: a sub-harmonic");
    }

    // Sysex: a tone dump with known values decodes
    {
        std::array<std::uint8_t, 128> b{};
        b[0] = 0x03 | (1 << 2);                          // line 1+2', octave +1
        b[3] = 12 + 5;                                   // detune 1 octave 5 notes
        b[4] = 0x20;                                     // vibrato saw down
        b[5] = 10; b[8] = 40; b[11] = 30;                // delay, rate, depth
        b[14] = static_cast<std::uint8_t>((6 << 5) | (1 << 2) | 0x02); // reso + square (second wave on)
        b[15] = static_cast<std::uint8_t>((2 << 6) | 0x20);            // reso 2 window, ring on
        b[16] = 3; b[18] = 7;                            // key follow DCA 3, DCW 7
        b[20] = 3;                                       // DCA end step 3
        b[21] = 119; b[22] = static_cast<std::uint8_t>(99 + 28); // DCA step 1: rate 99, level 99
        b[23] = 60;  b[24] = static_cast<std::uint8_t>(0x80 | (50 + 28)); // step 2: sustain, level 50
        b[71] = static_cast<std::uint8_t>(5 << 5);       // line 2: saw-pulse
        std::vector<std::uint8_t> msg{0xF0, 0x44, 0x00, 0x00, 0x70, 0x20, 0x60};
        for (auto x : b) {
            msg.push_back(x & 0x0F);
            msg.push_back(x >> 4);
        }
        msg.push_back(0xF7);
        std::vector<std::uint8_t> file{0x00, 0x12}; // junk first, then the dump twice (a bank)
        file.insert(file.end(), msg.begin(), msg.end());
        file.insert(file.end(), msg.begin(), msg.end());
        const auto vs = pd::parseSysex(file.data(), file.size());
        CHECK(vs.size() == 2, "sysex: two voices (%zu)", vs.size());
        if (!vs.empty()) {
            const auto& t = vs[0].settings;
            CHECK(t.lineMode == moder::kPdLine12 && t.octave == 1, "sysex: line mode / octave");
            CHECK(t.detuneOctave == 1 && t.detuneNote == 5 && !t.detuneDown, "sysex: detune");
            CHECK(t.vibWave == 2 && t.vibDelay == 10 && t.vibRate == 40 && t.vibDepth == 30, "sysex: vibrato");
            CHECK(t.lines[0].wave1 == 6 && t.lines[0].wave2 == 1 && t.ring && !t.noise, "sysex: waves %d / %d, ring", t.lines[0].wave1, t.lines[0].wave2);
            CHECK(t.lines[0].dcaKeyFollow == 3 && t.lines[0].dcwKeyFollow == 7, "sysex: key follow");
            CHECK(t.lines[0].dca.end == 3 && t.lines[0].dca.sustain == 1 && t.lines[0].dca.rate[0] == 99 && t.lines[0].dca.level[0] == 99
                      && t.lines[0].dca.level[1] == 50,
                  "sysex: DCA envelope");
            CHECK(t.lines[1].wave1 == 4 && t.lines[1].wave2 == moder::kPdWaveNone, "sysex: line 2 wave");
            CHECK(vs[0].program == 0x60, "sysex: program byte");
        }
    }
}

int main() {
    testFilterImpulseResponse();
    testFilterModulationIsFast();
    testGranular();
    testWaveChain();
    testMultisample();
    testFm();
    testVco64();
    testPhaseDist();
    testDx7();
    testFmImport();
    testFmChip();
    testLanes();
    testDistortionAndRing();
    testResonatorFlangerFormant();
    testModulation();
    testArpSeq();
    testMultiOscillator();
    testSculpt();
    testWarpModes();
    testWarp();
    testWarpOversampling();
    testFftRoundTrip();
    testCycleAnalysisMatchesAnalytic();
    testLevelSelectionNeverAliases();
    testRenderedAliasing();
    testWavAndCycles();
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
    testSpectral();
    testPhysical();

    if (failures == 0)
        std::puts("\nALL TESTS PASSED");
    else
        std::printf("\n%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
