#include "aec3_factory.h"

#include "modules/audio_processing/aec3/echo_canceller3.h"

#include <algorithm>

namespace vmec {

// Owns one EchoCanceller3 and forwards APM's calls to it. Registered with the factory from
// construction until destruction, unless a newer instance has replaced it: APM builds the new
// echo controller before it destroys the old one.
class Aec3Factory::Instance final : public webrtc::EchoControl {
 public:
  Instance(Aec3Factory& factory, std::unique_ptr<webrtc::EchoCanceller3> aec3)
      : factory_(factory), aec3_(std::move(aec3)) {
    factory_.registered_ = this;
  }
  ~Instance() override {
    if (factory_.registered_ == this) factory_.registered_ = nullptr;
  }
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;

  webrtc::EchoCanceller3& aec3() { return *aec3_; }
  const webrtc::EchoCanceller3& aec3() const { return *aec3_; }

  void AnalyzeRender(webrtc::AudioBuffer* render) override { aec3_->AnalyzeRender(render); }
  void AnalyzeCapture(webrtc::AudioBuffer* capture) override { aec3_->AnalyzeCapture(capture); }
  void ProcessCapture(webrtc::AudioBuffer* capture, bool level_change) override {
    aec3_->ProcessCapture(capture, level_change);
  }
  void ProcessCapture(webrtc::AudioBuffer* capture, webrtc::AudioBuffer* linear_output,
                      bool level_change) override {
    aec3_->ProcessCapture(capture, linear_output, level_change);
  }
  Metrics GetMetrics() const override { return aec3_->GetMetrics(); }
  void SetAudioBufferDelay(int delay_ms) override { aec3_->SetAudioBufferDelay(delay_ms); }
  void SetCaptureOutputUsage(bool capture_output_used) override {
    aec3_->SetCaptureOutputUsage(capture_output_used);
  }
  bool ActiveProcessing() const override { return aec3_->ActiveProcessing(); }

 private:
  Aec3Factory& factory_;
  const std::unique_ptr<webrtc::EchoCanceller3> aec3_;
};

Aec3Factory::Aec3Factory(const webrtc::EchoCanceller3Config& config,
                         const std::optional<webrtc::EchoCanceller3Config>& multichannel_config)
    : config_(config), multichannel_config_(multichannel_config) {}

std::unique_ptr<webrtc::EchoControl> Aec3Factory::Create(int sample_rate_hz,
                                                         int num_render_channels,
                                                         int num_capture_channels) {
  return std::make_unique<Instance>(
      *this, std::make_unique<webrtc::EchoCanceller3>(config_, multichannel_config_, sample_rate_hz,
                                                      static_cast<size_t>(num_render_channels),
                                                      static_cast<size_t>(num_capture_channels)));
}

webrtc::EchoCanceller3Config Aec3Factory::default_multichannel_config() {
  return webrtc::EchoCanceller3::CreateDefaultMultichannelConfig();
}

bool Aec3Factory::schedule_filter_snapshot(uint64_t block) {
  if (registered_ == nullptr) return false;
  registered_->aec3().ScheduleFilterSnapshot(static_cast<size_t>(block));
  return true;
}

bool Aec3Factory::schedule_echo_path_shift(uint64_t block, int num_blocks, bool restore_filters,
                                           bool shift_filter_analysis) {
  if (registered_ == nullptr || num_blocks <= 0) return false;
  registered_->aec3().ScheduleEchoPathShift(static_cast<size_t>(block),
                                            static_cast<size_t>(num_blocks), restore_filters,
                                            shift_filter_analysis);
  return true;
}

size_t Aec3Factory::echo_path_operations(EchoPathOperation* out, size_t max) const {
  if (registered_ == nullptr) return 0;
  using Record = webrtc::BlockProcessor::EchoPathOperation;
  constexpr size_t kChunk = 16;
  Record records[kChunk];
  const size_t n = std::min(max, kChunk);
  const size_t total = registered_->aec3().EchoPathOperations(records, n);
  const size_t copied = std::min(n, total);
  for (size_t i = 0; i < copied; ++i) {
    const Record& r = records[i];
    out[i] = {r.kind == Record::Kind::kSnapshot ? EchoPathOperation::Kind::kSnapshot
              : r.kind == Record::Kind::kShift  ? EchoPathOperation::Kind::kShift
                                                : EchoPathOperation::Kind::kRestoreAndShift,
              r.scheduled_block, r.applied_block, static_cast<int>(r.num_blocks),
              r.previous_block_power, r.next_block_power};
  }
  return total;
}

}  // namespace vmec
