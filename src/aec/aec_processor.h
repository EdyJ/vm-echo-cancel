#pragma once

#include "aec3_factory.h"
#include "noise_suppressor.h"
#include "seqlock.h"

#include "api/audio/echo_canceller3_config.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace webrtc {
class AudioProcessing;
}

namespace vmec {

struct AecSettings {
  bool enabled = true;  // false: frames pass through unprocessed, with the same latency
  int sample_rate = 48000;
  int block_samples = 192;  // samples per process() call
  // 2: always processed as stereo (AEC3's stereo-content detection is off, since switching
  // allocates). 1: AEC3 gets the average of the reference L and R.
  int ref_channels = 2;
  bool high_pass = true;    // APM's capture high-pass filter
  bool export_linear = false;
  int stats_interval_frames = 10;
  // Whether the live path calls request_reset() when callbacks resume after a pause.
  bool reset_after_pause = true;
  // Echo delay in ms between the reference as given and the mic, reported to APM before every
  // frame (set_stream_delay_ms); -1: not reported. AEC3 aligns to it instead of estimating the delay
  // when aec3.delay.use_external_delay_estimator is set. See AecProcessor::set_stream_delay_ms().
  int stream_delay_ms = -1;
  webrtc::EchoCanceller3Config aec3;
  // Used instead of `aec3` when ref_channels is 2; unset: `aec3` in both cases.
  std::optional<webrtc::EchoCanceller3Config> aec3_multichannel =
      Aec3Factory::default_multichannel_config();
  // After AEC3, at 48 kHz only; switched on and off with AecProcessor::set_ns_enabled().
  NsSettings ns;
};

// The M2 tuning on the reference machine (C270 on strip 1, X4 on A1), with M3's delay margin: AEC3
// aligned to a fixed 44 ms echo delay instead of its own estimate, a 21-block (84 ms) adaptive
// filter, a more transparent suppressor in double-talk, and no reset after a pause. AEC3 applies
// `stream_delay_ms` in whole 4 ms blocks, rounding down. It must sit below the shortest echo delay
// of the setup (here 48.6 ms with the live reference delay, one block of margin), and the filter
// must reach past the longest one plus the room's echo tail (128 ms here).
AecSettings recommended_aec_settings();

// The refined filter length, in 4 ms blocks, of the AEC3 configuration `settings` uses for its
// reference channel count.
int configured_filter_blocks(const AecSettings& settings);
// Sets the refined and coarse filters and their initial phases to `blocks` in both AEC3
// configurations.
void set_filter_blocks(AecSettings& settings, int blocks);
// Sets the echo to near-end power ratio below which AEC3 takes the near end as dominant and relaxes
// its suppressor, in both AEC3 configurations.
void set_nearend_threshold(AecSettings& settings, float threshold);

// The delay the engines add on top of AecProcessor::latency_samples(), in samples: APM's own
// (AEC3's block framing and band splitting), measured as the lag that best aligns the output with
// the input for white noise at the mic and a silent reference, plus the noise suppressor's. Builds
// and runs a processor with `settings`; not real-time safe.
int measure_engine_delay(const AecSettings& settings);

// Published by the audio thread every `stats_interval_frames` frames and after each reset. The
// AEC3 metrics are NaN (delay -1) until AEC3 reports them.
struct AecStats {
  uint64_t frames = 0;  // 10 ms frames processed
  uint64_t resets = 0;  // resets applied
  uint64_t reconfigurations = 0;  // engines swapped in for another filter length
  int32_t filter_blocks = 0;      // of the active engine
  uint64_t apm_errors = 0;
  double erl_db = std::numeric_limits<double>::quiet_NaN();
  double erle_db = std::numeric_limits<double>::quiet_NaN();
  double divergent_filter_fraction = std::numeric_limits<double>::quiet_NaN();
  int32_t delay_ms = -1;
};

// One processed frame, for offline analysis.
struct AecFrame {
  uint64_t index;
  const float* mic;      // mono input, frame_samples()
  const float* out;      // frame_samples()
  // AEC3's output before noise suppression, delayed by the suppressor's delay so that it lines up
  // with `out`; `out` itself without a suppressor.
  const float* aec_out;
  const float* linear;  // linear filter output, 0-8 kHz at 16 kHz, kLinearSamples; or nullptr
};

class AecFrameTap {
 public:
  // Called on the audio thread inside process(), after the frame and its stats.
  virtual void on_frame(const AecFrame& frame) = 0;

 protected:
  ~AecFrameTap() = default;
};

// Runs AEC3 on VoiceMeeter-sized blocks: stereo mic in (averaged to mono), stereo reference in,
// stereo out (the processed mono on both channels). A FIFO regroups blocks into AEC3's 10 ms frames
// and delays the output by latency_samples(). The reference is used as given: the caller aligns
// it with the mic as the live engine would. With AecSettings::ns, a noise suppressor runs on AEC3's
// output; switched off, AEC3's output is delayed by the suppressor's delay instead, so switching
// never shifts the output in time.
//
// process() is real-time safe: no allocation, lock or wait. A reset swaps in a standby engine
// built by service() on a worker thread, which also destroys the engine the swap retired. A new
// filter length works the same way: service() builds the standby with it, and the swap applies the
// stream delay that goes with it.
class AecProcessor {
 public:
  static constexpr int kChannels = 2;
  static constexpr int kLinearSamples = 160;

