// NoiseSuppressor on a synthetic voice in white noise at 48 kHz, per engine and level.
//
// - Delay: the lag that best aligns the output with the input over the voiced part is within one
//   sample of delay_samples() (RNNoise's input high-pass moves the peak one sample early).
// - None for engine off, nor at 44.1 kHz.
// - Suppression: the noise-only second drops by at least 6 dB; the voiced part keeps its level
//   within 3 dB.

#include "noise_suppressor.h"
#include "test_signals.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

using namespace test_signals;

constexpr int kFrame = kSampleRate / 100;

// A harmonic voice with a gliding pitch (100-250 Hz, so lags of a period do not align), harmonics
// to 4 kHz falling 6 dB per octave, and a syllable-rate envelope, at -20 dBFS RMS.
std::vector<float> voice(size_t samples) {
  std::vector<double> x(samples);
  double phase = 0.0, energy = 0.0;
  for (size_t n = 0; n < samples; ++n) {
    const double t = static_cast<double>(n) / kSampleRate;
    const double f0 = 175.0 + 75.0 * std::sin(2.0 * kPi * 0.7 * t);
    phase += 2.0 * kPi * f0 / kSampleRate;
    double v = 0.0;
    for (int h = 1; h * f0 < 4000.0; ++h) v += std::sin(h * phase) / h;
    const double s = std::sin(kPi * 3.0 * t);
    x[n] = v * (0.2 + 0.8 * s * s);
    energy += x[n] * x[n];
  }
  const double scale = db_to_gain(-20.0) / std::sqrt(energy / samples);
  std::vector<float> out(samples);
  for (size_t n = 0; n < samples; ++n) out[n] = static_cast<float>(x[n] * scale);
  return out;
}

double power(const std::vector<float>& x, size_t begin, size_t end) {
  double e = 0.0;
  for (size_t n = begin; n < end; ++n) e += double(x[n]) * x[n];
  return e / (end - begin);
}

bool check(const vmec::NsSettings& settings) {
  const size_t noise_only = 2 * kSampleRate, total = 6 * kSampleRate;
  const std::vector<float> v = voice(total - noise_only);
  Xorshift32 rng(5);
  std::vector<float> in(total);
  const double noise_gain = db_to_gain(-50.0) * std::sqrt(3.0);  // uniform: RMS = 1/sqrt(3)
  for (size_t n = 0; n < total; ++n)
    in[n] = static_cast<float>(noise_gain * rng.next()) + (n >= noise_only ? v[n - noise_only] : 0.0f);

  std::unique_ptr<vmec::NoiseSuppressor> ns = vmec::NoiseSuppressor::create(settings, kSampleRate);
  std::vector<float> out = in;
  for (size_t at = 0; at + kFrame <= total; at += kFrame) ns->process(out.data() + at);

  const int delay = ns->delay_samples();
  int best = 0;
  double best_value = -1e300;
  for (int lag = 0; lag <= 4 * kFrame; ++lag) {
    double c = 0.0;
    for (size_t n = noise_only + kSampleRate; n + lag < total; ++n) c += double(in[n]) * out[n + lag];
    if (c > best_value) {
      best_value = c;
      best = lag;
    }
  }
  // The last of the noise-only part, after adapting; the voiced part, aligned.
  const double noise_db = ratio_db(power(out, kSampleRate + delay, noise_only),
                                   power(in, kSampleRate, noise_only - delay));
  const double voice_db = ratio_db(power(out, noise_only + kSampleRate + delay, total),
                                   power(in, noise_only + kSampleRate, total - delay));
  std::printf("%s %s: delay %d samples (measured %d), noise %.1f dB, voice %.1f dB\n",
              vmec::ns_engine_name(settings.engine),
              settings.engine == vmec::NsEngine::kWebRtc ? vmec::ns_level_name(settings.level) : "",
              delay,
              best, noise_db, voice_db);
  return std::abs(best - delay) <= 1 && noise_db <= -6.0 && voice_db >= -3.0 && voice_db <= 1.0;
}

}  // namespace

int main() {
  bool pass = true;
  for (vmec::NsLevel level : {vmec::NsLevel::kLow, vmec::NsLevel::kModerate, vmec::NsLevel::kHigh,
                              vmec::NsLevel::kVeryHigh})
    pass = check({vmec::NsEngine::kWebRtc, level}) && pass;
  pass = check({vmec::NsEngine::kRnnoise, vmec::NsLevel::kModerate}) && pass;
  const bool off_ok = vmec::NoiseSuppressor::create({}, kSampleRate) == nullptr &&
                      vmec::NoiseSuppressor::create({vmec::NsEngine::kWebRtc, {}}, 44100) == nullptr &&
                      vmec::NoiseSuppressor::create({vmec::NsEngine::kRnnoise, {}}, 44100) == nullptr;
  std::printf("off, and either engine at 44.1 kHz: %s\n", off_ok ? "none" : "created");
  pass = pass && off_ok;
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
