#pragma once

#include <cstddef>
#include <optional>
#include <vector>

namespace live {

// Echo delay of the mic against the reference, both mono and aligned as AecProcessor receives
// them, from GCC-PHAT on consecutive windows. Windows with a quiet reference or no clear peak are
// rejected. The level is the median of the latest accepted windows at the current delay; a jump is
// a move of the level confirmed by consecutive windows that agree. Not real-time safe: runs on a
// worker thread.
class DelayTracker {
 public:
  struct Options {
    double window_seconds = 1.0;
    // Searched range. The mic and A1 correlate weakly at lag 0-1 without any acoustic coupling
    // (M1), which no echo path through two audio devices can produce.
    double min_delay_ms = 10.0;
    double max_delay_ms = 200.0;
    double min_ref_power = 1e-6;  // mean square of the reference over a window (-60 dBFS)
    double min_confidence = 6.0;  // GCC-PHAT peak over the correlation's spread
    int calibration_windows = 10;
    int level_windows = 5;
    double jump_ms = 3.0;     // a window this far from the level is a jump candidate
    int jump_windows = 3;     // consecutive candidates within jump_ms / 2 of each other
    // Suggested stream delay: the lowest level minus margin_ms, rounded down to a multiple of
    // step_ms. AEC3 applies the external delay in whole 4 ms blocks, rounding down; the margin
    // keeps one block between the window start and the shortest echo, since the delay band moves
    // between sessions.
    double margin_ms = 4.0;
    double step_ms = 4.0;
  };

  struct Jump {
    double time_seconds;  // tracker time of the first window at the new delay
    double from_ms;
    double to_ms;
  };

  explicit DelayTracker(int sample_rate) : DelayTracker(sample_rate, Options()) {}
  DelayTracker(int sample_rate, const Options& options);

  // Appends samples; analyses each window as it fills.
  void add(const float* mic, const float* ref, size_t count);
  // Drops the partial window, after a gap in the samples.
  void restart();

  double seconds() const { return static_cast<double>(samples_) / sample_rate_; }
  double window_seconds() const { return options_.window_seconds; }
  int accepted_windows() const { return accepted_; }
  int rejected_windows() const { return rejected_; }
  // Latest accepted window.
  std::optional<double> last_ms() const { return last_ms_; }
  std::optional<double> level_ms() const;
  // The level once level_windows accepted windows at the current delay agree, as min_level_ms()
  // and max_level_ms() count it.
  std::optional<double> settled_level_ms() const;
  // The level once calibration_windows windows have been accepted; fixed from then on.
  std::optional<double> calibrated_ms() const { return calibrated_ms_; }
  // Range of the level since the start, counted once level_windows windows agree.
  std::optional<double> min_level_ms() const { return min_level_ms_; }
  std::optional<double> max_level_ms() const { return max_level_ms_; }
  // As AecSettings::stream_delay_ms, from the lowest level (see Options); available once
  // calibrated.
  std::optional<int> suggested_stream_delay_ms() const;
  const std::vector<Jump>& jumps() const { return jumps_; }

 private:
  struct Candidate {
    double time_seconds;
    double delay_ms;
  };

  void analyse(double window_start_seconds);
  void accept(double delay_ms, double time_seconds);
  static double median(std::vector<double> values);

  const int sample_rate_;
  const Options options_;
  const size_t window_;
  std::vector<float> mic_, ref_;
  size_t samples_ = 0;

  int accepted_ = 0;
  int rejected_ = 0;
  std::optional<double> last_ms_;
  std::vector<double> history_;     // accepted windows at the current level, newest last
  std::vector<Candidate> candidates_;  // consecutive windows away from the level, oldest first
  std::optional<double> calibrated_ms_;
  std::optional<double> min_level_ms_, max_level_ms_;
  std::vector<Jump> jumps_;
};

}  // namespace live
