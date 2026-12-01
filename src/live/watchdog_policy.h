#pragma once

#include <deque>

namespace live {

// When to re-arm LiveAec's watchdog unattended: rearm_seconds after a trip, unless that trip is
// the max_trips-th within window_seconds; then it stays latched until re-armed by hand.
class WatchdogPolicy {
 public:
  struct Options {
    double rearm_seconds = 60.0;
    int max_trips = 3;
    double window_seconds = 3600.0;
  };

  WatchdogPolicy() : WatchdogPolicy(Options()) {}
  explicit WatchdogPolicy(const Options& options) : options_(options) {}

  // A trip at `now`; returns whether it latched the watchdog.
  bool on_trip(double now) {
    trips_.push_back(now);
    while (now - trips_.front() >= options_.window_seconds) trips_.pop_front();
    rearm_pending_ = false;
    latched_ = static_cast<int>(trips_.size()) >= options_.max_trips;
    if (!latched_) {
      rearm_pending_ = true;
      rearm_at_ = now + options_.rearm_seconds;
    }
    return latched_;
  }

  // Whether to re-arm now; true once per trip that did not latch.
  bool poll(double now) {
    if (!rearm_pending_ || now < rearm_at_) return false;
    rearm_pending_ = false;
    return true;
  }

  // Re-armed by hand: clears the latch and the trips counted so far.
  void manual_rearm() {
    latched_ = rearm_pending_ = false;
    trips_.clear();
  }

  bool latched() const { return latched_; }

 private:
  const Options options_;
  std::deque<double> trips_;
  bool latched_ = false;
  bool rearm_pending_ = false;
  double rearm_at_ = 0.0;
};

}  // namespace live
