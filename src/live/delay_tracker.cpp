#include "delay_tracker.h"

#include "dsp.h"

#include <algorithm>
#include <cmath>

namespace live {

DelayTracker::DelayTracker(int sample_rate, const Options& options)
    : sample_rate_(sample_rate),
      options_(options),
      window_(static_cast<size_t>(options.window_seconds * sample_rate)) {
  mic_.reserve(window_);
  ref_.reserve(window_);
}

void DelayTracker::add(const float* mic, const float* ref, size_t count) {
  for (size_t i = 0; i < count;) {
    const size_t n = std::min(count - i, window_ - mic_.size());
    mic_.insert(mic_.end(), mic + i, mic + i + n);
    ref_.insert(ref_.end(), ref + i, ref + i + n);
    i += n;
    samples_ += n;
    if (mic_.size() == window_) {
      analyse(seconds() - options_.window_seconds);
      mic_.clear();
      ref_.clear();
    }
  }
}

void DelayTracker::restart() {
  mic_.clear();
  ref_.clear();
}

void DelayTracker::analyse(double window_start_seconds) {
  if (vmec::energy(ref_.data(), window_) / window_ < options_.min_ref_power) {
    ++rejected_;
    return;
  }
  const int min_lag = static_cast<int>(options_.min_delay_ms * sample_rate_ / 1000.0);
  const int max_lag = static_cast<int>(options_.max_delay_ms * sample_rate_ / 1000.0);
  double confidence = 0.0;
  const int lag =
      vmec::gcc_phat_delay(mic_.data(), ref_.data(), window_, min_lag, max_lag, confidence);
  if (confidence < options_.min_confidence) {
    ++rejected_;
    return;
  }
  ++accepted_;
  accept(lag * 1000.0 / sample_rate_, window_start_seconds);
}

void DelayTracker::accept(double delay_ms, double time_seconds) {
  last_ms_ = delay_ms;
  const size_t full = static_cast<size_t>(options_.level_windows);
  if (history_.size() >= full && std::fabs(delay_ms - median(history_)) > options_.jump_ms) {
    candidates_.push_back({time_seconds, delay_ms});
    if (candidates_.size() == static_cast<size_t>(options_.jump_windows)) {
      std::vector<double> delays;
      for (const Candidate& c : candidates_) delays.push_back(c.delay_ms);
      const double to = median(delays);
      const bool agree = std::all_of(delays.begin(), delays.end(), [&](double d) {
        return std::fabs(d - to) <= options_.jump_ms / 2;
      });
      if (agree) {
        jumps_.push_back({candidates_.front().time_seconds, median(history_), to});
        history_ = delays;
        candidates_.clear();
      } else {
        // The oldest candidate is an outlier or belongs to no run of its own.
        candidates_.erase(candidates_.begin());
      }
    }
  } else {
    candidates_.clear();
    history_.push_back(delay_ms);
    if (history_.size() > full) history_.erase(history_.begin());
  }

  if (history_.size() >= full) {
    const double level = median(history_);
    min_level_ms_ = min_level_ms_ ? std::min(*min_level_ms_, level) : level;
    max_level_ms_ = max_level_ms_ ? std::max(*max_level_ms_, level) : level;
    if (!calibrated_ms_ && accepted_ >= options_.calibration_windows) calibrated_ms_ = level;
  }
}

std::optional<double> DelayTracker::level_ms() const {
  if (history_.empty()) return std::nullopt;
  return median(history_);
}

std::optional<double> DelayTracker::settled_level_ms() const {
  if (history_.size() < static_cast<size_t>(options_.level_windows)) return std::nullopt;
  return median(history_);
}

std::optional<int> DelayTracker::suggested_stream_delay_ms() const {
  if (!calibrated_ms_ || !min_level_ms_) return std::nullopt;
  const double step = options_.step_ms;
  return static_cast<int>(std::floor((*min_level_ms_ - options_.margin_ms) / step) * step);
}

double DelayTracker::median(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  const size_t n = values.size();
  return n % 2 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

}  // namespace live
