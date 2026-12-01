#pragma once

#include <deque>
#include <optional>
#include <utility>

namespace live {

class DelayTracker;

// The stream delay and filter reach learned for one mic and speaker device pair, with the
// first-run progress, so that learning carries over between runs.
struct DelayState {
  enum class Stage {
    FirstRun,  // no delay learned yet: waiting for the fast guess
    Settling,  // running on the fast guess until the band is known
    Learned,
  };
  Stage stage = Stage::FirstRun;
  int stream_delay_ms = 44;
  // Far end of AEC3's window, in ms of echo delay: the filter length keeps it where it is when the
  // stream delay moves.
  int far_end_ms = 128;
  // Progress in the current stage: audio seconds and accepted tracker windows.
  double stage_seconds = 0.0;
  int stage_windows = 0;
  // Lowest settled level since the first run started.
  std::optional<double> lowest_ms;
};

const char* stage_name(DelayState::Stage stage);

constexpr int kMaxFilterBlocks = 40;

// The filter length, in 4 ms blocks, whose window from `delay_ms` reaches `far_end_ms`: rounded up,
// from 1 to kMaxFilterBlocks. The auto delay and a fixed one both size the filter this way.
int reach_blocks(int far_end_ms, int delay_ms);

// A device pair's state before anything is learned, and a fixed delay's window end:
// recommended_aec_settings()' stream delay and the far end of its filter (44 ms, 128 ms).
DelayState seed_delay_state();

// Learns the stream delay from the tracker's level, in whole 4 ms blocks; the filter length
// follows so that the window's far end stays at the state's far_end_ms.
//
// First run: after fast_windows accepted windows, the delay goes fast_span_ms below the lowest
// level, with fast_blocks: the window reaches as far past that level as default_blocks reach past
// the stream delay. If the level was near the top of the sawtooth, the down-rule follows the drift.
// After settle_seconds of audio and settle_windows accepted windows on that guess, the delay goes
// one block below the lowest level, with default_blocks; that sets the far end, never nearer than
// min_far_end_ms. A learned state given with a nearer far end is moved out to min_far_end_ms.
//
// Then:
// - Down one block when the level comes within margin_ms of the stream delay (also while
//   settling).
// - Up one block when the lowest level over the last up_window_seconds of audio, all since the
//   previous change, sits up_margin_ms or more above the stream delay and the window holds a
//   confirmed positive jump.
//
// Unconfirmed jumps never reach the tracker's level. Negative jumps count: they are drift seen
// after a stretch without accepted windows.
class AutoDelay {
 public:
  struct Options {
    double margin_ms = 1.0;
    int step_ms = 4;
    double up_margin_ms = 12.0;
    double up_window_seconds = 3600.0;
    int fast_windows = 10;
    double fast_span_ms = 12.0;
    int fast_blocks = 24;
    double settle_seconds = 3600.0;
    int settle_windows = 100;
    double settle_margin_ms = 4.0;
    int default_blocks = 21;
    int min_far_end_ms = 128;  // the seed's far end
  };

  enum class Reason { FastGuess, Settled, Down, Up };

  struct Change {
    Reason reason;
    int from_ms, to_ms;
    int from_blocks, to_blocks;
    double level_ms;  // the level, or the lowest level, that decided it
  };

  explicit AutoDelay(const DelayState& state) : AutoDelay(state, Options()) {}
  AutoDelay(const DelayState& state, const Options& options);

  // One analysed tracker window of `seconds` of audio. `level` is the tracker's settled level
  // after it, for an accepted window; `positive_jump` whether the window confirmed an upward jump.
  std::optional<Change> add_window(double seconds, bool accepted, std::optional<double> level,
                                   bool positive_jump);

  // After each DelayTracker::add(): passes on the window the tracker analysed, if any.
  std::optional<Change> observe(const DelayTracker& tracker);
  // Starts following another tracker, or the same one after it was replaced.
  void follow(const DelayTracker& tracker);

  const DelayState& state() const { return state_; }
  int stream_delay_ms() const { return state_.stream_delay_ms; }
  int filter_blocks() const { return blocks_for(state_.stream_delay_ms); }
  const Options& options() const { return options_; }

 private:
  int blocks_for(int delay_ms) const;
  int whole_blocks_below(double ms) const;
  Change move_to(Reason reason, int delay_ms, int far_end_ms, double level_ms);
  void restart_up_window();

  const Options options_;
  DelayState state_;

  double seconds_ = 0.0;           // audio seen in this run
  double up_window_start_ = 0.0;   // audio time of the last change, or of the start
  std::deque<std::pair<double, double>> levels_;  // (time, level), increasing levels: window min
  std::deque<double> jumps_;                       // times of positive jumps

  int seen_windows_ = 0;
  int seen_accepted_ = 0;
  size_t seen_jumps_ = 0;
};

const char* reason_name(AutoDelay::Reason reason);

}  // namespace live
