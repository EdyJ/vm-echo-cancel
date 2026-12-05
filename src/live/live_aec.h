#pragma once

#include "aec_processor.h"
#include "probe.h"
#include "seqlock.h"
#include "spsc_ring.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace live {

struct LiveConfig {
  vmec::AecSettings aec = vmec::recommended_aec_settings();
  probe::Probe::Channels strip{0, 1};  // input insert channels processed: the mic strip
  probe::Probe::Channels ref{0, 1};    // output insert channels used as the reference: the bus
  bool bypass = false;
  bool ns = true;  // noise suppression on at start, when aec.ns has an engine
  // Calls of the input insert longer than this, from callback entry to the end of the hook, are
  // over budget; 0: the block's duration.
  double budget_us = 0.0;
  int watchdog_calls = 3;          // over-budget calls within watchdog_seconds trip the watchdog
  double watchdog_seconds = 1.0;
  size_t tracker_slots = 512;      // power of two
};

// One block of mono mic and reference as AecProcessor receives them, for the delay tracker.
struct TrackerBlock {
  uint64_t position;  // samples processed by the pipeline before this block
  uint32_t pipeline;  // increments with each new pipeline
  int32_t sample_rate;
  int32_t frames;
  float mic[probe::kMaxBlockFrames];
  float ref[probe::kMaxBlockFrames];
};

// Callback-thread counters, readable from any thread.
struct LiveCounters {
  uint64_t in_blocks = 0;          // input insert blocks the hook saw
  uint64_t processed_blocks = 0;   // went through AecProcessor (Processed or Bypass)
  uint64_t passthrough_blocks = 0; // no pipeline for the block's format
  uint64_t watchdog_blocks = 0;
  // An IN with no OUT since the previous IN: processed against a silent reference.
  uint64_t ref_missing = 0;
  // An OUT whose reference was replaced by the next OUT before any IN used it.
  uint64_t ref_unused = 0;
  // The same within the first kStartupCycles cycles after STARTING or a new pipeline.
  uint64_t ref_missing_startup = 0;
  uint64_t ref_unused_startup = 0;
  uint64_t tracker_drops = 0;
  uint64_t over_budget = 0;
  uint64_t watchdog_trips = 0;
  bool watchdog_tripped = false;
  uint32_t pipelines = 0;  // swapped in so far
};

// Runs AecProcessor on the mic strip inside VoiceMeeter's callback, with the bus copied in the
// output insert of the previous cycle as the reference, and denormals flushed to zero. The
// processed mono goes to both strip channels. Bypass keeps AEC3 adapting but writes the raw mic, delayed by the processed path's
// latency (AecProcessor's FIFO plus APM's own delay) so both paths stay aligned. The watchdog
// stops calling AecProcessor after repeated over-budget calls and writes the delayed mic until
// re-armed.
//
// A pipeline (processor, delay line, reference block) is built for one sample rate and block size.
// When STARTING announces another format, the worker builds a new one and the callback swaps it in;
// blocks with no matching pipeline pass through unchanged.
class LiveAec : public probe::BlockHook {
 public:
  static constexpr uint64_t kStartupCycles = 8;

  // Builds the pipeline for `sample_rate` and `block_samples`. Not real-time safe.
  LiveAec(const LiveConfig& config, int sample_rate, int block_samples);
  ~LiveAec();
  LiveAec(const LiveAec&) = delete;
  LiveAec& operator=(const LiveAec&) = delete;

  // While no callback runs (before registration): the insert channels of the strip and the bus.
  void set_channels(probe::Probe::Channels strip, probe::Probe::Channels ref) {
    config_.strip = strip;
    config_.ref = ref;
  }

  // probe::BlockHook, callback thread.
  void on_starting(int32_t sample_rate, int32_t frames) override;
  probe::HookState on_in(const probe::BlockView& block) override;
  void on_out(const probe::BlockView& block) override;

  // Worker thread: AecProcessor::service(), pipelines for a new format, destruction of retired
  // ones, and the stats snapshot. Returns whether it did any of the first three.
  bool service();

