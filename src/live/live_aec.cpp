#include "live_aec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xmmintrin.h>

#include <algorithm>
#include <cstring>

namespace live {
namespace {

constexpr int kMaxWatchdogCalls = 8;
constexpr unsigned kFlushToZero = 0x8000;      // MXCSR.FTZ
constexpr unsigned kDenormalsAreZero = 0x0040;  // MXCSR.DAZ

// Flushes denormals to zero for its scope and restores the thread's MXCSR after. AEC3's filter
// states decay into denormals while the reference is silent, which slows processing several-fold.
class DenormalsOff {
 public:
  DenormalsOff() : saved_(_mm_getcsr()) { _mm_setcsr(saved_ | kFlushToZero | kDenormalsAreZero); }
  ~DenormalsOff() { _mm_setcsr(saved_); }
  DenormalsOff(const DenormalsOff&) = delete;
  DenormalsOff& operator=(const DenormalsOff&) = delete;

 private:
  const unsigned saved_;
};

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

uint64_t format_of(int32_t sample_rate, int32_t frames) {
  return static_cast<uint64_t>(static_cast<uint32_t>(sample_rate)) << 32 |
         static_cast<uint32_t>(frames);
}

const float* channel_or(int channel, int available, float* const* planes, const float* fallback) {
  return channel >= 0 && channel < available && planes[channel] != nullptr ? planes[channel]
                                                                           : fallback;
}

}  // namespace

struct LiveAec::Pipeline {
  uint32_t id = 0;
  int sample_rate = 0;
  int block = 0;
  uint64_t format = 0;
  std::unique_ptr<vmec::AecProcessor> aec;
  int latency = 0;
  int engine_delay = 0;
  int output_delay = 0;  // latency + engine_delay
  int64_t budget_ticks = 0;
  int applied_delay_ms = -1;
  int applied_blocks = 0;
  bool applied_ns = true;
  uint64_t position = 0;

  // Raw mic delayed by output_delay samples, for bypass and the watchdog.
  std::vector<float> delay_line[vmec::AecProcessor::kChannels];
  size_t delay_pos = 0;

  std::vector<float> ref[vmec::AecProcessor::kChannels];
  bool ref_fresh = false;  // an OUT filled `ref` since the last IN
  std::vector<float> zeros;
  std::vector<float> out[vmec::AecProcessor::kChannels];
  std::vector<float> delayed[vmec::AecProcessor::kChannels];
};

LiveAec::LiveAec(const LiveConfig& config, int sample_rate, int block_samples)
    : config_(config),
      bypass_(config.bypass),
      ns_enabled_(config.ns),
      aec_config_(pack(config.aec.stream_delay_ms, vmec::configured_filter_blocks(config.aec))),
      tracker_ring_(config.tracker_slots) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  qpc_frequency_ = f.QuadPart;
  active_ = newest_ = build(sample_rate, block_samples, ++pipelines_built_);
  current_.pipelines = 1;
  service();
}

LiveAec::~LiveAec() {
  delete active_;
  delete pending_.load(std::memory_order_acquire);
  delete retired_.load(std::memory_order_acquire);
}

LiveAec::Pipeline* LiveAec::build(int sample_rate, int block_samples, uint32_t id) const {
  vmec::AecSettings settings = config_.aec;
  settings.sample_rate = sample_rate;
  settings.block_samples = block_samples;
  const uint64_t aec_config = aec_config_.load(std::memory_order_relaxed);
  settings.stream_delay_ms = delay_of(aec_config);
  if (blocks_of(aec_config) != vmec::configured_filter_blocks(settings))
    vmec::set_filter_blocks(settings, blocks_of(aec_config));

  auto p = std::make_unique<Pipeline>();
  p->id = id;
  p->sample_rate = sample_rate;
  p->block = block_samples;
  p->format = format_of(sample_rate, block_samples);
  p->engine_delay = vmec::measure_engine_delay(settings);
  p->aec = std::make_unique<vmec::AecProcessor>(settings);
  p->latency = p->aec->latency_samples();
  p->output_delay = p->latency + p->engine_delay;
  p->budget_ticks = config_.budget_us > 0.0
                        ? static_cast<int64_t>(config_.budget_us * qpc_frequency_ / 1e6)
                        : static_cast<int64_t>(block_samples) * qpc_frequency_ / sample_rate;
  p->applied_delay_ms = settings.stream_delay_ms;
  p->applied_blocks = blocks_of(aec_config);
  p->applied_ns = ns_enabled_.load(std::memory_order_relaxed);
  p->aec->set_ns_enabled(p->applied_ns);
  for (int c = 0; c < vmec::AecProcessor::kChannels; ++c) {
    p->delay_line[c].assign(p->output_delay, 0.0f);
    p->ref[c].assign(block_samples, 0.0f);
    p->out[c].assign(block_samples, 0.0f);
    p->delayed[c].assign(block_samples, 0.0f);
  }
  p->zeros.assign(block_samples, 0.0f);
  return p.release();
}

