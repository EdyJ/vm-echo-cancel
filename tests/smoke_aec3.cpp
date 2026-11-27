// AEC3 smoke test on synthetic 10 ms frames at 48 kHz: mono mic, stereo reference.
//
// Phase 1, echo only (10 s): the reference is a speech-like noise band, identical on L and R, and
//   the mic is that reference delayed 50 ms and attenuated 10 dB. After a 2 s convergence window
//   the echo must drop by at least 10 dB.
// Phase 2, near-end only (4 s): the reference is silent and the mic carries an independent
//   speech-like signal. After 0.5 s for the echo tail, it must pass within 1 dB.

#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"
#include "test_signals.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using namespace test_signals;

constexpr int kFrameSamples = kSampleRate / 100;
constexpr int kFramesPerSecond = 100;

constexpr int kEchoDelaySamples = kSampleRate * 50 / 1000;
constexpr double kEchoGainDb = -10.0;

constexpr int kEchoFrames = 10 * kFramesPerSecond;
constexpr int kConvergenceFrames = 2 * kFramesPerSecond;
constexpr int kNearEndFrames = 4 * kFramesPerSecond;
constexpr int kNearEndSettleFrames = kFramesPerSecond / 2;
constexpr int kTotalFrames = kEchoFrames + kNearEndFrames;

constexpr double kMinEchoReductionDb = 10.0;
constexpr double kMaxNearEndDeviationDb = 1.0;

}  // namespace

int main() {
  const size_t total = static_cast<size_t>(kTotalFrames) * kFrameSamples;
  const size_t echo_end = static_cast<size_t>(kEchoFrames) * kFrameSamples;

  std::vector<float> reference = speech_like(echo_end, 1, 4.0, -20.0);
  reference.resize(total, 0.0f);
  const std::vector<float> near_end_source = speech_like(total - echo_end, 2, 3.0, -25.0);

  const double echo_gain = db_to_gain(kEchoGainDb);
  std::vector<float> mic(total, 0.0f);
  for (size_t n = kEchoDelaySamples; n < total; ++n)
    mic[n] = static_cast<float>(echo_gain * reference[n - kEchoDelaySamples]);
  for (size_t n = echo_end; n < total; ++n) mic[n] += near_end_source[n - echo_end];

  rtc::scoped_refptr<webrtc::AudioProcessing> apm = webrtc::AudioProcessingBuilder().Create();
  if (!apm) {
    std::printf("FAIL: AudioProcessingBuilder().Create() returned null\n");
    return 1;
  }
  webrtc::AudioProcessing::Config config;
  config.echo_canceller.enabled = true;
  config.echo_canceller.mobile_mode = false;
  config.pipeline.multi_channel_render = true;
  apm->ApplyConfig(config);

  const webrtc::StreamConfig mic_config(kSampleRate, 1);
  const webrtc::StreamConfig reference_config(kSampleRate, 2);

  std::vector<float> ref_left(kFrameSamples), ref_right(kFrameSamples);
  std::vector<float> ref_out_left(kFrameSamples), ref_out_right(kFrameSamples);
  std::vector<float> mic_frame(kFrameSamples), out_frame(kFrameSamples);
  float* const ref_in[] = {ref_left.data(), ref_right.data()};
  float* const ref_out[] = {ref_out_left.data(), ref_out_right.data()};
  float* const mic_in[] = {mic_frame.data()};
  float* const mic_out[] = {out_frame.data()};

  double echo_in = 0, echo_out = 0, near_in = 0, near_out = 0;
  for (int frame = 0; frame < kTotalFrames; ++frame) {
    const size_t offset = static_cast<size_t>(frame) * kFrameSamples;
    for (int i = 0; i < kFrameSamples; ++i) {
      ref_left[i] = ref_right[i] = reference[offset + i];
      mic_frame[i] = mic[offset + i];
    }

    if (int err = apm->ProcessReverseStream(ref_in, reference_config, reference_config, ref_out)) {
      std::printf("FAIL: ProcessReverseStream returned %d at frame %d\n", err, frame);
      return 1;
    }
    if (int err = apm->ProcessStream(mic_in, mic_config, mic_config, mic_out)) {
      std::printf("FAIL: ProcessStream returned %d at frame %d\n", err, frame);
      return 1;
    }

    double in = 0, out = 0;
    for (int i = 0; i < kFrameSamples; ++i) {
      in += double(mic_frame[i]) * mic_frame[i];
      out += double(out_frame[i]) * out_frame[i];
    }
    if (frame >= kConvergenceFrames && frame < kEchoFrames) {
      echo_in += in;
      echo_out += out;
    } else if (frame >= kEchoFrames + kNearEndSettleFrames) {
      near_in += in;
      near_out += out;
    }
  }

  const double echo_reduction_db = ratio_db(echo_in, echo_out);
  const double near_end_gain_db = ratio_db(near_out, near_in);

  std::printf("echo reduction:  %6.2f dB (required >= %.1f dB)\n", echo_reduction_db,
              kMinEchoReductionDb);
  std::printf("near-end gain:   %+6.2f dB (required within +/-%.1f dB)\n", near_end_gain_db,
              kMaxNearEndDeviationDb);

  const bool pass = echo_reduction_db >= kMinEchoReductionDb &&
                    std::fabs(near_end_gain_db) <= kMaxNearEndDeviationDb;
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
