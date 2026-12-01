#pragma once

#include "probe.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace probe {

// The newest seconds of the captured streams (In as mic, Out as ref, Processed as out), placed by
// engine cycle as CaptureWriter places them: mic[n] and ref[n] come from the same cycle, a block
// missing from a cycle stays zeros. Preallocated for `seconds` plus kSlackSeconds of
// `block_frames`-sample cycles at `sample_rate`; blocks of another rate or size are skipped and
// counted.
//
// The callback writes without locks, allocation or waits. One other thread reads: the cycles
// before the one being written never change again until the ring laps them, which intact() checks
// after reading.
class ReplayBuffer {
 public:
  static constexpr double kSlackSeconds = 4.0;

  struct CycleInfo {
    uint32_t segment = 0;
    uint64_t cycle = 0;   // Probe's cycle within the segment
    int64_t qpc = 0;      // entry of the cycle's first callback
    bool has_in = false;  // the cycle had an In (mic) block
    bool has_out = false; // and an Out (ref) block
    HookState hook;       // as the hook returned it for the In block
  };

  // Internal cycle indices [first, end).
  struct Range {
    uint64_t first = 0, end = 0;
    uint64_t size() const { return end - first; }
  };

  ReplayBuffer(double seconds, int sample_rate, int block_frames);
  ReplayBuffer(const ReplayBuffer&) = delete;
  ReplayBuffer& operator=(const ReplayBuffer&) = delete;

  int sample_rate() const { return sample_rate_; }
  int block_frames() const { return block_; }
  double seconds() const { return seconds_; }
  uint64_t skipped_blocks() const { return skipped_.load(std::memory_order_relaxed); }
  // Any thread: whether the latest block was skipped for its format, and that format.
  bool skipping() const { return skipping_.load(std::memory_order_relaxed); }
  int skipped_sample_rate() const {
    return static_cast<int>(skipped_format_.load(std::memory_order_relaxed) >> 32);
  }
  int skipped_frames() const {
    return static_cast<int>(skipped_format_.load(std::memory_order_relaxed) & 0xffffffffu);
  }
  // Any thread: why there is no replay while skipping(); empty otherwise.
  std::string unavailable_reason() const;

  // Callback thread: one block of `stream`, the two `channels` of `planes` (zeros for a channel
  // the buffer lacks).
  void write(Stream stream, uint32_t segment, uint64_t cycle, int64_t qpc,
             float* const* planes, int available, const Probe::Channels& channels,
             int sample_rate, int frames, const HookState& hook);

  // Reader: the newest complete cycles of the newest segment, at most `seconds` of them.
  Range newest(double seconds) const;
  // Reader: cycle `index` of a range; each plane takes block_frames() samples.
  void read(uint64_t index, float* const mic[2], float* const ref[2], float* const out[2],
            CycleInfo& info) const;
  // Reader, after reading: whether the callback has not overwritten any cycle from `first` on.
  bool intact(uint64_t first) const;

 private:
  float* slot_data(uint64_t index, int stream, int channel) {
    return data_.data() + ((index % capacity_) * kStreams * kCaptureChannels +
                           stream * kCaptureChannels + channel) * block_;
  }
  const float* slot_data(uint64_t index, int stream, int channel) const {
    return data_.data() + ((index % capacity_) * kStreams * kCaptureChannels +
                           stream * kCaptureChannels + channel) * block_;
  }

  const double seconds_;
  const int sample_rate_;
  const int block_;
  const uint64_t capacity_;  // cycles
  std::vector<float> data_;
  std::vector<CycleInfo> info_;

  // Callback thread.
  uint64_t index_ = 0;  // of the cycle being written
  uint32_t segment_ = 0;
  uint64_t cycle_ = 0;

  // The index of the cycle being written + 1, published when it starts: every cycle below it is
  // complete.
  std::atomic<uint64_t> started_{0};
  std::atomic<uint64_t> skipped_{0};
  std::atomic<bool> skipping_{false};
  std::atomic<uint64_t> skipped_format_{0};  // sample rate << 32 | frames
};

}  // namespace probe
