#include "worker.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <utility>

namespace live {
namespace {

constexpr DWORD kWorkerMs = 5;
constexpr int kResyncMinBlocks = 2;
constexpr int kResyncMaxBlocks = 5;
constexpr double kReferencePower = 1e-6;  // mean square, -60 dBFS

}  // namespace

void Worker::start() { thread_ = std::thread([this] { run(); }); }

void Worker::stop() {
  stop_.store(true);
  if (thread_.joinable()) thread_.join();
}

TrackerView Worker::view() {
  std::lock_guard<std::mutex> lock(mutex_);
  return view_;
}

void Worker::use_state(const std::optional<DelayState>& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_state_ = state;
  auto_state_ = state;
}

std::optional<DelayState> Worker::auto_state() {
  std::lock_guard<std::mutex> lock(mutex_);
  return auto_state_;
}

std::vector<AutoDelay::Change> Worker::take_changes() {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::exchange(changes_, {});
}

std::vector<Resync> Worker::take_resyncs() {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::exchange(resync_list_, {});
}

void Worker::run() {
  while (!stop_.load()) {
    take_pending_state();
    live_.service();
    bool analysed = false;
    while (const TrackerBlock* block = live_.tracker_ring().front()) {
      analysed = add(*block) || analysed;
      live_.tracker_ring().pop();
    }
    if (analysed) publish();
    Sleep(kWorkerMs);
  }
}

void Worker::take_pending_state() {
  std::optional<std::optional<DelayState>> state;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    state = std::exchange(pending_state_, std::nullopt);
  }
  if (!state) return;
  if (!*state) {
    auto_.reset();
    return;
  }
  auto_ = std::make_unique<AutoDelay>(**state);
  if (tracker_ != nullptr) auto_->follow(*tracker_);
  live_.set_aec_config(auto_->stream_delay_ms(), auto_->filter_blocks());
}

bool Worker::add(const TrackerBlock& block) {
  const bool gap = block.pipeline != pipeline_ || block.position != next_position_;
  pipeline_ = block.pipeline;
  next_position_ = block.position + block.frames;

  if (resyncs_ == nullptr || gap)
    resyncs_ = std::make_unique<vmec::ResyncDetector>(kResyncMinBlocks, kResyncMaxBlocks);
  const float* const mic[] = {block.mic};
  if (resyncs_->process(mic, 1, block.frames) == vmec::ResyncDetector::Event::kResync) {
    const int samples = resyncs_->run_blocks() * block.frames;
    std::lock_guard<std::mutex> lock(mutex_);
    resync_list_.push_back(
        {static_cast<double>(block.position - samples) / block.sample_rate, samples});
  }

  for (int i = 0; i < block.frames; ++i) reference_energy_ += double(block.ref[i]) * block.ref[i];
  reference_samples_ += block.frames;
  if (reference_samples_ >= block.sample_rate) {
    if (reference_energy_ / reference_samples_ > kReferencePower)
      reference_seconds_.fetch_add(1, std::memory_order_relaxed);
    reference_energy_ = 0.0;
    reference_samples_ = 0;
  }

  if (!track_) return false;
  if (tracker_ == nullptr || block.sample_rate != tracker_rate_) {
    tracker_ = std::make_unique<DelayTracker>(block.sample_rate);
    tracker_rate_ = block.sample_rate;
    if (auto_ != nullptr) auto_->follow(*tracker_);
  } else if (gap) {
    tracker_->restart();
  }
  const int windows = tracker_->accepted_windows() + tracker_->rejected_windows();
  tracker_->add(block.mic, block.ref, block.frames);
  if (auto_ != nullptr) {
    if (const auto change = auto_->observe(*tracker_)) {
      live_.set_aec_config(change->to_ms, change->to_blocks);
      std::lock_guard<std::mutex> lock(mutex_);
      changes_.push_back(*change);
    }
  }
  return tracker_->accepted_windows() + tracker_->rejected_windows() != windows;
}

void Worker::publish() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (auto_ != nullptr && !pending_state_) auto_state_ = auto_->state();
  view_.seconds = tracker_->seconds();
  view_.accepted = tracker_->accepted_windows();
  view_.rejected = tracker_->rejected_windows();
  view_.last = tracker_->last_ms();
  view_.level = tracker_->level_ms();
  view_.calibrated = tracker_->calibrated_ms();
  view_.min = tracker_->min_level_ms();
  view_.max = tracker_->max_level_ms();
  view_.suggested = tracker_->suggested_stream_delay_ms();
  view_.jumps = tracker_->jumps();
}

}  // namespace live
