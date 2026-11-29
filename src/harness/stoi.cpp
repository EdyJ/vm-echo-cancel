#include "stoi.h"

#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace harness {
namespace {

using vmec::hann;
using vmec::power_spectrum;
using vmec::resample;

constexpr int kRate = 10000;
constexpr size_t kFrame = 256;
constexpr size_t kHop = kFrame / 2;
constexpr size_t kFft = 512;
constexpr int kBands = 15;
constexpr double kMinFreq = 150.0;
constexpr size_t kSegment = 30;
constexpr double kBetaDb = -15.0;
constexpr double kDynamicRangeDb = 40.0;
constexpr double kEps = std::numeric_limits<double>::epsilon();

// Drops the frames whose clean energy is more than kDynamicRangeDb below the loudest, from both
// signals, and overlap-adds the rest.
void remove_silent_frames(std::vector<float>& clean, std::vector<float>& processed) {
  const std::vector<double> w = hann(kFrame);
  std::vector<size_t> starts;
  std::vector<double> levels;
  for (size_t i = 0; i + kFrame < clean.size(); i += kHop) {
    double e = 0.0;
    for (size_t k = 0; k < kFrame; ++k) e += (w[k] * clean[i + k]) * (w[k] * clean[i + k]);
    starts.push_back(i);
    levels.push_back(20.0 * std::log10(std::sqrt(e) + kEps));
  }
  if (starts.empty()) {
    clean.clear();
    processed.clear();
    return;
  }
  const double loudest = *std::max_element(levels.begin(), levels.end());
  std::vector<size_t> kept;
  for (size_t f = 0; f < starts.size(); ++f)
    if (loudest - kDynamicRangeDb - levels[f] < 0) kept.push_back(starts[f]);

  const size_t length = (kept.size() - 1) * kHop + kFrame;
  std::vector<float> c(length, 0.0f), p(length, 0.0f);
  for (size_t f = 0; f < kept.size(); ++f)
    for (size_t k = 0; k < kFrame; ++k) {
      c[f * kHop + k] += static_cast<float>(w[k] * clean[kept[f] + k]);
      p[f * kHop + k] += static_cast<float>(w[k] * processed[kept[f] + k]);
    }
  clean.swap(c);
  processed.swap(p);
}

// One-third octave band envelopes, [band][frame].
std::vector<std::vector<double>> band_envelopes(const std::vector<float>& x) {
  static const std::vector<std::pair<size_t, size_t>> bands = [] {
    std::vector<std::pair<size_t, size_t>> b;
    const double bin_hz = static_cast<double>(kRate) / kFft;
    auto nearest_bin = [&](double hz) {
      return static_cast<size_t>(std::min<double>(kFft / 2, std::floor(hz / bin_hz + 0.5)));
    };
    for (int k = 0; k < kBands; ++k) {
      const double low = kMinFreq * std::pow(2.0, (2.0 * k - 1.0) / 6.0);
      const double high = kMinFreq * std::pow(2.0, (2.0 * k + 1.0) / 6.0);
      b.emplace_back(nearest_bin(low), nearest_bin(high));
    }
    return b;
  }();
  const std::vector<double> w = hann(kFrame);
  std::vector<std::vector<double>> env(kBands);
  for (size_t i = 0; i + kFrame < x.size(); i += kHop) {
    const std::vector<double> power = power_spectrum(x.data() + i, kFrame, kFft, w);
    for (int j = 0; j < kBands; ++j) {
      double e = 0.0;
      for (size_t k = bands[j].first; k < bands[j].second; ++k) e += power[k];
      env[j].push_back(std::sqrt(e));
    }
  }
  return env;
}

}  // namespace

double stoi(const std::vector<float>& clean, const std::vector<float>& processed, int sample_rate) {
  const size_t length = std::min(clean.size(), processed.size());
  std::vector<float> x(clean.begin(), clean.begin() + length);
  std::vector<float> y(processed.begin(), processed.begin() + length);
  if (sample_rate != kRate) {
    x = resample(x, kRate, sample_rate);
    y = resample(y, kRate, sample_rate);
  }
  remove_silent_frames(x, y);
  const std::vector<std::vector<double>> xe = band_envelopes(x);
  const std::vector<std::vector<double>> ye = band_envelopes(y);
  const size_t frames = xe[0].size();
  if (frames < kSegment) return std::numeric_limits<double>::quiet_NaN();

  const double clip = std::pow(10.0, -kBetaDb / 20.0);
  double sum = 0.0;
  size_t count = 0;
  std::vector<double> xs(kSegment), ys(kSegment);
  for (size_t m = kSegment; m <= frames; ++m) {
    for (int j = 0; j < kBands; ++j) {
      double xn = 0.0, yn = 0.0;
      for (size_t t = 0; t < kSegment; ++t) {
        xs[t] = xe[j][m - kSegment + t];
        ys[t] = ye[j][m - kSegment + t];
        xn += xs[t] * xs[t];
        yn += ys[t] * ys[t];
      }
      const double alpha = std::sqrt(xn) / (std::sqrt(yn) + kEps);
      double xm = 0.0, ym = 0.0;
      for (size_t t = 0; t < kSegment; ++t) {
        ys[t] = std::min(ys[t] * alpha, xs[t] * (1.0 + clip));
        xm += xs[t];
        ym += ys[t];
      }
      xm /= kSegment;
      ym /= kSegment;
      double xy = 0.0, xx = 0.0, yy = 0.0;
      for (size_t t = 0; t < kSegment; ++t) {
        const double a = xs[t] - xm, b = ys[t] - ym;
        xy += a * b;
        xx += a * a;
        yy += b * b;
      }
      sum += xy / ((std::sqrt(xx) + kEps) * (std::sqrt(yy) + kEps));
      ++count;
    }
  }
  return sum / count;
}

}  // namespace harness
