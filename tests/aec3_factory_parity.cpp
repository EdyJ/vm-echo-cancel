// Aec3Factory parity: AEC3 built by our factory with the default EchoCanceller3Config and AEC3's
// default multichannel config (what APM's built-in path passes) must give the same output as APM's
// built-in AEC3, sample for sample. A mismatch means aec3_factory.cpp sees
// different class layouts or defines than the Meson build of the library.
//
// Signal (12 s, 10 ms frames, 48 kHz, mono mic, stereo reference): far-end only for 8 s, then
// double-talk for 4 s. The echo is the reference mix delayed 50 ms and attenuated 10 dB. Two
// cases: identical L/R reference, and partly decorrelated L/R.

#include "aec3_factory.h"
#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"
#include "test_signals.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace test_signals;

constexpr int kFrameSamples = kSampleRate / 100;
constexpr int kFarEndFrames = 800;
constexpr int kTotalFrames = 1200;
constexpr int kEchoDelaySamples = kSampleRate * 50 / 1000;
constexpr double kEchoGainDb = -10.0;
constexpr double kMinEchoReductionDb = 10.0;

struct Signals {
  std::vector<float> left, right, mic;
};

Signals make_signals(bool decorrelated) {
  const size_t total = static_cast<size_t>(kTotalFrames) * kFrameSamples;
  const size_t near_start = static_cast<size_t>(kFarEndFrames) * kFrameSamples;
  Signals s;
  s.left = speech_like(total, 1, 4.0, -20.0);
  s.right = s.left;
  if (decorrelated) {
    const std::vector<float> other = speech_like(total, 3, 5.0, -20.0);
    for (size_t n = 0; n < total; ++n) s.right[n] = 0.6f * s.left[n] + 0.8f * other[n];
  }
  const std::vector<float> near_end = speech_like(total - near_start, 2, 3.0, -25.0);
  const double echo_gain = db_to_gain(kEchoGainDb);
  s.mic.assign(total, 0.0f);
  for (size_t n = kEchoDelaySamples; n < total; ++n) {
    const size_t k = n - kEchoDelaySamples;
    s.mic[n] = static_cast<float>(echo_gain * 0.5 * (s.left[k] + s.right[k]));
  }
  for (size_t n = near_start; n < total; ++n) s.mic[n] += near_end[n - near_start];
  return s;
}

rtc::scoped_refptr<webrtc::AudioProcessing> make_apm(bool use_factory) {
  webrtc::AudioProcessingBuilder builder;
  if (use_factory)
    builder.SetEchoControlFactory(
        std::make_unique<vmec::Aec3Factory>(webrtc::EchoCanceller3Config(),
                                            vmec::Aec3Factory::default_multichannel_config()));
  rtc::scoped_refptr<webrtc::AudioProcessing> apm = builder.Create();
  webrtc::AudioProcessing::Config config;
  config.echo_canceller.enabled = true;
  config.echo_canceller.mobile_mode = false;
  config.pipeline.multi_channel_render = true;
  apm->ApplyConfig(config);
  return apm;
}

// Runs the signals through `apm`; returns false on an APM error.
bool run(webrtc::AudioProcessing& apm, const Signals& s, std::vector<float>& out) {
  const webrtc::StreamConfig mic_config(kSampleRate, 1);
  const webrtc::StreamConfig ref_config(kSampleRate, 2);
  out.assign(s.mic.size(), 0.0f);
  for (int frame = 0; frame < kTotalFrames; ++frame) {
    const size_t offset = static_cast<size_t>(frame) * kFrameSamples;
    const float* const ref[] = {s.left.data() + offset, s.right.data() + offset};
    const float* const mic[] = {s.mic.data() + offset};
    float* const dest[] = {out.data() + offset};
    if (apm.AnalyzeReverseStream(ref, ref_config) != 0 ||
        apm.ProcessStream(mic, mic_config, mic_config, dest) != 0) {
      std::printf("FAIL: APM error at frame %d\n", frame);
      return false;
    }
  }
  return true;
}

bool check_case(bool decorrelated) {
  const char* name = decorrelated ? "decorrelated L/R" : "identical L/R";
  const Signals s = make_signals(decorrelated);
  std::vector<float> builtin, factory;
  if (!run(*make_apm(false), s, builtin) || !run(*make_apm(true), s, factory)) return false;

  size_t mismatches = 0, first = 0;
  for (size_t n = 0; n < builtin.size(); ++n) {
    if (std::memcmp(&builtin[n], &factory[n], sizeof(float)) != 0 && mismatches++ == 0) first = n;
  }

  // The comparison only means something if AEC3 is active on both paths.
  const size_t begin = static_cast<size_t>(200) * kFrameSamples;
  const size_t end = static_cast<size_t>(kFarEndFrames) * kFrameSamples;
  double in = 0, out = 0;
  for (size_t n = begin; n < end; ++n) {
    in += double(s.mic[n]) * s.mic[n];
    out += double(factory[n]) * factory[n];
  }
  const double reduction_db = ratio_db(in, out);

  std::printf("%-17s mismatching samples: %zu", name, mismatches);
  if (mismatches) std::printf(" (first at %zu)", first);
  std::printf(", echo reduction %.2f dB\n", reduction_db);
  return mismatches == 0 && reduction_db >= kMinEchoReductionDb;
}

}  // namespace

int main() {
  const bool identical_ok = check_case(false);
  const bool decorrelated_ok = check_case(true);
  const bool pass = identical_ok && decorrelated_ok;
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
