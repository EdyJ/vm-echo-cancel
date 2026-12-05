#pragma once

#include "spsc_ring.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace probe {

class ReplayBuffer;

// In and Out: the read buffers of the input and output inserts. Processed: the input insert's
// write buffers after the block hook, recorded only when there is one.
enum class Stream : uint8_t { In = 0, Out = 1, Processed = 2 };

constexpr int kStreams = 3;
constexpr int kCaptureChannels = 2;
constexpr int32_t kMaxBlockFrames = 4096;
constexpr size_t kDefaultAudioSlots = 1024;

// What the block hook did with an input insert block.
enum class HookMode : uint8_t { PassThrough = 0, Processed = 1, Bypass = 2, Watchdog = 3 };

struct HookState {
  HookMode mode = HookMode::PassThrough;
  int32_t stream_delay_ms = -1;
  int32_t output_delay_samples = 0;  // the hook's output against its input
  uint32_t markers = 0;              // running count of markers placed so far
};

// One callback buffer as the block hook sees it: VBVMR_T_AUDIOBUFFER's fields, after the
// pass-through copy.
struct BlockView {
  int64_t entry_qpc;  // QueryPerformanceCounter at callback entry
  int32_t sample_rate;
  int32_t frames;
  int32_t inputs;
  int32_t outputs;
  float* const* read;
  float* const* write;
};

// Processing inside the callback, on VoiceMeeter's callback thread: implementations must not
// allocate, lock or wait.
class BlockHook {
 public:
  virtual void on_starting(int32_t sample_rate, int32_t frames) = 0;
  // Input insert: may overwrite any write channel the buffer has.
  virtual HookState on_in(const BlockView& block) = 0;
  // Output insert: reads only.
  virtual void on_out(const BlockView& block) = 0;

 protected:
  ~BlockHook() = default;
};

// One callback buffer of a captured stream: two selected channels of the input insert (In, and
// Processed from its write buffers) or the output insert (Out).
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
  HookState hook;       // Processed only
  float samples[kCaptureChannels][kMaxBlockFrames];
};

// One callback invocation, for logging. For STARTING, sample_rate and frames come from
// VBVMR_T_AUDIOINFO; inputs, outputs and same_buffers are only set for buffer commands.
struct Event {
  int32_t command;  // VBVMR_CBCOMMAND_*
  uint32_t segment;
  uint64_t cycle;
  int64_t qpc;
  int64_t duration;  // QPC ticks from callback entry to this event, the block hook included
  uint32_t thread_id;
  int32_t sample_rate;
  int32_t frames;
  int32_t inputs;
  int32_t outputs;
  int32_t nnn;
  int32_t same_buffers;  // channels whose read and write pointers are the same buffer
};

// State shared between the VoiceMeeter callback and the probe's threads. The callback passes every
// channel through unchanged (except strip 1 while `silence_strip1` is set), runs the block hook if
// there is one, tags each buffer with the segment and cycle, and pushes events and, when
// recording, audio blocks. It never allocates, locks or waits: a full ring drops the item and
// counts it.
class Probe {
 public:
  using Channels = std::array<int, kCaptureChannels>;
  // `in_channels` and `out_channels` select the input and output insert channels recorded as mic
  // and ref (and the input insert's write channels recorded as Processed); a channel the buffer
  // lacks is recorded as zeros.
  Probe(bool record, Channels in_channels, Channels out_channels, BlockHook* hook = nullptr,
        size_t audio_slots = kDefaultAudioSlots);

  static long __stdcall callback(void* user, long command, void* data, long nnn);

  // Before registration: the captured streams also go to `replay`, recording or not.
  void set_replay(ReplayBuffer* replay) { replay_ = replay; }
  // Before registration: the input and output insert channels captured.
  void set_channels(Channels in_channels, Channels out_channels) {
    capture_[0] = in_channels;
    capture_[1] = out_channels;
  }

  vmec::SpscRing<Event>& events() { return events_; }
  vmec::SpscRing<AudioBlock>* audio() { return audio_.get(); }
  bool has_hook() const { return hook_ != nullptr; }

  std::atomic<bool> silence_strip1{false};
  std::atomic<uint64_t> event_drops{0};
  std::atomic<uint64_t> audio_drops{0};      // audio ring full
  std::atomic<uint64_t> oversize_blocks{0};  // more than kMaxBlockFrames samples per call

 private:
  void on_buffer(long command, void* data, long nnn, int64_t qpc);
  void capture(Stream stream, float* const* planes, int available, const BlockView& view,
               long nnn, uint64_t position, const HookState& hook);
  void push_event(const Event& event);

  vmec::SpscRing<Event> events_;
  std::unique_ptr<vmec::SpscRing<AudioBlock>> audio_;
  Channels capture_[2];  // indexed by Stream In and Out
  BlockHook* const hook_;
  ReplayBuffer* replay_ = nullptr;

  // Callback thread only.
  uint32_t segment_ = 0;
  uint64_t cycle_ = 0;
  bool seen_[2] = {false, false};
  uint64_t position_[2] = {0, 0};
  uint32_t segment_ring_drops_ = 0;
  uint32_t segment_oversize_ = 0;
};

}  // namespace probe