  // Builds the active and the standby engine. Not real-time safe.
  explicit AecProcessor(const AecSettings& settings);
  ~AecProcessor();
  AecProcessor(const AecProcessor&) = delete;
  AecProcessor& operator=(const AecProcessor&) = delete;

  const AecSettings& settings() const { return settings_; }
  int frame_samples() const { return frame_samples_; }
  // The smallest delay that never underruns for block_samples: the frame length minus
  // gcd(frame length, block_samples). 384 for 192-sample blocks at 48 kHz.
  int latency_samples() const { return latency_samples_; }

  // Audio thread. `mic`, `ref` and `out` hold kChannels planes of block_samples samples each;
  // `out` may alias `mic`.
  void process(const float* const* mic, const float* const* ref, float* const* out);

  // Any thread. The next frame starts on a fresh engine, as soon as service() has one ready;
  // requests made before that are merged.
  void request_reset();

  // Worker thread. Destroys a retired engine and builds the standby; returns whether it did either.
  bool service();

  // Any thread. Replaces AecSettings::stream_delay_ms from the next frame on; while a filter length
  // change is pending, from the swap on.
  void set_stream_delay_ms(int delay_ms) {
    stream_delay_ms_.store(delay_ms, std::memory_order_release);
  }

  // Any thread. Moves to an engine whose adaptive filters (refined, coarse and their initial
  // phases) are `filter_blocks` long, aligned to `stream_delay_ms`: the active engine keeps running
  // with its delay until service() has built the standby, and the swap restarts adaptation.
  void reconfigure(int filter_blocks, int stream_delay_ms) {
    filter_blocks_.store(filter_blocks, std::memory_order_relaxed);
    stream_delay_ms_.store(stream_delay_ms, std::memory_order_release);
  }
  // The filter length last requested; the settings' own until then.
  int filter_blocks() const { return filter_blocks_.load(std::memory_order_relaxed); }

  // Whether AecSettings::ns built a suppressor (not for engine off, nor away from 48 kHz).
  bool has_ns() const { return ns_ != nullptr; }
  // The suppressor's delay, included in measure_engine_delay(); 0 without one.
  int ns_delay_samples() const { return ns_ ? ns_->delay_samples() : 0; }
  // Any thread. On by default; applies from the next frame. The suppressor keeps running while off.
  void set_ns_enabled(bool enabled) { ns_enabled_.store(enabled, std::memory_order_relaxed); }
  bool ns_enabled() const { return ns_enabled_.load(std::memory_order_relaxed); }

  // Any thread.
  AecStats stats() const { return stats_.load(); }

  // Set before processing starts; nullptr disables.
  void set_frame_tap(AecFrameTap* tap) { tap_ = tap; }

 private:
  struct Engine;

  static Engine* make_engine(const AecSettings& settings, int filter_blocks);
  void process_frame();
  // Runs one frame through AEC3; returns whether linear_ holds its linear output.
  bool run_engine(Engine& engine);
  // Swaps in the standby for a reset or a new filter length.
  void apply_pending_swap(int filter_blocks);
  void update_stats();

  const AecSettings settings_;
  const int frame_samples_;
  const int latency_samples_;

  Engine* active_ = nullptr;                // audio thread
  std::atomic<Engine*> standby_{nullptr};   // worker stores, audio thread takes
  std::atomic<Engine*> retired_{nullptr};   // audio thread stores, worker takes
  std::atomic<uint64_t> reset_requests_{0};
  uint64_t reset_requests_seen_ = 0;
  std::atomic<int> stream_delay_ms_;
  std::atomic<int> filter_blocks_;

  // Input FIFO: one partial frame.
  std::vector<float> in_mic_;
  std::vector<float> in_ref_[kChannels];
  int in_fill_ = 0;

  // Output FIFO: ring of processed samples, primed with latency_samples() zeros.
  std::vector<float> out_ring_;
  size_t out_read_ = 0;
  size_t out_write_ = 0;

  std::vector<float> frame_out_;
  std::array<float, kLinearSamples> linear_{};

  std::unique_ptr<NoiseSuppressor> ns_;
  std::atomic<bool> ns_enabled_{true};
  // AEC3's output delayed by the suppressor's delay: the newest frame at the end.
  std::vector<float> ns_dry_line_;
  std::vector<float> ns_dry_;  // one frame

  AecStats current_;
  Seqlock<AecStats> stats_;
  AecFrameTap* tap_ = nullptr;
};

}  // namespace vmec
