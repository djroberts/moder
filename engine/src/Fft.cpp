#include "moder/Fft.h"

#include <bit>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace moder {

Fft::Fft(int size) : n_(size) {
    if (size < 2 || !std::has_single_bit(static_cast<unsigned>(size)))
        throw std::invalid_argument("Fft size must be a power of two >= 2");

    const int bits = std::countr_zero(static_cast<unsigned>(size));
    bitReverse_.resize(static_cast<size_t>(size));
    for (int i = 0; i < size; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if ((i >> b) & 1)
                r |= 1 << (bits - 1 - b);
        bitReverse_[static_cast<size_t>(i)] = r;
    }

    twiddles_.resize(static_cast<size_t>(size / 2));
    for (int k = 0; k < size / 2; ++k)
        twiddles_[static_cast<size_t>(k)] = std::polar(1.0, -2.0 * std::numbers::pi * k / size);
}

void Fft::transform(std::complex<double>* data, bool inverse) const {
    for (int i = 0; i < n_; ++i) {
        const int j = bitReverse_[static_cast<size_t>(i)];
        if (i < j)
            std::swap(data[i], data[j]);
    }

    for (int len = 2; len <= n_; len <<= 1) {
        const int half = len / 2;
        const int step = n_ / len;
        for (int start = 0; start < n_; start += len) {
            for (int k = 0; k < half; ++k) {
                auto w = twiddles_[static_cast<size_t>(k * step)];
                if (inverse)
                    w = std::conj(w);
                const auto u = data[start + k];
                const auto v = data[start + k + half] * w;
                data[start + k] = u + v;
                data[start + k + half] = u - v;
            }
        }
    }
}

} // namespace moder
