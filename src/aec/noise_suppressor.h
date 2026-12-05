#pragma once

#include <memory>
#include <string>

namespace vmec {

enum class NsEngine { kOff, kWebRtc, kRnnoise };
// WebRTC NS only.
enum class NsLevel { kLow, kModerate, kHigh, kVeryHigh };

struct NsSettings {
  NsEngine engine = NsEngine::kOff;
  NsLevel level = NsLevel::kModerate;
};

// off, webrtc, rnnoise; low, moderate, high, very_high.
const char* ns_engine_name(NsEngine engine);
const char* ns_level_name(NsLevel level);
bool parse_ns_engine(const std::string& text, NsEngine& engine);
bool parse_ns_level(const std::string& text, NsLevel& level);

// Noise suppression on AEC3's output, one 10 ms mono frame at a time. process() is real-time
// safe; the constructor and destructor are not.
class NoiseSuppressor {
 public:
  // nullptr for NsEngine::kOff, or at any sample rate other than 48 kHz.
  static std::unique_ptr<NoiseSuppressor> create(const NsSettings& settings, int sample_rate);

  virtual ~NoiseSuppressor() = default;
  // The output lags the input by this many samples.
  virtual int delay_samples() const = 0;
  // In place: sample_rate / 100 samples, nominally within [-1, 1].
  virtual void process(float* frame) = 0;
};

}  // namespace vmec
