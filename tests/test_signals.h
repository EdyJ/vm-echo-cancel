#pragma once

// Synthetic test signals at 48 kHz shared by the AEC tests.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace test_signals {

constexpr int kSampleRate = 48000;
constexpr double kPi = 3.14159265358979323846;

inline double db_to_gain(double db) { return std::pow(10.0, db / 20.0); }

inline double ratio_db(double numerator, double denominator) {
  return 10.0 * std::log10(numerator / denominator);
}

class Xorshift32 {
 public:
  explicit Xorshift32(uint32_t seed) : state_(seed) {}
  // Uniform in [-1, 1).
  double next() {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_ / 2147483648.0 - 1.0;
  }

 private:
  uint32_t state_;
};

// RBJ cookbook biquad, Butterworth Q.
class Biquad {
 public:
  static Biquad highpass(double cutoff_hz) { return Biquad(cutoff_hz, true); }
  static Biquad lowpass(double cutoff_hz) { return Biquad(cutoff_hz, false); }

  double process(double x) {
    const double y = b0_ * x + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
    x2_ = x1_;
    x1_ = x;
    y2_ = y1_;
    y1_ = y;
    return y;
  }

 private:
  Biquad(double cutoff_hz, bool highpass) {
    const double w0 = 2.0 * kPi * cutoff_hz / kSampleRate;
    const double alpha = std::sin(w0) / (2.0 * std::sqrt(0.5));
    const double cosw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    const double b1 = highpass ? -(1.0 + cosw) : 1.0 - cosw;
    const double b0 = highpass ? (1.0 + cosw) / 2.0 : (1.0 - cosw) / 2.0;
    b0_ = b0 / a0;
    b1_ = b1 / a0;
    b2_ = b0 / a0;
    a1_ = -2.0 * cosw / a0;
    a2_ = (1.0 - alpha) / a0;
  }

  double b0_, b1_, b2_, a1_, a2_;
  double x1_ = 0, x2_ = 0, y1_ = 0, y2_ = 0;
};

// White noise band-limited to 200-4000 Hz with a syllable-rate envelope, scaled to `rms_dbfs`.
inline std::vector<float> speech_like(size_t samples, uint32_t seed, double syllable_hz,
                                      double rms_dbfs) {
  Xorshift32 rng(seed);
  Biquad hp1 = Biquad::highpass(200.0), hp2 = Biquad::highpass(200.0);
  Biquad lp1 = Biquad::lowpass(4000.0), lp2 = Biquad::lowpass(4000.0);
  std::vector<double> signal(samples);
  double energy = 0.0;
  for (size_t n = 0; n < samples; ++n) {
    const double band = lp2.process(lp1.process(hp2.process(hp1.process(rng.next()))));
    const double s = std::sin(kPi * syllable_hz * n / kSampleRate);
    signal[n] = band * (0.1 + 0.9 * s * s);
    energy += signal[n] * signal[n];
  }
  const double scale = db_to_gain(rms_dbfs) / std::sqrt(energy / samples);
  std::vector<float> out(samples);
  for (size_t n = 0; n < samples; ++n) out[n] = static_cast<float>(signal[n] * scale);
  return out;
}

}  // namespace test_signals
