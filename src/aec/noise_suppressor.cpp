#include "noise_suppressor.h"

#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"
#include "rnnoise.h"

#include <algorithm>

namespace vmec {
namespace {

// APM with only its noise suppressor, kept apart from the AEC3 engine so that switching it on or
// off never touches AEC3.
class WebRtcNs final : public NoiseSuppressor {
 public:
  WebRtcNs(NsLevel level, int sample_rate) : config_(sample_rate, 1) {
    apm_ = webrtc::AudioProcessingBuilder().Create();
    webrtc::AudioProcessing::Config config;
    config.noise_suppression.enabled = true;
    switch (level) {
      case NsLevel::kLow: config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kLow; break;
      case NsLevel::kModerate: config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kModerate; break;
      case NsLevel::kHigh: config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kHigh; break;
      case NsLevel::kVeryHigh: config.noise_suppression.level = webrtc::AudioProcessing::Config::NoiseSuppression::kVeryHigh; break;
    }
    apm_->ApplyConfig(config);
    apm_->Initialize({{config_, config_, config_, config_}});
  }

  int delay_samples() const override { return kDelay; }

  void process(float* frame) override {
    const float* const in[] = {frame};
    float* const out[] = {frame};
    apm_->ProcessStream(in, config_, config_, out);
  }

 private:
  // At 48 kHz: the three-band filter bank and the suppressor's 96-sample overlap at 16 kHz.
  static constexpr int kDelay = 333;
  rtc::scoped_refptr<webrtc::AudioProcessing> apm_;
  webrtc::StreamConfig config_;
};

// RNNoise works on 480-sample frames at 48 kHz, in the 16-bit sample range.
class Rnnoise final : public NoiseSuppressor {
 public:
  static constexpr int kFrame = 480;

  Rnnoise() : state_(rnnoise_create(nullptr)) {}
  ~Rnnoise() override { rnnoise_destroy(state_); }

  int delay_samples() const override { return kDelay; }

  void process(float* frame) override {
    for (int i = 0; i < kFrame; ++i) buffer_[i] = frame[i] * 32768.0f;
    rnnoise_process_frame(state_, buffer_, buffer_);
    for (int i = 0; i < kFrame; ++i) frame[i] = buffer_[i] * (1.0f / 32768.0f);
  }

 private:
  // The 960-sample analysis window, and the gains applied to the previous frame.
  static constexpr int kDelay = 960;
  DenoiseState* state_;
  float buffer_[kFrame];
};

}  // namespace

const char* ns_engine_name(NsEngine engine) {
  switch (engine) {
    case NsEngine::kWebRtc: return "webrtc";
    case NsEngine::kRnnoise: return "rnnoise";
    default: return "off";
  }
}

const char* ns_level_name(NsLevel level) {
  switch (level) {
    case NsLevel::kLow: return "low";
    case NsLevel::kHigh: return "high";
    case NsLevel::kVeryHigh: return "very_high";
    default: return "moderate";
  }
}

bool parse_ns_engine(const std::string& text, NsEngine& engine) {
  for (NsEngine e : {NsEngine::kOff, NsEngine::kWebRtc, NsEngine::kRnnoise})
    if (text == ns_engine_name(e)) {
      engine = e;
      return true;
    }
  return false;
}

bool parse_ns_level(const std::string& text, NsLevel& level) {
  for (NsLevel l : {NsLevel::kLow, NsLevel::kModerate, NsLevel::kHigh, NsLevel::kVeryHigh})
    if (text == ns_level_name(l)) {
      level = l;
      return true;
    }
  return false;
}

std::unique_ptr<NoiseSuppressor> NoiseSuppressor::create(const NsSettings& settings,
                                                         int sample_rate) {
  if (sample_rate != 48000) return nullptr;
  switch (settings.engine) {
    case NsEngine::kWebRtc: return std::make_unique<WebRtcNs>(settings.level, sample_rate);
    case NsEngine::kRnnoise: return std::make_unique<Rnnoise>();
    default: return nullptr;
  }
}

}  // namespace vmec
