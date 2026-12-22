#pragma once

#include <complex>
#include <vector>

namespace moder {

// In-place iterative radix-2 complex FFT (double precision).
// Used offline (table building, analysis) — never per sample on the audio thread.
class Fft {
public:
    explicit Fft(int size); // size must be a power of two >= 2

    int size() const noexcept { return n_; }

    // X[k] = sum_n x[n] * e^{-j2πkn/N}
    void forward(std::complex<double>* data) const { transform(data, false); }

    // x[n] = sum_k X[k] * e^{+j2πkn/N}   (unnormalised: forward then inverse scales by N)
    void inverse(std::complex<double>* data) const { transform(data, true); }

private:
    void transform(std::complex<double>* data, bool inverse) const;

    int n_;
    std::vector<int> bitReverse_;
    std::vector<std::complex<double>> twiddles_; // e^{-j2πk/N}, k < N/2
};

} // namespace moder
