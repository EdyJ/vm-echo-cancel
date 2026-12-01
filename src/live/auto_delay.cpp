#include "auto_delay.h"

#include "aec_processor.h"
#include "delay_tracker.h"

#include <algorithm>
#include <cmath>

namespace live {

const char* stage_name(DelayState::Stage stage) {
  switch (stage) {
    case DelayState::Stage::FirstRun: return "first-run";
    case DelayState::Stage::Settling: return "settling";
    case DelayState::Stage::Learned: return "learned";
  }
  return "unknown";
}

const char* reason_name(AutoDelay::Reason reason) {
  switch (reason) {
    case AutoDelay::Reason::FastGuess: return "fast guess";
    case AutoDelay::Reason::Settled: return "settled";
    case AutoDelay::Reason::Down: return "down";
    case AutoDelay::Reason::Up: return "up";
  }
  return "unknown";
}

AutoDelay::AutoDelay(const DelayState& state, const Options& options)
    : options_(options), state_(state) {
  if (state_.stage == DelayState::Stage::Learned)
    state_.far_end_ms = std::max(state_.far_end_ms, options_.min_far_end_ms);
}

int reach_blocks(int far_end_ms, int delay_ms) {
  constexpr int kBlockMs = 4;  // AEC3's block
  const int reach = far_end_ms - delay_ms;
  const int blocks = reach > 0 ? (reach + kBlockMs - 1) / kBlockMs : 1;
  return std::clamp(blocks, 1, kMaxFilterBlocks);
}

DelayState seed_delay_state() {
  const vmec::AecSettings recommended = vmec::recommended_aec_settings();
  DelayState seed;
  seed.stream_delay_ms = recommended.stream_delay_ms;
  seed.far_end_ms = recommended.stream_delay_ms + 4 * vmec::configured_filter_blocks(recommended);
  return seed;
}

int AutoDelay::blocks_for(int delay_ms) const { return reach_blocks(state_.far_end_ms, delay_ms); }

int AutoDelay::whole_blocks_below(double ms) const {
  const double step = options_.step_ms;
  return std::max(0, static_cast<int>(std::floor(ms / step) * step));
}

void AutoDelay::restart_up_window() {
  up_window_start_ = seconds_;
  levels_.clear();
  jumps_.clear();
}

AutoDelay::Change AutoDelay::move_to(Reason reason, int delay_ms, int far_end_ms,
                                     double level_ms) {
  Change change;
  change.reason = reason;
  change.from_ms = state_.stream_delay_ms;
  change.from_blocks = filter_blocks();
  change.level_ms = level_ms;
  state_.stream_delay_ms = delay_ms;
  state_.far_end_ms = far_end_ms;
  change.to_ms = delay_ms;
  change.to_blocks = filter_blocks();
  restart_up_window();
  return change;
}

std::optional<AutoDelay::Change> AutoDelay::add_window(double seconds, bool accepted,
                                                       std::optional<double> level,
                                                       bool positive_jump) {
  seconds_ += seconds;
  const double window_start = seconds_ - options_.up_window_seconds;
  while (!levels_.empty() && levels_.front().first <= window_start) levels_.pop_front();
  while (!jumps_.empty() && jumps_.front() <= window_start) jumps_.pop_front();
  if (positive_jump) jumps_.push_back(seconds_);
  if (!accepted) level.reset();
  if (level) {
    // Increasing levels from the front: the front is the window's lowest.
    while (!levels_.empty() && levels_.back().second >= *level) levels_.pop_back();
    levels_.emplace_back(seconds_, *level);
  }

  const int delay = state_.stream_delay_ms;
  if (state_.stage != DelayState::Stage::Learned) {
    if (state_.stage == DelayState::Stage::Settling) state_.stage_seconds += seconds;
    if (accepted) ++state_.stage_windows;
    if (level) state_.lowest_ms = std::min(state_.lowest_ms.value_or(*level), *level);
  }

  if (state_.stage == DelayState::Stage::FirstRun) {
    if (state_.stage_windows < options_.fast_windows || !state_.lowest_ms) return std::nullopt;
    state_.stage = DelayState::Stage::Settling;
    state_.stage_seconds = 0.0;
    state_.stage_windows = 0;
    const int guess = whole_blocks_below(*state_.lowest_ms - options_.fast_span_ms);
    return move_to(Reason::FastGuess, guess, guess + options_.step_ms * options_.fast_blocks,
                   *state_.lowest_ms);
  }

  if (state_.stage == DelayState::Stage::Settling &&
      state_.stage_seconds >= options_.settle_seconds &&
      state_.stage_windows >= options_.settle_windows && state_.lowest_ms) {
    state_.stage = DelayState::Stage::Learned;
    state_.stage_seconds = 0.0;
    state_.stage_windows = 0;
    const int settled = whole_blocks_below(*state_.lowest_ms - options_.settle_margin_ms);
    const int far_end = std::max(settled + options_.step_ms * options_.default_blocks,
                                 options_.min_far_end_ms);
    return move_to(Reason::Settled, settled, far_end, *state_.lowest_ms);
  }

  if (!level) return std::nullopt;
  if (*level < delay + options_.margin_ms && delay >= options_.step_ms)
    return move_to(Reason::Down, delay - options_.step_ms, state_.far_end_ms, *level);

  if (state_.stage == DelayState::Stage::Learned &&
      seconds_ - up_window_start_ >= options_.up_window_seconds && !jumps_.empty() &&
      levels_.front().second >= delay + options_.up_margin_ms)
    return move_to(Reason::Up, delay + options_.step_ms, state_.far_end_ms,
                   levels_.front().second);
  return std::nullopt;
}

std::optional<AutoDelay::Change> AutoDelay::observe(const DelayTracker& tracker) {
  const int windows = tracker.accepted_windows() + tracker.rejected_windows();
  if (windows == seen_windows_) return std::nullopt;
  const bool accepted = tracker.accepted_windows() != seen_accepted_;
  bool positive_jump = false;
  for (size_t i = seen_jumps_; i < tracker.jumps().size(); ++i)
    if (tracker.jumps()[i].to_ms > tracker.jumps()[i].from_ms) positive_jump = true;
  const double seconds = tracker.window_seconds() * (windows - seen_windows_);
  follow(tracker);
  return add_window(seconds, accepted, accepted ? tracker.settled_level_ms() : std::nullopt,
                    positive_jump);
}

void AutoDelay::follow(const DelayTracker& tracker) {
  seen_windows_ = tracker.accepted_windows() + tracker.rejected_windows();
  seen_accepted_ = tracker.accepted_windows();
  seen_jumps_ = tracker.jumps().size();
}

}  // namespace live
