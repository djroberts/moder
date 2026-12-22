#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace moder {

// Linear-phase halfband lowpass + decimate-by-2 (Kaiser windowed). Output k = (h * x)[2k], so the
// delay is (taps - 1) / 2 input samples. taps must be 4M + 3.
class HalfbandDecimator {
public:
    void design(int taps, double beta) {
        taps_ = taps;
        const int c = (taps - 1) / 2;
        h_.assign(static_cast<size_t>(taps), 0.0f);
        std::vector<double> d(static_cast<size_t>(taps), 0.0);
        double sum = 0.0;
        for (int n = 0; n < taps; ++n) {
            const int m = n - c;
            if (m != 0 && m % 2 == 0)
                continue; // halfband: every other tap is exactly zero
            const double sinc = m == 0 ? 0.5 : std::sin(std::numbers::pi * m / 2.0) / (std::numbers::pi * m);
            const double r = static_cast<double>(m) / c;
            d[static_cast<size_t>(n)] = sinc * besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / besselI0(beta);
            sum += d[static_cast<size_t>(n)];
        }
        for (int n = 0; n < taps; ++n)
            h_[static_cast<size_t>(n)] = static_cast<float>(d[static_cast<size_t>(n)] / sum); // unity at DC
        hist_.assign(static_cast<size_t>(taps - 1), 0.0f);
    }

    int taps() const noexcept { return taps_; }
    double delaySamples() const noexcept { return (taps_ - 1) * 0.5; }
    void reset() noexcept { std::fill(hist_.begin(), hist_.end(), 0.0f); }

    // 2 * nOut input samples -> nOut output samples. `work` holds at least taps() - 1 + 2 * nOut floats.
    void process(const float* in, float* out, int nOut, float* work) noexcept {
        const int c = (taps_ - 1) / 2;
        const int nIn = 2 * nOut;
        std::copy(hist_.begin(), hist_.end(), work);
        std::copy_n(in, nIn, work + (taps_ - 1));
        const float* w = work + (taps_ - 1); // w[i] = input sample i, w[-j] = j samples back
        for (int k = 0; k < nOut; ++k) {
            const float* x = w + 2 * k;
            float acc = h_[static_cast<size_t>(c)] * x[-c];
            for (int m = 1; m <= c; m += 2) // symmetric taps at c -/+ m (only odd offsets are non-zero)
                acc += h_[static_cast<size_t>(c - m)] * (x[-(c - m)] + x[-(c + m)]);
            out[k] = acc;
        }
        std::copy(work + nIn, work + nIn + (taps_ - 1), hist_.begin());
    }

private:
    static double besselI0(double x) noexcept {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    int taps_ = 3;
    std::vector<float> h_, hist_;
};

constexpr int kMaxOversample = 16;

// Work buffers shared by every decimator of one oscillator (they run one after the other).
struct DecimatorScratch {
    std::vector<float> work, a, b;
    void prepare(int maxOut) {
        const auto n = static_cast<size_t>(std::max(1, maxOut));
        work.assign(n * kMaxOversample + 128, 0.0f);
        a.assign(n * kMaxOversample / 2 + 8, 0.0f);
        b.assign(n * kMaxOversample / 2 + 8, 0.0f);
    }
};

// Oversample factor (2, 4, 8 or 16) -> 1x: a cascade of halfband stages. The last stage (2x -> 1x)
// is the sharp one; earlier stages run at higher rates and can be short. All four stages are
// designed up front, so changing the factor never allocates.
class Decimator {
public:
    Decimator() {
        for (size_t i = 0; i + 1 < stages_.size(); ++i)
            stages_[i].design(27, 9.0);
        stages_.back().design(75, 9.0);
    }

    void setFactor(int factor) noexcept {
        if (factor == factor_)
            return;
        factor_ = factor;
        levels_ = factor >= 16 ? 4 : factor >= 8 ? 3 : factor >= 4 ? 2 : 1;
        reset();
    }
    int factor() const noexcept { return factor_; }

    // Group delay in output (1x) samples at the current factor.
    double delay() const noexcept {
        double d = 0.0;
        for (int k = 0; k < levels_; ++k)
            d += stages_[first() + static_cast<size_t>(k)].delaySamples() / static_cast<double>(1 << (levels_ - k));
        return d;
    }

    void reset() noexcept {
        for (auto& s : stages_)
            s.reset();
    }

    // factor * nOut input samples -> nOut output samples.
    void process(const float* in, float* out, int nOut, DecimatorScratch& sc) noexcept {
        const float* cur = in;
        int count = nOut << levels_;
        for (int k = 0; k < levels_; ++k) {
            count /= 2;
            float* dst = k == levels_ - 1 ? out : (k % 2 == 0 ? sc.a.data() : sc.b.data());
            stages_[first() + static_cast<size_t>(k)].process(cur, dst, count, sc.work.data());
            cur = dst;
        }
    }

private:
    size_t first() const noexcept { return stages_.size() - static_cast<size_t>(levels_); }

    std::array<HalfbandDecimator, 4> stages_;
    int factor_ = 0;
    int levels_ = 1;
};

} // namespace moder
