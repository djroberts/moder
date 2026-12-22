#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace moder {

// Choice order is saved in plugin state: append only.
enum class NoiseType { White = 0, Pink, Arcade, Brown, Blue, Dust, Metallic, Count };
constexpr int kNumNoiseTypes = static_cast<int>(NoiseType::Count);

// What a noise slot plays for one render chunk.
struct NoiseSettings {
    NoiseType type = NoiseType::White;
    float tone = 0.0f;       // -1 (dark, lowpass) .. 0 (flat) .. +1 (bright, highpass)
    float keyTrack = 0.0f;   // 0 = fixed pitch (every note the same), 1 = rate follows the played pitch
    double rateSemis = 0.0;  // the slot's own octave / semitone offset, on top of key tracking
};

// One noise source, mono. Its rate runs off its own clock (not the slot oscillators' shared phase accumulator):
// a continuous key-track amount makes the rate f^k, which is not a fixed ratio of that phase. The clock and the
// random stream are reset (re-seeded) on every note start, so a note always plays the same noise.
//
//   White / Pink / Brown / Blue: new random points at a (key tracked) rate, straight lines between them. A low rate
//             is a dark, slow noise; the rate tops out at the sample rate (plain full-band noise)
//   Arcade:   C64 SID 23-bit LFSR clocked at 16x the tracked pitch, held between clocks
//   Dust:     sparse random bipolar clicks, denser at higher rates
//   Metallic: NES "periodic" 93-step 1-bit LFSR clocked at 93x the tracked pitch -> a harsh, pitched buzz
class NoiseGen {
public:
    void prepare(double sampleRate, std::uint32_t seed) noexcept {
        sampleRate_ = sampleRate;
        seed_ = seed != 0 ? seed : 0x1234567u;
        reset();
    }

    // Note start: back to the seeded state.
    void reset() noexcept {
        rng_ = seed_;
        b0_ = b1_ = b2_ = b3_ = b4_ = b5_ = b6_ = 0.0f;
        brown_ = 0.0f;
        prevWhite_ = 0.0f;
        // The LFSRs start from a state derived from the seed (never 0, which would lock them up), so every voice
        // plays another stretch of the same sequence; a note still always starts from the same state.
        const std::uint32_t mixed = seed_ * 2654435761u;
        lfsr_ = (mixed >> 9) & 0x7FFFFFu;
        if (lfsr_ == 0u)
            lfsr_ = 0x7FFFF8u;
        shortLfsr_ = (mixed >> 17) & 0x7FFFu;
        if (shortLfsr_ == 0u)
            shortLfsr_ = 0x7FFFu;
        clockPhase_ = 0.0;
        ratePhase_ = 0.0;
        prevPoint_ = nextPoint_ = 0.0f;
        held_ = lfsrOutput();
        lp_ = 0.0f;
    }

    // Reference note for the rate (C4): rateSemis passed to render() are relative to it.
    static constexpr double kRefNote = 60.0;
    // White-ish types reach full bandwidth this many semitones above kRefNote (C7) at full key tracking.
    static constexpr double kFullRateSemis = 36.0;
    // Without key tracking the rate sits this many semitones below that cap, so Octave / Semi move it both ways
    // (a rate above the sample rate is just white noise again, so a default at the cap would make "up" do nothing).
    // It fades out with key tracking, so key track 1 is unchanged.
    static constexpr double kFixedHeadroomSemis = 24.0;

    // semis = played pitch relative to kRefNote. keyTrack scales how much it counts; settings.rateSemis shifts everything on top.
    // Writes n samples to out (overwrites).
    void render(const NoiseSettings& s, double semis, float* out, int n) noexcept {
        // Tone: a one-pole, coefficient computed once per call
        const float t = std::clamp(s.tone, -1.0f, 1.0f);
        const bool dark = t < -1.0e-3f, bright = t > 1.0e-3f;
        float a = 0.0f;
        if (dark)
            a = onePole(20000.0 * std::pow(150.0 / 20000.0, static_cast<double>(-t))); // 20 kHz -> 150 Hz
        if (bright)
            a = onePole(20.0 * std::pow(6000.0 / 20.0, static_cast<double>(t)));       // 20 Hz -> 6 kHz

        const double k = std::clamp(static_cast<double>(s.keyTrack), 0.0, 1.0);
        const double tracked = semis * k + s.rateSemis;
        const double clockInc = 16.0 * 440.0 * std::exp2((tracked + kRefNote - 69.0) / 12.0) / sampleRate_;      // arcade
        const double metalInc = 93.0 * 440.0 * std::exp2((tracked + kRefNote - 69.0) / 12.0) / sampleRate_;      // metallic
        const double rateInc = std::min(1.0, std::exp2(((semis - kFullRateSemis) * k + s.rateSemis - kFixedHeadroomSemis * (1.0 - k)) / 12.0)); // the rest

        for (int i = 0; i < n; ++i) {
            float x;
            switch (s.type) {
            case NoiseType::Arcade: x = arcade(clockInc); break;
            case NoiseType::Metallic: x = metallic(metalInc); break;
            case NoiseType::Dust: x = dust(rateInc); break;
            default: x = rated(rateInc, s.type); break;
            }
            if (dark || bright) {
                lp_ += a * (x - lp_);
                x = dark ? lp_ : x - lp_;
            } else {
                lp_ = x; // keep the filter tracking so turning tone on is seamless
            }
            out[i] = x;
        }
    }

private:
    float onePole(double fc) const noexcept {
        fc = std::min(fc, 0.45 * sampleRate_);
        return static_cast<float>(1.0 - std::exp(-2.0 * 3.14159265358979 * fc / sampleRate_));
    }

