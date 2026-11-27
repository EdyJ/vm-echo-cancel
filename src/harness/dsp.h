#pragma once

#include <complex>
#include <cstddef>
#include <vector>

namespace harness {

using Complex = std::complex<double>;

// In-place radix-2 complex FFT; the size must be a power of two.
void fft(std::vector<Complex>& data, bool inverse = false);

// Power spectrum |X(k)|^2, k = 0..n/2, of `count` samples from `x` (zero-padded to n), each
// multiplied by `window` when it is not empty.
std::vector<double> power_spectrum(const float* x, size_t count, size_t n,
                                   const std::vector<double>& window);

std::vector<double> hann(size_t length);

// 4th-order Butterworth high-pass.
std::vector<float> highpass(const std::vector<float>& x, double cutoff_hz, int sample_rate);

// Rational resampling by up/down with a Kaiser-windowed sinc low-pass; output length is
// ceil(size * up / down).
std::vector<float> resample(const std::vector<float>& x, int up, int down);

// Delay of `mic` relative to `ref` in samples, by GCC-PHAT, searched in [min_lag, max_lag].
// `confidence` is the peak over the standard deviation of the searched correlation.
int gcc_phat_delay(const float* mic, const float* ref, size_t count, int min_lag, int max_lag,
                   double& confidence);

double energy(const float* x, size_t count);
double to_db(double power);  // 10 log10, floored at -200 dB

}  // namespace harness