void LiveAec::on_starting(int32_t sample_rate, int32_t frames) {
  cycles_since_start_ = 0;
  if (active_ != nullptr) active_->ref_fresh = false;
  wanted_format_.store(format_of(sample_rate, frames), std::memory_order_relaxed);
}

void LiveAec::take_pending() {
  // The retired slot must be free before a pipeline can go into it.
  if (retired_.load(std::memory_order_acquire) != nullptr) return;
  Pipeline* fresh = pending_.exchange(nullptr, std::memory_order_acq_rel);
  if (fresh == nullptr) return;
  retired_.store(active_, std::memory_order_release);
  active_ = fresh;
  cycles_since_start_ = 0;
  ++current_.pipelines;
}

probe::HookState LiveAec::on_in(const probe::BlockView& block) {
  const DenormalsOff denormals_off;
  take_pending();
  probe::HookState state;
  const uint64_t aec_config = aec_config_.load(std::memory_order_relaxed);
  const int delay_ms = delay_of(aec_config);
  const int blocks = blocks_of(aec_config);
  state.stream_delay_ms = delay_ms;
  state.markers = markers_.load(std::memory_order_relaxed);
  ++current_.in_blocks;
  ++cycles_since_start_;

  Pipeline* p = active_;
  if (p == nullptr || block.sample_rate != p->sample_rate || block.frames != p->block) {
    wanted_format_.store(format_of(block.sample_rate, block.frames), std::memory_order_relaxed);
    ++current_.passthrough_blocks;
    publish_counters();
    return state;
  }
  const int n = p->block;
  constexpr int kChannels = vmec::AecProcessor::kChannels;
  const bool startup = cycles_since_start_ <= kStartupCycles;

  const float* mic[kChannels];
  for (int c = 0; c < kChannels; ++c)
    mic[c] = channel_or(config_.strip[c], block.inputs, block.read, p->zeros.data());

  if (!p->ref_fresh) {
    ++(startup ? current_.ref_missing_startup : current_.ref_missing);
    for (auto& channel : p->ref) std::fill(channel.begin(), channel.end(), 0.0f);
  }
  p->ref_fresh = false;
  const float* const ref[kChannels] = {p->ref[0].data(), p->ref[1].data()};

  const size_t line = p->delay_line[0].size();
  for (int c = 0; c < kChannels; ++c) {
    if (line == 0) {
      std::memcpy(p->delayed[c].data(), mic[c], n * sizeof(float));
      continue;
    }
    size_t pos = p->delay_pos;
    float* buffer = p->delay_line[c].data();
    for (int i = 0; i < n; ++i) {
      p->delayed[c][i] = buffer[pos];
      buffer[pos] = mic[c][i];
      pos = pos + 1 == line ? 0 : pos + 1;
    }
  }
  if (line != 0) p->delay_pos = (p->delay_pos + n) % line;

  if (TrackerBlock* t = tracker_ring_.try_acquire()) {
    t->position = p->position;
    t->pipeline = p->id;
    t->sample_rate = p->sample_rate;
    t->frames = n;
    for (int i = 0; i < n; ++i) {
      t->mic[i] = 0.5f * (mic[0][i] + mic[1][i]);
      t->ref[i] = 0.5f * (ref[0][i] + ref[1][i]);
    }
    tracker_ring_.commit();
  } else {
    ++current_.tracker_drops;
  }

  const uint64_t resets = reset_requests_.load(std::memory_order_relaxed);
  if (resets != reset_requests_seen_) {
    reset_requests_seen_ = resets;
    p->aec->request_reset();
  }
  if (blocks != p->applied_blocks) {
    p->applied_blocks = blocks;
    p->applied_delay_ms = delay_ms;
    p->aec->reconfigure(blocks, delay_ms);
  } else if (delay_ms != p->applied_delay_ms) {
    p->applied_delay_ms = delay_ms;
    p->aec->set_stream_delay_ms(delay_ms);
  }
  const bool ns = ns_enabled_.load(std::memory_order_relaxed);
  if (ns != p->applied_ns) {
    p->applied_ns = ns;
    p->aec->set_ns_enabled(ns);
  }
  const uint64_t rearms = rearm_requests_.load(std::memory_order_relaxed);
  if (rearms != rearm_requests_seen_) {
    rearm_requests_seen_ = rearms;
    current_.watchdog_tripped = false;
    std::fill(std::begin(overruns_), std::end(overruns_), 0);
  }

  const float* const* result;
  float* const out[kChannels] = {p->out[0].data(), p->out[1].data()};
  const float* const delayed[kChannels] = {p->delayed[0].data(), p->delayed[1].data()};
  if (current_.watchdog_tripped) {
    state.mode = probe::HookMode::Watchdog;
    result = delayed;
    ++current_.watchdog_blocks;
  } else {
    p->aec->process(mic, ref, out);
    ++current_.processed_blocks;
    const bool bypass = bypass_.load(std::memory_order_relaxed);
    state.mode = bypass ? probe::HookMode::Bypass : probe::HookMode::Processed;
    result = bypass ? delayed : out;
  }
  for (int c = 0; c < kChannels; ++c) {
    const int channel = config_.strip[c];
    if (channel >= 0 && channel < block.outputs && block.write[channel] != nullptr)
      std::memcpy(block.write[channel], result[c], n * sizeof(float));
  }
  p->position += n;
  state.output_delay_samples = p->output_delay;

  const int64_t now = qpc_now();
  if (now - block.entry_qpc > p->budget_ticks) {
    ++current_.over_budget;
    const int calls = std::clamp(config_.watchdog_calls, 1, kMaxWatchdogCalls);
    overruns_[overrun_next_] = now;
    overrun_next_ = (overrun_next_ + 1) % calls;
    const int64_t oldest = overruns_[overrun_next_];  // the call `calls - 1` overruns ago
    const int64_t window = static_cast<int64_t>(config_.watchdog_seconds * qpc_frequency_);
    if (!current_.watchdog_tripped && oldest != 0 && now - oldest <= window) {
      current_.watchdog_tripped = true;
      ++current_.watchdog_trips;
    }
  }
  publish_counters();
  return state;
}

