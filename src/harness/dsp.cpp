#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace harness {
namespace {

constexpr double kPi = 3.14159265358979323846;

// Zeroth-order modified Bessel function of the first kind.
double bessel_i0(double x) {
  double sum = 1.0, term = 1.0;
  for (int k = 1; k < 50; ++k) {
    term *= (x / (2.0 * k)) * (x / (2.0 * k));
    sum += term;
    if (term < 1e-12 * sum) break;
  }
  return sum;
}

}  // namespace

void fft(std::vector<Complex>& a, bool inverse) {
  const size_t n = a.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(a[i], a[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const double angle = 2.0 * kPi / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
    const Complex step(std::cos(angle), std::sin(angle));
    for (size_t i = 0; i < n; i += len) {
      Complex w(1.0, 0.0);
      for (size_t k = 0; k < len / 2; ++k) {
        const Complex u = a[i + k];
        const Complex v = a[i + k + len / 2] * w;
        a[i + k] = u + v;
        a[i + k + len / 2] = u - v;
        w *= step;
      }
    }
  }
  if (inverse)
    for (auto& x : a) x /= static_cast<double>(n);
}

std::vector<double> power_spectrum(const float* x, size_t count, size_t n,
                                   const std::vector<double>& window) {
  std::vector<Complex> buf(n);
  for (size_t i = 0; i < std::min(count, n); ++i)
    buf[i] = window.empty() ? x[i] : x[i] * window[i];
  fft(buf);
  std::vector<double> power(n / 2 + 1);
  for (size_t k = 0; k <= n / 2; ++k) power[k] = std::norm(buf[k]);
  return power;
}

std::vector<double> hann(size_t length) {
  // Hann without its zero end points, as in STOI's reference implementation.
  std::vector<double> w(length);
  for (size_t i = 0; i < length; ++i)
    w[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * (i + 1) / (length + 1));
  return w;
}

std::vector<float> highpass(const std::vector<float>& x, double cutoff_hz, int sample_rate) {
  std::vector<float> y(x.begin(), x.end());
  // Two RBJ biquads with the Q values of a 4th-order Butterworth.
  for (double q : {0.54119610, 1.30656296}) {
    const double w0 = 2.0 * kPi * cutoff_hz / sample_rate;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double cosw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    const double b0 = (1.0 + cosw) / 2.0 / a0, b1 = -(1.0 + cosw) / a0, b2 = b0;
    const double a1 = -2.0 * cosw / a0, a2 = (1.0 - alpha) / a0;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (auto& v : y) {
      const double in = v;
      const double out = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
      x2 = x1;
      x1 = in;
      y2 = y1;
      y1 = out;
      v = static_cast<float>(out);
    }
  }
  return y;
}

std::vector<float> resample(const std::vector<float>& x, int up, int down) {
  const int g = std::gcd(up, down);
  up /= g;
  down /= g;
  // Low-pass at the lower Nyquist frequency, in units of the upsampled rate.
  const double cutoff = 0.5 / std::max(up, down);
  const int half_zeros = 16;
  const int half_length = static_cast<int>(std::ceil(half_zeros / (2.0 * cutoff)));
  const double beta = 8.0;
  std::vector<double> h(2 * half_length + 1);
  for (int i = -half_length; i <= half_length; ++i) {
    const double t = 2.0 * cutoff * i;
    const double sinc = i == 0 ? 1.0 : std::sin(kPi * t) / (kPi * t);
    const double r = static_cast<double>(i) / half_length;
    const double window = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel_i0(beta);
    h[i + half_length] = 2.0 * cutoff * sinc * window * up;
  }

  const size_t out_size = (x.size() * up + down - 1) / down;
  std::vector<float> y(out_size);
  for (size_t m = 0; m < out_size; ++m) {
    // Output m sits at upsampled position m * down; input n sits at n * up.
    const long long center = static_cast<long long>(m) * down;
    const long long n_first = (center - half_length + up - 1) / up;
    const long long n_last = (center + half_length) / up;
    double acc = 0.0;
    for (long long n = std::max(0LL, n_first);
         n <= n_last && n < static_cast<long long>(x.size()); ++n)
      acc += x[static_cast<size_t>(n)] * h[static_cast<size_t>(n * up - center + half_length)];
    y[m] = static_cast<float>(acc);
  }
  return y;
}

int gcc_phat_delay(const float* mic, const float* ref, size_t count, int min_lag, int max_lag,
                   double& confidence) {
  size_t n = 1;
  while (n < 2 * count) n <<= 1;
  std::vector<Complex> m(n), r(n);
  for (size_t i = 0; i < count; ++i) {
    m[i] = mic[i];
    r[i] = ref[i];
  }
  fft(m);
  fft(r);
  for (size_t k = 0; k < n; ++k) {
    const Complex c = m[k] * std::conj(r[k]);
    const double magnitude = std::abs(c);
    m[k] = magnitude > 1e-20 ? c / magnitude : Complex();
  }
  fft(m, true);
  int best = min_lag;
  double best_value = -1e300, sum = 0.0, sum_sq = 0.0;
  for (int lag = min_lag; lag <= max_lag; ++lag) {
    const double v = m[(static_cast<size_t>(lag) + n) % n].real();
    sum += v;
    sum_sq += v * v;
    if (v > best_value) {
      best_value = v;
      best = lag;
    }
  }
  const double count_lags = max_lag - min_lag + 1;
  const double mean = sum / count_lags;
  const double sd = std::sqrt(std::max(1e-30, sum_sq / count_lags - mean * mean));
  confidence = (best_value - mean) / sd;
  return best;
}

double energy(const float* x, size_t count) {
  double e = 0.0;
  for (size_t i = 0; i < count; ++i) e += double(x[i]) * x[i];
  return e;
}

double to_db(double power) { return power > 1e-20 ? 10.0 * std::log10(power) : -200.0; }

}  // namespace harness
