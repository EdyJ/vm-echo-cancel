#pragma once

#include "api/audio/echo_canceller3_config.h"
#include "api/audio/echo_control.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace vmec {

// Creates EchoCanceller3 instances with a given configuration, for
// AudioProcessingBuilder::SetEchoControlFactory. webrtc-audio-processing 2.1 installs no factory of
// its own, so APM's built-in path always uses the default EchoCanceller3Config.
//
// Each instance is wrapped in a forwarding EchoControl that registers with the factory while it
// is the newest one alive, so the echo path calls below reach only the instance APM uses now.
class Aec3Factory final : public webrtc::EchoControlFactory {
 public:
  // `multichannel_config`, when set, replaces `config` while the reference carries stereo content.
  explicit Aec3Factory(const webrtc::EchoCanceller3Config& config,
                       const std::optional<webrtc::EchoCanceller3Config>& multichannel_config =
                           std::nullopt);

  std::unique_ptr<webrtc::EchoControl> Create(int sample_rate_hz, int num_render_channels,
                                              int num_capture_channels) override;

  // AEC3's own multichannel variant, as used by APM's setup-specific defaults.
  static webrtc::EchoCanceller3Config default_multichannel_config();

  // Echo path operations on the registered instance, from the thread that runs APM's capture
  // processing; each returns false when no instance is registered. `block` counts AEC3's 4 ms
  // capture blocks from 0 since that instance was created; an operation scheduled for a block
  // already processed applies before the next one. Real-time safe.
  //
  // Copies the adaptive filters before capture block `block`; replaces a pending snapshot.
  bool schedule_filter_snapshot(uint64_t block);
  // Delays the echo path model by `num_blocks` whole blocks before capture block `block`, for a
  // capture signal delayed by as many blocks. With `restore_filters`, the adaptive filters first
  // return to the snapshot; with `shift_filter_analysis`, AEC3's filter analysis moves along.
  // Replaces a pending shift.
  bool schedule_echo_path_shift(uint64_t block, int num_blocks, bool restore_filters,
                                bool shift_filter_analysis);

  // Experiment instrumentation: the snapshots and shifts the registered instance applied.
  struct EchoPathOperation {
    enum class Kind { kSnapshot, kShift, kRestoreAndShift };
    Kind kind;
    uint64_t scheduled_block;
    uint64_t applied_block;
    int num_blocks;
    // Mean square of the capture blocks just before and after it (band 0, 16-bit units).
    float previous_block_power;
    float next_block_power;
  };
  // Copies up to `max` of the latest records into `out`; returns how many the registered instance
  // applied in total, 0 without one.
  size_t echo_path_operations(EchoPathOperation* out, size_t max) const;

 private:
  class Instance;

  const webrtc::EchoCanceller3Config config_;
  const std::optional<webrtc::EchoCanceller3Config> multichannel_config_;
  Instance* registered_ = nullptr;
};

}  // namespace vmec
