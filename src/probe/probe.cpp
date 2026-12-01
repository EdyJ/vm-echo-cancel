#include "probe.h"

#include "replay_buffer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <VoicemeeterRemote.h>

#include <algorithm>
#include <cstring>

namespace probe {
namespace {

constexpr size_t kEventSlots = 8192;
constexpr int kMaxChannels = 128;  // size of audiobuffer_r / audiobuffer_w

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

}  // namespace

Probe::Probe(bool record, Channels in_channels, Channels out_channels, BlockHook* hook,
             size_t audio_slots)
    : events_(kEventSlots), capture_{in_channels, out_channels}, hook_(hook) {
  if (record) audio_ = std::make_unique<vmec::SpscRing<AudioBlock>>(audio_slots);
}

long __stdcall Probe::callback(void* user, long command, void* data, long nnn) {
  Probe& self = *static_cast<Probe*>(user);
  const int64_t qpc = qpc_now();
  switch (command) {
    case VBVMR_CBCOMMAND_STARTING: {
      ++self.segment_;
      self.cycle_ = 0;
      self.seen_[0] = self.seen_[1] = false;
      self.position_[0] = self.position_[1] = 0;
      self.segment_ring_drops_ = self.segment_oversize_ = 0;
      Event event{};
      event.command = command;
      event.segment = self.segment_;
      event.qpc = qpc;
      event.thread_id = GetCurrentThreadId();
      event.nnn = nnn;
      if (const auto* info = static_cast<const VBVMR_T_AUDIOINFO*>(data)) {
        event.sample_rate = info->samplerate;
        event.frames = info->nbSamplePerFrame;
        if (self.hook_ != nullptr) self.hook_->on_starting(info->samplerate, info->nbSamplePerFrame);
      }
      event.duration = qpc_now() - qpc;
      self.push_event(event);
      break;
    }
    case VBVMR_CBCOMMAND_BUFFER_IN:
    case VBVMR_CBCOMMAND_BUFFER_OUT:
      self.on_buffer(command, data, nnn, qpc);
      break;
    default: {
      Event event{};
      event.command = command;
      event.segment = self.segment_;
      event.cycle = self.cycle_;
      event.qpc = qpc;
      event.thread_id = GetCurrentThreadId();
      event.nnn = nnn;
      event.duration = qpc_now() - qpc;
      self.push_event(event);
      break;
    }
  }
  return 0;
}

void Probe::on_buffer(long command, void* data, long nnn, int64_t qpc) {
  const auto* buffer = static_cast<const VBVMR_T_AUDIOBUFFER*>(data);
  const Stream stream = command == VBVMR_CBCOMMAND_BUFFER_IN ? Stream::In : Stream::Out;
  const int s = static_cast<int>(stream);
  const int32_t frames = buffer->audiobuffer_nbs;
  const int inputs = std::clamp(static_cast<int>(buffer->audiobuffer_nbi), 0, kMaxChannels);
  const int outputs = std::clamp(static_cast<int>(buffer->audiobuffer_nbo), 0, kMaxChannels);
  const BlockView view{qpc,    buffer->audiobuffer_sr, frames, inputs, outputs,
                       buffer->audiobuffer_r, buffer->audiobuffer_w};

  // VoiceMeeter mixes the buses after the input inserts, so each In opens a cycle and an Out
  // belongs to the latest In. A second Out without an In in between gets a cycle of its own.
  if (seen_[s] || (stream == Stream::In && seen_[static_cast<int>(Stream::Out)])) {
    ++cycle_;
    seen_[0] = seen_[1] = false;
  }
  seen_[s] = true;

  // Capture before passing through: with shared buffers, silencing strip 1 overwrites the input.
  const uint64_t position = position_[s];
  capture(stream, view.read, inputs, view, nnn, position, HookState{});
  if (frames > 0) position_[s] += frames;

  const bool silence = stream == Stream::In && silence_strip1.load(std::memory_order_relaxed);
  int same_buffers = 0;
  for (int c = 0; c < outputs && frames > 0; ++c) {
    float* out = buffer->audiobuffer_w[c];
    const float* in = c < inputs ? buffer->audiobuffer_r[c] : nullptr;
    if (out == nullptr) continue;
    if (in == out) ++same_buffers;
    if (silence && c < kCaptureChannels)
      std::memset(out, 0, frames * sizeof(float));
    else if (in != nullptr && in != out)
      std::memcpy(out, in, frames * sizeof(float));
  }

  if (hook_ != nullptr && frames > 0) {
    if (stream == Stream::In) {
      const HookState state = hook_->on_in(view);
      capture(Stream::Processed, view.write, outputs, view, nnn, position, state);
    } else {
      hook_->on_out(view);
    }
  }

  Event event{};
  event.command = command;
  event.segment = segment_;
  event.cycle = cycle_;
  event.qpc = qpc;
  event.thread_id = GetCurrentThreadId();
  event.sample_rate = buffer->audiobuffer_sr;
  event.frames = frames;
  event.inputs = buffer->audiobuffer_nbi;
  event.outputs = buffer->audiobuffer_nbo;
  event.nnn = nnn;
  event.same_buffers = same_buffers;
  event.duration = qpc_now() - qpc;
  push_event(event);
}

void Probe::capture(Stream stream, float* const* planes, int available, const BlockView& view,
                    long nnn, uint64_t position, const HookState& hook) {
  if (replay_ != nullptr && view.frames > 0)
    replay_->write(stream, segment_, cycle_, view.entry_qpc, planes, available,
                   capture_[stream == Stream::Out ? 1 : 0], view.sample_rate, view.frames, hook);
  if (audio_ == nullptr || view.frames <= 0) return;
  if (view.frames > kMaxBlockFrames) {
    if (stream != Stream::Processed) {
      ++segment_oversize_;
      oversize_blocks.fetch_add(1, std::memory_order_relaxed);
    }
    return;
  }
  AudioBlock* block = audio_->try_acquire();
  if (block == nullptr) {
    ++segment_ring_drops_;
    audio_drops.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  block->segment = segment_;
  block->stream = stream;
  block->cycle = cycle_;
  block->position = position;
  block->qpc = view.entry_qpc;
  block->sample_rate = view.sample_rate;
  block->frames = view.frames;
  block->nnn = nnn;
  block->ring_drops = segment_ring_drops_;
  block->oversize = segment_oversize_;
  block->hook = hook;
  const Channels& channels = capture_[stream == Stream::Out ? 1 : 0];
  for (int c = 0; c < kCaptureChannels; ++c) {
    const int channel = channels[c];
    if (channel >= 0 && channel < available && planes[channel] != nullptr)
      std::memcpy(block->samples[c], planes[channel], view.frames * sizeof(float));
    else
      std::memset(block->samples[c], 0, view.frames * sizeof(float));
  }
  audio_->commit();
}

void Probe::push_event(const Event& event) {
  if (Event* slot = events_.try_acquire()) {
    *slot = event;
    events_.commit();
  } else {
    event_drops.fetch_add(1, std::memory_order_relaxed);
  }
}

}  // namespace probe