    float white() noexcept { // xorshift32 -> -1..1
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return static_cast<float>(static_cast<std::int32_t>(rng_)) * (1.0f / 2147483648.0f);
    }

    float pink() noexcept { // Paul Kellet's filter
        const float w = white();
        b0_ = 0.99886f * b0_ + w * 0.0555179f;
        b1_ = 0.99332f * b1_ + w * 0.0750759f;
        b2_ = 0.96900f * b2_ + w * 0.1538520f;
        b3_ = 0.86650f * b3_ + w * 0.3104856f;
        b4_ = 0.55000f * b4_ + w * 0.5329522f;
        b5_ = -0.7616f * b5_ - w * 0.0168980f;
        const float out = b0_ + b1_ + b2_ + b3_ + b4_ + b5_ + b6_ + w * 0.5362f;
        b6_ = w * 0.115926f;
        return out * 0.2f; // roughly white's loudness
    }

    float brown() noexcept { // leaky integrated white, -6 dB/oct
        brown_ = (brown_ + 0.02f * white()) * (1.0f / 1.02f);
        return brown_ * 3.5f;
    }

    float blue() noexcept { // differentiated white, +3 dB/oct
        const float w = white();
        const float out = (w - prevWhite_) * 0.5f;
        prevWhite_ = w;
        return out;
    }

    float point(NoiseType type) noexcept {
        switch (type) {
        case NoiseType::Pink: return pink();
        case NoiseType::Brown: return brown();
        case NoiseType::Blue: return blue();
        default: return white();
        }
    }

    // A reduced rate: new points every 1/rateInc samples, straight lines between them
    float rated(double rateInc, NoiseType type) noexcept {
        ratePhase_ += rateInc;
        while (ratePhase_ >= 1.0) {
            ratePhase_ -= 1.0;
            prevPoint_ = nextPoint_;
            nextPoint_ = point(type);
        }
        return prevPoint_ + static_cast<float>(ratePhase_) * (nextPoint_ - prevPoint_);
    }

    // Sparse clicks: per sample probability proportional to the rate (5 % of the samples at full rate)
    float dust(double rateInc) noexcept {
        const float u = 0.5f * (white() + 1.0f); // 0..1
        if (static_cast<double>(u) < rateInc * 0.05)
            return white();
        return 0.0f;
    }

    // SID noise: 23-bit LFSR (taps 22, 17), 16x the oscillator frequency. The 8-bit output is taken from bits
    // 22, 20, 16, 13, 11, 7, 4, 2 and held between clocks.
    float arcade(double clockInc) noexcept {
        clockPhase_ += clockInc;
        while (clockPhase_ >= 1.0) {
            clockPhase_ -= 1.0;
            const std::uint32_t fb = ((lfsr_ >> 22) ^ (lfsr_ >> 17)) & 1u;
            lfsr_ = ((lfsr_ << 1) | fb) & 0x7FFFFFu;
            held_ = lfsrOutput();
        }
        return held_;
    }

    // NES periodic noise: 15-bit LFSR with taps 0 and 6 (a 93-step cycle), 1-bit output
    float metallic(double clockInc) noexcept {
        clockPhase_ += clockInc;
        while (clockPhase_ >= 1.0) {
            clockPhase_ -= 1.0;
            const std::uint32_t fb = (shortLfsr_ ^ (shortLfsr_ >> 6)) & 1u;
            shortLfsr_ = (shortLfsr_ >> 1) | (fb << 14);
            held_ = (shortLfsr_ & 1u) != 0u ? -0.5f : 0.5f;
        }
        return held_;
    }

    float lfsrOutput() const noexcept {
        const std::uint32_t v = (((lfsr_ >> 22) & 1u) << 7) | (((lfsr_ >> 20) & 1u) << 6) | (((lfsr_ >> 16) & 1u) << 5)
                              | (((lfsr_ >> 13) & 1u) << 4) | (((lfsr_ >> 11) & 1u) << 3) | (((lfsr_ >> 7) & 1u) << 2)
                              | (((lfsr_ >> 4) & 1u) << 1) | ((lfsr_ >> 2) & 1u);
        return (static_cast<float>(v) - 127.5f) * (1.0f / 127.5f) * 0.7f; // bipolar, trimmed toward white's level
    }

    double sampleRate_ = 48000.0;
    std::uint32_t seed_ = 0x1234567u, rng_ = 0x1234567u;
    float b0_ = 0, b1_ = 0, b2_ = 0, b3_ = 0, b4_ = 0, b5_ = 0, b6_ = 0;
    float brown_ = 0.0f, prevWhite_ = 0.0f;
    std::uint32_t lfsr_ = 0x7FFFF8u, shortLfsr_ = 0x7FFFu;
    double clockPhase_ = 0.0, ratePhase_ = 0.0;
    float prevPoint_ = 0.0f, nextPoint_ = 0.0f, held_ = 0.0f;
    float lp_ = 0.0f;
};

} // namespace moder