  // Any thread.
  void set_bypass(bool bypass) { bypass_.store(bypass, std::memory_order_relaxed); }
  bool bypass() const { return bypass_.load(std::memory_order_relaxed); }
  // Noise suppression on or off (AecProcessor::set_ns_enabled()), in every pipeline.
  void set_ns_enabled(bool enabled) { ns_enabled_.store(enabled, std::memory_order_relaxed); }
  bool ns_enabled() const { return ns_enabled_.load(std::memory_order_relaxed); }
  // A new filter length swaps in a rebuilt AEC3 engine (AecProcessor::reconfigure()); a new
  // stream delay alone keeps the engine.
  void set_aec_config(int stream_delay_ms, int filter_blocks) {
    aec_config_.store(pack(stream_delay_ms, filter_blocks), std::memory_order_relaxed);
  }
  void set_stream_delay_ms(int delay_ms) { set_aec_config(delay_ms, filter_blocks()); }
  int stream_delay_ms() const { return delay_of(aec_config_.load(std::memory_order_relaxed)); }
  int filter_blocks() const { return blocks_of(aec_config_.load(std::memory_order_relaxed)); }
  void request_reset() { reset_requests_.fetch_add(1, std::memory_order_relaxed); }
  void rearm_watchdog() { rearm_requests_.fetch_add(1, std::memory_order_relaxed); }
  void add_marker() { markers_.fetch_add(1, std::memory_order_relaxed); }
  uint32_t markers() const { return markers_.load(std::memory_order_relaxed); }

  LiveCounters counters() const { return counters_.load(); }
  // AEC3's statistics from the newest pipeline, as of the last service().
  vmec::AecStats aec_stats() const { return aec_stats_.load(); }
  // Of the newest pipeline.
  int latency_samples() const { return newest_latency_.load(std::memory_order_relaxed); }
  int engine_delay_samples() const { return newest_engine_delay_.load(std::memory_order_relaxed); }
  // The noise suppressor's share of engine_delay_samples(); -1 without one (engine off, or a
  // sample rate it does not support).
  int ns_delay_samples() const { return newest_ns_delay_.load(std::memory_order_relaxed); }
  // Mono mic and reference blocks for the delay tracker; the worker drains it.
  vmec::SpscRing<TrackerBlock>& tracker_ring() { return tracker_ring_; }

 private:
  struct Pipeline;

  static uint64_t pack(int delay_ms, int blocks) {
    return static_cast<uint64_t>(static_cast<uint32_t>(delay_ms)) << 32 |
           static_cast<uint32_t>(blocks);
  }
  static int delay_of(uint64_t packed) { return static_cast<int>(packed >> 32); }
  static int blocks_of(uint64_t packed) { return static_cast<int>(packed & 0xffffffffu); }

  Pipeline* build(int sample_rate, int block_samples, uint32_t id) const;
  void take_pending();
  void publish_counters();

  LiveConfig config_;  // strip and ref change only while no callback runs
  int64_t qpc_frequency_ = 0;

  std::atomic<bool> bypass_;
  std::atomic<bool> ns_enabled_;
  std::atomic<uint64_t> aec_config_;  // stream delay ms << 32 | filter blocks
  std::atomic<uint64_t> reset_requests_{0};
  std::atomic<uint64_t> rearm_requests_{0};
  std::atomic<uint32_t> markers_{0};

  // Callback thread.
  Pipeline* active_ = nullptr;
  uint64_t reset_requests_seen_ = 0;
  uint64_t rearm_requests_seen_ = 0;
  uint64_t cycles_since_start_ = 0;
  int64_t overruns_[8] = {};  // QPC of the latest over-budget calls, ring
  int overrun_next_ = 0;
  LiveCounters current_;

  std::atomic<Pipeline*> pending_{nullptr};  // worker stores, callback takes
  std::atomic<Pipeline*> retired_{nullptr};  // callback stores, worker deletes
  // Format announced by STARTING without a matching pipeline: sample rate << 32 | block samples.
  std::atomic<uint64_t> wanted_format_{0};

  // Worker thread.
  Pipeline* newest_ = nullptr;  // built last; never retired while newest
  uint32_t pipelines_built_ = 0;

  vmec::SpscRing<TrackerBlock> tracker_ring_;
  vmec::Seqlock<LiveCounters> counters_;
  vmec::Seqlock<vmec::AecStats> aec_stats_;
  std::atomic<int> newest_latency_{0};
  std::atomic<int> newest_engine_delay_{0};
  std::atomic<int> newest_ns_delay_{-1};
};

}  // namespace live
