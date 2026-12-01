#include "replay_buffer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace probe {

ReplayBuffer::ReplayBuffer(double seconds, int sample_rate, int block_frames)
    : seconds_(seconds),
      sample_rate_(sample_rate),
      block_(block_frames),
      capacity_(static_cast<uint64_t>(
          std::ceil((seconds + kSlackSeconds) * sample_rate / block_frames))) {
  // Touched now, so the callback never faults a page in.
  data_.assign(static_cast<size_t>(capacity_) * kStreams * kCaptureChannels * block_, 0.0f);
  info_.assign(static_cast<size_t>(capacity_), CycleInfo{});
}

void ReplayBuffer::write(Stream stream, uint32_t segment, uint64_t cycle, int64_t qpc,
                         float* const* planes, int available, const Probe::Channels& channels,
                         int sample_rate, int frames, const HookState& hook) {
  if (frames != block_ || sample_rate != sample_rate_) {
    skipped_.fetch_add(1, std::memory_order_relaxed);
    skipped_format_.store(static_cast<uint64_t>(static_cast<uint32_t>(sample_rate)) << 32 |
                              static_cast<uint32_t>(frames),
                          std::memory_order_relaxed);
    skipping_.store(true, std::memory_order_relaxed);
    return;
  }
  skipping_.store(false, std::memory_order_relaxed);
  const uint64_t started = started_.load(std::memory_order_relaxed);
  if (started == 0 || segment != segment_ || cycle != cycle_) {
    index_ = started == 0 ? 0 : index_ + 1;
    segment_ = segment;
    cycle_ = cycle;
    for (int s = 0; s < kStreams; ++s)
      for (int c = 0; c < kCaptureChannels; ++c)
        std::memset(slot_data(index_, s, c), 0, block_ * sizeof(float));
    CycleInfo& info = info_[index_ % capacity_];
    info = CycleInfo{};
    info.segment = segment;
    info.cycle = cycle;
    info.qpc = qpc;
    started_.store(index_ + 1, std::memory_order_release);
  }

  const int s = static_cast<int>(stream);
  for (int c = 0; c < kCaptureChannels; ++c) {
    const int channel = channels[c];
    if (channel >= 0 && channel < available && planes[channel] != nullptr)
      std::memcpy(slot_data(index_, s, c), planes[channel], block_ * sizeof(float));
  }
  CycleInfo& info = info_[index_ % capacity_];
  if (stream == Stream::In) info.has_in = true;
  if (stream == Stream::Out) info.has_out = true;
  if (stream == Stream::Processed) info.hook = hook;
}

std::string ReplayBuffer::unavailable_reason() const {
  if (!skipping()) return {};
  return "replay unavailable: VoiceMeeter runs " + std::to_string(skipped_sample_rate()) + " Hz / " +
         std::to_string(skipped_frames()) + "-sample blocks; replay supports " +
         std::to_string(sample_rate_) + " / " + std::to_string(block_) + " for now";
}

ReplayBuffer::Range ReplayBuffer::newest(double seconds) const {
  const uint64_t started = started_.load(std::memory_order_acquire);
  if (started < 2) return {};
  Range r;
  r.end = started - 1;  // the cycle at started - 1 is still being written
  const uint64_t slack = static_cast<uint64_t>(std::ceil(kSlackSeconds * sample_rate_ / block_));
  const uint64_t wanted = static_cast<uint64_t>(std::max(0.0, seconds) * sample_rate_ / block_);
  const uint64_t most = std::min(wanted, capacity_ - slack);
  const uint32_t segment = info_[(r.end - 1) % capacity_].segment;
  r.first = r.end;
  while (r.first > 0 && r.size() < most && info_[(r.first - 1) % capacity_].segment == segment)
    --r.first;
  return r;
}

void ReplayBuffer::read(uint64_t index, float* const mic[2], float* const ref[2],
                        float* const out[2], CycleInfo& info) const {
  float* const* planes[kStreams] = {mic, ref, out};
  for (int s = 0; s < kStreams; ++s)
    for (int c = 0; c < kCaptureChannels; ++c)
      std::memcpy(planes[s][c], slot_data(index, s, c), block_ * sizeof(float));
  info = info_[index % capacity_];
}

bool ReplayBuffer::intact(uint64_t first) const {
  const uint64_t started = started_.load(std::memory_order_acquire);
  return started == 0 || started - 1 < first + capacity_;
}

}  // namespace probe
