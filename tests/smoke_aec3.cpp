// AEC3 smoke test on synthetic 10 ms frames at 48 kHz: mono mic, stereo reference.
//
// Phase 1, echo only (10 s): the reference is a speech-like noise band, identical on L and R, and
//   the mic is that reference delayed 50 ms and attenuated 10 dB. After a 2 s convergence window
//   the echo must drop by at least 10 dB.
// Phase 2, near-end only (4 s): the reference is silent and the mic carries an independent
//   speech-like signal. After 0.5 s for the echo tail, it must pass within 1 dB.

#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr int kSampleRate = 48000;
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

constexpr double kPi = 3.14159265358979323846;

double db_to_gain(double db) { return std::pow(10.0, db / 20.0); }

class Xorshift32 {
 public:
  explicit Xorshift32(uint32_t seed) : state_(seed) {}
  // Uniform in [-1, 1).
  double next() {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return state_ / 2147483648.0 - 1.0;
  }

 private:
  uint32_t state_;
};

// RBJ cookbook biquad, Butterworth Q.
class Biquad {
 public:
  static Biquad highpass(double cutoff_hz) { return Biquad(cutoff_hz, true); }
  static Biquad lowpass(double cutoff_hz) { return Biquad(cutoff_hz, false); }

  double process(double x) {
    const double y = b0_ * x + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
    x2_ = x1_;
    x1_ = x;
    y2_ = y1_;
    y1_ = y;
    return y;
  }

 private:
  Biquad(double cutoff_hz, bool highpass) {
    const double w0 = 2.0 * kPi * cutoff_hz / kSampleRate;
    const double alpha = std::sin(w0) / (2.0 * std::sqrt(0.5));
    const double cosw = std::cos(w0);
    const double a0 = 1.0 + alpha;
    const double b1 = highpass ? -(1.0 + cosw) : 1.0 - cosw;
    const double b0 = highpass ? (1.0 + cosw) / 2.0 : (1.0 - cosw) / 2.0;
    b0_ = b0 / a0;
    b1_ = b1 / a0;
    b2_ = b0 / a0;
    a1_ = -2.0 * cosw / a0;
    a2_ = (1.0 - alpha) / a0;
  }

  double b0_, b1_, b2_, a1_, a2_;
  double x1_ = 0, x2_ = 0, y1_ = 0, y2_ = 0;
};

// White noise band-limited to 200-4000 Hz with a syllable-rate envelope, scaled to `rms_dbfs`.
std::vector<float> speech_like(size_t samples, uint32_t seed, double syllable_hz, double rms_dbfs) {
  Xorshift32 rng(seed);
  Biquad hp1 = Biquad::highpass(200.0), hp2 = Biquad::highpass(200.0);
  Biquad lp1 = Biquad::lowpass(4000.0), lp2 = Biquad::lowpass(4000.0);
  std::vector<double> signal(samples);
  double energy = 0.0;
  for (size_t n = 0; n < samples; ++n) {
    const double band = lp2.process(lp1.process(hp2.process(hp1.process(rng.next()))));
    const double s = std::sin(kPi * syllable_hz * n / kSampleRate);
    signal[n] = band * (0.1 + 0.9 * s * s);
    energy += signal[n] * signal[n];
  }
  const double scale = db_to_gain(rms_dbfs) / std::sqrt(energy / samples);
  std::vector<float> out(samples);
  for (size_t n = 0; n < samples; ++n) out[n] = static_cast<float>(signal[n] * scale);
  return out;
}

double ratio_db(double numerator, double denominator) {
  return 10.0 * std::log10(numerator / denominator);
}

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
