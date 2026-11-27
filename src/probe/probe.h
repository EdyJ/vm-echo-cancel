#pragma once

#include "spsc_ring.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace probe {

enum class Stream : uint8_t { In = 0, Out = 1 };

constexpr int kCaptureChannels = 2;
constexpr int32_t kMaxBlockFrames = 4096;

// One callback buffer of a captured stream: two selected channels of the input insert (In) or the
// output insert (Out).
struct AudioBlock {
  uint32_t segment;   // increments at each STARTING
  Stream stream;
  uint64_t cycle;     // engine cycle within the segment: an In and the Out that follows it
  uint64_t position;  // stream sample position within the segment, counting dropped blocks
  int64_t qpc;        // QueryPerformanceCounter at callback entry
  int32_t sample_rate;
  int32_t frames;
  int32_t nnn;
  uint32_t ring_drops;  // blocks of this segment dropped before this one because the ring was full
  uint32_t oversize;    // blocks of this segment skipped before this one for exceeding kMaxBlockFrames
  float samples[kCaptureChannels][kMaxBlockFrames];
};

// One callback invocation, for logging. For STARTING, sample_rate and frames come from
// VBVMR_T_AUDIOINFO; inputs, outputs and same_buffers are only set for buffer commands.
struct Event {
  int32_t command;  // VBVMR_CBCOMMAND_*
  uint32_t segment;
  uint64_t cycle;
  int64_t qpc;
  uint32_t thread_id;
  int32_t sample_rate;
  int32_t frames;
  int32_t inputs;
  int32_t outputs;
  int32_t nnn;
  int32_t same_buffers;  // channels whose read and write pointers are the same buffer
};

// State shared between the VoiceMeeter callback and the probe's threads. The callback passes every
// channel through unchanged (except strip 1 while `silence_strip1` is set), tags each buffer with
// the segment and cycle, and pushes events and, when recording, audio blocks. It never allocates,
// locks or waits: a full ring drops the item and counts it.
class Probe {
 public:
  using Channels = std::array<int, kCaptureChannels>;
  // `in_channels` and `out_channels` select the input and output insert channels recorded as mic
  // and ref; a channel the buffer lacks is recorded as zeros.
  Probe(bool record, Channels in_channels, Channels out_channels);

  static long __stdcall callback(void* user, long command, void* data, long nnn);

  vmec::SpscRing<Event>& events() { return events_; }
  vmec::SpscRing<AudioBlock>* audio() { return audio_.get(); }

  std::atomic<bool> silence_strip1{false};
  std::atomic<uint64_t> event_drops{0};
  std::atomic<uint64_t> audio_drops{0};      // audio ring full
  std::atomic<uint64_t> oversize_blocks{0};  // more than kMaxBlockFrames samples per call

 private:
  void on_buffer(long command, void* data, long nnn, int64_t qpc);
  void push_event(const Event& event);

  vmec::SpscRing<Event> events_;
  std::unique_ptr<vmec::SpscRing<AudioBlock>> audio_;
  const Channels capture_[2];  // indexed by Stream

  // Callback thread only.
  uint32_t segment_ = 0;
  uint64_t cycle_ = 0;
  bool seen_[2] = {false, false};
  uint64_t position_[2] = {0, 0};
  uint32_t segment_ring_drops_ = 0;
  uint32_t segment_oversize_ = 0;
};

}  // namespace probe
