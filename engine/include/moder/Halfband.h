#pragma once

#include <array>
#include <cstddef>

namespace moder {

// 2x up/down sampler (from aptum): a 12th-order polyphase IIR halfband (two chains of six first-order
// allpasses, H(z) = (A(z^2) + z^-1 B(z^2)) / 2), run at the low rate in both directions.
// Flat to 0.48 of the base rate (-3 dB at Nyquist), about -105 dB from 0.52 up.
// Minimum-phase-ish: ~2 base-rate samples of group delay per direction at low frequencies.
class Halfband2x {
public:
    void reset() noexcept { *this = {}; }

    // One base-rate sample in, two high-rate samples out.
    void up(double x, double& out0, double& out1) noexcept {
        out0 = upA_.run(kCoeffA, x);
        out1 = upB_.run(kCoeffB, x);
    }

    // Two high-rate samples in, one base-rate sample out.
    double down(double in0, double in1) noexcept {
        const double out = 0.5 * (downA_.run(kCoeffA, in0) + downOldB_);
        downOldB_ = downB_.run(kCoeffB, in1);
        return out;
    }

private:
    static constexpr int kStages = 6;
    static constexpr std::array<double, kStages> kCoeffA{0.036681502163648017, 0.2746317593794541, 0.56109896978791948,
                                                         0.769741833862266,    0.8922608180038789, 0.962094548378084};
    static constexpr std::array<double, kStages> kCoeffB{0.13654762463195771, 0.42313861743656667, 0.6775400499741616,
                                                         0.839889624849638,   0.9315419599631839,  0.9878163707328971};

    struct Chain {
        std::array<double, kStages> x1{}, y1{};

        double run(const std::array<double, kStages>& c, double x) noexcept {
            for (std::size_t i = 0; i < static_cast<std::size_t>(kStages); ++i) {
                const double y = c[i] * (x - y1[i]) + x1[i]; // (a + z^-1) / (1 + a z^-1)
                x1[i] = x;
                y1[i] = y;
                x = y;
            }
            return x;
        }
    };

    Chain upA_, upB_, downA_, downB_;
    double downOldB_ = 0.0;
};

} // namespace moder