void LiveAec::on_out(const probe::BlockView& block) {
  Pipeline* p = active_;
  if (p == nullptr || block.sample_rate != p->sample_rate || block.frames != p->block) return;
  if (p->ref_fresh) {
    ++(cycles_since_start_ <= kStartupCycles ? current_.ref_unused_startup : current_.ref_unused);
    publish_counters();
  }
  for (int c = 0; c < vmec::AecProcessor::kChannels; ++c) {
    const float* in = channel_or(config_.ref[c], block.inputs, block.read, p->zeros.data());
    std::memcpy(p->ref[c].data(), in, p->block * sizeof(float));
  }
  p->ref_fresh = true;
}

void LiveAec::publish_counters() { counters_.store(current_); }

bool LiveAec::service() {
  bool worked = false;
  if (Pipeline* retired = retired_.exchange(nullptr, std::memory_order_acq_rel)) {
    delete retired;
    worked = true;
  }
  const uint64_t wanted = wanted_format_.load(std::memory_order_relaxed);
  if (wanted != 0 && wanted != newest_->format) {
    const int sample_rate = static_cast<int>(wanted >> 32);
    const int frames = static_cast<int>(wanted & 0xffffffffu);
    if (sample_rate > 0 && frames > 0 && frames <= probe::kMaxBlockFrames) {
      newest_ = build(sample_rate, frames, ++pipelines_built_);
      // A pending pipeline the callback has not taken yet is out of date.
      delete pending_.exchange(newest_, std::memory_order_acq_rel);
      worked = true;
    }
  }
  if (newest_->aec->service()) worked = true;
  aec_stats_.store(newest_->aec->stats());
  newest_latency_.store(newest_->latency, std::memory_order_relaxed);
  newest_engine_delay_.store(newest_->engine_delay, std::memory_order_relaxed);
  newest_ns_delay_.store(newest_->aec->has_ns() ? newest_->aec->ns_delay_samples() : -1,
                         std::memory_order_relaxed);
  return worked;
}

}  // namespace live
