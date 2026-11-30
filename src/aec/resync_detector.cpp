#include "resync_detector.h"

namespace vmec {
namespace {

bool silent(const float* const* channels, int num_channels, int i) {
  for (int c = 0; c < num_channels; ++c)
    if (channels[c][i] != 0.0f) return false;
  return true;
}

}  // namespace

ResyncDetector::Event ResyncDetector::process(const float* const* channels, int num_channels,
                                              int samples) {
  int leading = 0;
  while (leading < samples && silent(channels, num_channels, leading)) ++leading;

  if (leading == samples) {
    if (run_blocks_++ == 0) {
      candidate_ = trailing_zeros_ >= 0 && trailing_zeros_ <= kMaxEdgeZeros;
      if (candidate_) return Event::kRunStarted;
    } else if (candidate_ && run_blocks_ > max_blocks_) {
      candidate_ = false;
      ended_run_blocks_ = run_blocks_;
      return Event::kRunRejected;
    }
    return Event::kNone;
  }

  int trailing = 0;
  while (trailing < samples && silent(channels, num_channels, samples - 1 - trailing)) ++trailing;
  trailing_zeros_ = trailing;
  if (run_blocks_ == 0) return Event::kNone;

  const int run = run_blocks_;
  const bool was_candidate = candidate_;
  run_blocks_ = 0;
  candidate_ = false;
  if (!was_candidate) return Event::kNone;
  ended_run_blocks_ = run;
  return run >= min_blocks_ && leading <= kMaxEdgeZeros ? Event::kResync : Event::kRunRejected;
}

}  // namespace vmec
