#pragma once

#include "auto_delay.h"
#include "delay_tracker.h"
#include "live_aec.h"
#include "resync_detector.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace live {

// What the tracker reports, as of its last analysed window.
struct TrackerView {
  bool enabled = false;
  double seconds = 0.0;
  int accepted = 0, rejected = 0;
  std::optional<double> last, level, calibrated, min, max;
  std::optional<int> suggested;
  std::vector<DelayTracker::Jump> jumps;
};

// A run of exact-zero mic blocks VoiceMeeter inserted (vmec::ResyncDetector, 2-5 blocks).
struct Resync {
  double audio_seconds;  // position in the pipeline's stream
  int samples;
};

// vm_aec's worker thread, every 5 ms: LiveAec::service(), then the blocks of the tracker ring:
// - the delay tracker, and with an auto stream delay the controller that sets LiveAec's delay and
//   filter length from it;
// - mic resyncs;
// - seconds with the reference above -60 dBFS.
class Worker {
 public:
  Worker(LiveAec& live, bool track) : live_(live), track_(track) { view_.enabled = track; }
  ~Worker() { stop(); }
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  void start();
  void stop();

  // Any thread.
  TrackerView view();
  // Learn from `state` on, for another device pair or at the start; nullopt: stop learning and
  // leave LiveAec's delay and filter length to the caller.
  void use_state(const std::optional<DelayState>& state);
  // The controller's state as of the last analysed window; nullopt while not learning.
  std::optional<DelayState> auto_state();
  std::vector<AutoDelay::Change> take_changes();
  std::vector<Resync> take_resyncs();
  uint64_t reference_seconds() const { return reference_seconds_.load(std::memory_order_relaxed); }

 private:
  void run();
  void take_pending_state();
  // Returns whether the tracker's window counts changed.
  bool add(const TrackerBlock& block);
  void publish();

  LiveAec& live_;
  const bool track_;
  std::thread thread_;
  std::atomic<bool> stop_{false};

  std::unique_ptr<DelayTracker> tracker_;
  int tracker_rate_ = 0;
  uint32_t pipeline_ = 0;
  uint64_t next_position_ = 0;
  std::unique_ptr<AutoDelay> auto_;
  std::unique_ptr<vmec::ResyncDetector> resyncs_;
  double reference_energy_ = 0.0;
  int reference_samples_ = 0;
  std::atomic<uint64_t> reference_seconds_{0};

  std::mutex mutex_;
  TrackerView view_;
  std::optional<std::optional<DelayState>> pending_state_;
  std::optional<DelayState> auto_state_;
  std::vector<AutoDelay::Change> changes_;
  std::vector<Resync> resync_list_;
};

}  // namespace live
