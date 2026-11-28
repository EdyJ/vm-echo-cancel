#include "aec3_factory.h"

#include "modules/audio_processing/aec3/echo_canceller3.h"

namespace vmec {

Aec3Factory::Aec3Factory(const webrtc::EchoCanceller3Config& config,
                         const std::optional<webrtc::EchoCanceller3Config>& multichannel_config)
    : config_(config), multichannel_config_(multichannel_config) {}

std::unique_ptr<webrtc::EchoControl> Aec3Factory::Create(int sample_rate_hz,
                                                         int num_render_channels,
                                                         int num_capture_channels) {
  return std::make_unique<webrtc::EchoCanceller3>(config_, multichannel_config_, sample_rate_hz,
                                                  static_cast<size_t>(num_render_channels),
                                                  static_cast<size_t>(num_capture_channels));
}

webrtc::EchoCanceller3Config Aec3Factory::default_multichannel_config() {
  return webrtc::EchoCanceller3::CreateDefaultMultichannelConfig();
}

}  // namespace vmec
