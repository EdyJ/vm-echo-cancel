#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace live {

// Durations of callback calls in 1 us bins up to 8 ms, against the block's duration.
class Timing {
 public:
  void add(double us, double budget_us) {
    ++calls_;
    sum_ += us;
    min_ = std::min(min_, us);
    max_ = std::max(max_, us);
    if (us > 0.5 * budget_us) ++over_half_;
    if (us > budget_us) ++over_budget_;
    const size_t bin = us < 0.0 ? 0 : std::min(static_cast<size_t>(us), kBins);
    ++bins_[bin];
  }

  uint64_t calls() const { return calls_; }
  uint64_t over_half() const { return over_half_; }
  uint64_t over_budget() const { return over_budget_; }
  double mean() const { return calls_ ? sum_ / calls_ : 0.0; }
  double max() const { return max_; }

  // Upper edge of the bin holding the q quantile; the maximum when it is in the overflow bin.
  double quantile(double q) const {
    const double target = q * static_cast<double>(calls_);
    uint64_t seen = 0;
    for (size_t b = 0; b < kBins; ++b) {
      seen += bins_[b];
      if (static_cast<double>(seen) >= target) return static_cast<double>(b + 1);
    }
    return max_;
  }

  // "min/mean/max/p99.9 us, >half n, >budget n"
  std::string text() const {
    if (calls_ == 0) return "no calls";
    char text[160];
    std::snprintf(text, sizeof text, "%.0f/%.0f/%.0f/%.0f us, >50%% %llu, >100%% %llu", min_,
                  sum_ / calls_, max_, quantile(0.999),
                  static_cast<unsigned long long>(over_half_),
                  static_cast<unsigned long long>(over_budget_));
    return text;
  }

  void reset() { *this = Timing(); }

 private:
  static constexpr size_t kBins = 8000;
  uint64_t calls_ = 0, over_half_ = 0, over_budget_ = 0;
  double sum_ = 0.0, min_ = 1e300, max_ = 0.0;
  std::array<uint32_t, kBins + 1> bins_{};
};

}  // namespace live
