#pragma once

#include "api/audio/echo_canceller3_config.h"
#include "api/audio/echo_control.h"

#include <memory>
#include <optional>

namespace vmec {

// Creates EchoCanceller3 instances with a given configuration, for
// AudioProcessingBuilder::SetEchoControlFactory. webrtc-audio-processing 2.1 installs no factory of
// its own, so APM's built-in path always uses the default EchoCanceller3Config.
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

 private:
  const webrtc::EchoCanceller3Config config_;
  const std::optional<webrtc::EchoCanceller3Config> multichannel_config_;
};

}  // namespace vmec
