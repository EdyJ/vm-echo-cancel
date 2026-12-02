// The harness's building blocks on synthetic data:
// - fft() against a direct DFT; resample() keeps a 1 kHz tone's frequency and level at 16 and
//   10 kHz; gcc_phat_delay() finds a known delay.
// - stoi(): 1 for identical and for scaled signals, decreasing as noise is added.
// - Json: a sidecar-like document.
// - RecordingSet: a mix, a mic shift, a gap and a recording cut to an interval with a segment,
//   built from small WAV pairs in a temp directory, and a vm_aec recording whose out file is
//   aligned with the mic and whose bypass is read.

#include "clips.h"
#include "dsp.h"
#include "json.h"
#include "stoi.h"
#include "test_signals.h"
#include "wav_writer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace test_signals;
namespace fs = std::filesystem;

bool check(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
  return ok;
}

bool test_fft() {
  const size_t n = 64;
  std::vector<vmec::Complex> x(n);
  for (size_t i = 0; i < n; ++i) x[i] = vmec::Complex(std::sin(0.3 * i), std::cos(1.1 * i));
  std::vector<vmec::Complex> y = x;
  vmec::fft(y);
  double err = 0;
  for (size_t k = 0; k < n; ++k) {
    vmec::Complex sum;
    for (size_t i = 0; i < n; ++i) sum += x[i] * std::polar(1.0, -2.0 * kPi * k * i / n);
    err = std::max(err, std::abs(sum - y[k]));
  }
  vmec::fft(y, true);
  double back = 0;
  for (size_t i = 0; i < n; ++i) back = std::max(back, std::abs(y[i] - x[i]));
  return check(err < 1e-9 && back < 1e-12, "fft matches the DFT and inverts");
}

bool test_resample() {
  const size_t n = kSampleRate;
  std::vector<float> tone(n);
  for (size_t i = 0; i < n; ++i) tone[i] = static_cast<float>(0.5 * std::sin(2 * kPi * 1000.0 * i / kSampleRate));
  bool ok = true;
  for (int rate : {16000, 10000}) {
    const std::vector<float> y = vmec::resample(tone, rate, kSampleRate);
    double e = 0, c = 0, s = 0;
    const size_t first = y.size() / 4, last = 3 * y.size() / 4;
    for (size_t i = first; i < last; ++i) {
      e += double(y[i]) * y[i];
      c += y[i] * std::cos(2 * kPi * 1000.0 * i / rate);
      s += y[i] * std::sin(2 * kPi * 1000.0 * i / rate);
    }
    const double rms = std::sqrt(e / (last - first));
    const double in_tone = 2 * std::hypot(c, s) / (last - first);
    ok = ok && y.size() == n * rate / kSampleRate && std::fabs(rms - 0.5 / std::sqrt(2.0)) < 0.005 &&
         std::fabs(in_tone - 0.5) < 0.005;
  }
  return check(ok, "resample keeps a 1 kHz tone at 16 and 10 kHz");
}

bool test_gcc() {
  const std::vector<float> ref = speech_like(kSampleRate, 5, 4.0, -20.0);
  std::vector<float> mic(ref.size(), 0.0f);
  for (size_t i = 3000; i < mic.size(); ++i) mic[i] = 0.3f * ref[i - 3000];
  double confidence = 0;
  const int lag = vmec::gcc_phat_delay(mic.data(), ref.data(), mic.size(), 960, 6000, confidence);
  return check(lag == 3000 && confidence > 6, "gcc_phat_delay finds a 3000-sample delay");
}

bool test_stoi() {
  const std::vector<float> clean = speech_like(3 * kSampleRate, 9, 3.0, -25.0);
  std::vector<float> half(clean.size());
  for (size_t i = 0; i < clean.size(); ++i) half[i] = 0.5f * clean[i];
  const double same = harness::stoi(clean, clean, kSampleRate);
  const double scaled = harness::stoi(clean, half, kSampleRate);
  double previous = 1.01;
  bool decreasing = true;
  for (double snr_db : {10.0, 0.0, -10.0}) {
    const std::vector<float> noise = speech_like(clean.size(), 77, 7.0, -25.0 - snr_db);
    std::vector<float> noisy(clean.size());
    for (size_t i = 0; i < clean.size(); ++i) noisy[i] = clean[i] + noise[i];
    const double d = harness::stoi(clean, noisy, kSampleRate);
    std::printf("      stoi at %+.0f dB SNR: %.3f\n", snr_db, d);
    decreasing = decreasing && d < previous;
    previous = d;
  }
  return check(std::fabs(same - 1) < 1e-6 && std::fabs(scaled - 1) < 1e-6 && decreasing,
               "stoi is 1 for identical and scaled signals and falls with noise");
}

bool test_json() {
  harness::Json j;
  std::string error;
  const bool parsed = harness::Json::parse(
      "{\"a\": {\"live_ref_delay_samples\": 192}, \"list\": [1, -2.5e1, true, null, \"x\\\"y\\u00e9\"]}",
      j, error);
  const auto& list = j["list"].items();
  const bool ok = parsed && j["a"]["live_ref_delay_samples"].number() == 192 && list.size() == 5 &&
                  list[1].number() == -25 && list[2].boolean() && list[3].is_null() &&
                  list[4].string() == "x\"y\xC3\xA9" && j["missing"].is_null();
  harness::Json bad;
  return check(ok && !harness::Json::parse("{\"a\": [1, 2}", bad, error), "json parses and rejects");
}

void write_pair(const fs::path& dir, const std::string& base, const std::vector<float>& mic,
                const std::vector<float>& ref) {
  std::string error;
  for (const auto& [suffix, x] : {std::pair{"_mic.wav", &mic}, std::pair{"_ref.wav", &ref}}) {
    vmec::WavWriter w;
    const float* planes[] = {x->data(), x->data()};
    w.open(dir / (base + suffix), kSampleRate, 2, error);
    w.write(planes, x->size());
    w.close();
  }
  std::ofstream(dir / (base + ".json"))
      << "{\"alignment\": {\"live_ref_delay_samples\": 192}, \"discontinuities\": []}";
}

bool test_recording_set() {
  const fs::path dir = fs::temp_directory_path() / "vmec_harness_core_test";
  fs::create_directories(dir);
  const size_t n = 2 * kSampleRate;
  std::vector<float> ramp(n), ones(n, 0.25f), zeros(n, 0.0f);
  for (size_t i = 0; i < n; ++i) ramp[i] = static_cast<float>(i) / n;
  write_pair(dir, "far", ramp, ramp);
  write_pair(dir, "near", ones, zeros);
  std::ofstream(dir / "set.json") << R"({"format": 1, "recordings": [
      {"name": "far", "base": "far", "kind": "far-end"},
      {"name": "near", "base": "near", "kind": "near-end"},
      {"name": "cut", "base": "far", "kind": "far-end", "start": 0.5, "end": 1.5,
       "segments": [{"name": "a", "start": 0.0, "end": 0.25}]}],
    "synthetic": [
      {"name": "mix", "type": "mix", "far": "far", "near": "near", "near_start": 1.0},
      {"name": "shift", "type": "mic-shift", "source": "far",
       "shifts": [{"time": 0.5, "samples": 960}, {"time": 1.5, "samples": -960}]},
      {"name": "gap", "type": "gap", "source": "far", "gaps": [{"time": 1.0, "seconds": 0.5}]}]})";

  harness::RecordingSet set;
  std::string error;
  harness::Clip mix, shift, gap, part;
  const bool loaded = set.load(dir / "set.json", dir, error) && set.build("mix", mix, error) &&
                      set.build("shift", shift, error) && set.build("gap", gap, error) &&
                      set.build("cut", part, error);
  if (!loaded) std::printf("      %s\n", error.c_str());
  bool ok = loaded;
  if (ok) {
    const size_t start = kSampleRate / 192 * 192;  // 1.0 s rounded down to a block
    ok = mix.live_ref_delay == 192 && mix.mic.size() == n && mix.near_end[start - 1] == 0.0f &&
         mix.near_end[start] == 0.25f && mix.mic[start] == ramp[start] + 0.25f &&
         mix.echo[start] == ramp[start] && mix.far_end_only.size() == 1;
    // +960 zeros at the block before 0.5 s, then 960 samples dropped at the block before 1.5 s.
    const size_t a = kSampleRate / 2 / 192 * 192, b = kSampleRate * 3 / 2 / 192 * 192;
    ok = ok && shift.mic[a] == 0.0f && shift.mic[a + 959] == 0.0f && shift.mic[a + 960] == ramp[a] &&
         shift.mic[b - 1] == ramp[b - 961] && shift.mic[b] == ramp[b] && shift.ref[0][b] == ramp[b] &&
         shift.events.size() == 2 && shift.events[0].type == "delay-jump";
    const size_t cut = kSampleRate / 2 / 192 * 192;
    ok = ok && gap.mic.size() == n - cut && gap.mic[start] == ramp[start + cut] &&
         gap.ref[1][start] == ramp[start + cut] && gap.events.size() == 1 &&
         gap.events[0].type == "pause";
    // 0.5 s and 1.5 s rounded down to blocks.
    const size_t from = kSampleRate / 2 / 192 * 192, to = kSampleRate * 3 / 2 / 192 * 192;
    ok = ok && part.mic.size() == to - from && part.mic[0] == ramp[from] &&
         part.ref[1][to - from - 1] == ramp[to - 1] && part.segments.size() == 1 &&
         part.segments[0].name == "a" && part.segments[0].end == 0.25;
  }
  fs::remove_all(dir);
  return check(ok, "recording set builds mix, mic-shift, gap and cut clips");
}

// A vm_aec recording: out holds half the mic, `delay` samples late, with bypass from 1.0 to 1.5 s
// in the mic's time.
bool test_live_recording() {
  const fs::path dir = fs::temp_directory_path() / "vmec_harness_live_test";
  fs::create_directories(dir);
  const size_t n = 2 * kSampleRate;
  const size_t delay = 814;
  std::vector<float> ramp(n), out(n, 0.0f);
  for (size_t i = 0; i < n; ++i) ramp[i] = static_cast<float>(i) / n;
  for (size_t i = delay; i < n; ++i) out[i] = 0.5f * ramp[i - delay];
  write_pair(dir, "live", ramp, ramp);
  {
    std::string error;
    vmec::WavWriter w;
    const float* planes[] = {out.data(), out.data()};
    w.open(dir / "live_out.wav", kSampleRate, 2, error);
    w.write(planes, n);
    w.close();
  }
  const size_t bypass_from = kSampleRate + delay, bypass_to = kSampleRate * 3 / 2 + delay;
  std::ofstream(dir / "live.json")
      << "{\"files\": {\"mic\": \"live_mic.wav\", \"ref\": \"live_ref.wav\", \"out\": \"live_out.wav\"}, "
         "\"alignment\": {\"live_ref_delay_samples\": 192}, \"discontinuities\": [], "
         "\"processing\": {\"output_delay_samples\": 814, \"changes\": ["
         "{\"position\": 0, \"mode\": \"processed\", \"stream_delay_ms\": 48, \"output_delay_samples\": 814}, "
         "{\"position\": " << bypass_from << ", \"mode\": \"bypass\", \"stream_delay_ms\": 48, \"output_delay_samples\": 814}, "
         "{\"position\": " << bypass_to << ", \"mode\": \"processed\", \"stream_delay_ms\": 48, \"output_delay_samples\": 814}]}}";
  std::ofstream(dir / "set.json") << R"({"format": 1, "recordings": [
      {"name": "live", "base": "live", "kind": "far-end"}]})";

  harness::RecordingSet set;
  std::string error;
  harness::Clip clip;
  const bool loaded = set.load(dir / "set.json", dir, error) && set.build("live", clip, error);
  if (!loaded) std::printf("      %s\n", error.c_str());
  bool ok = loaded && clip.live_output_delay == 814 && clip.live_out.size() == n &&
            clip.unprocessed.size() == 1 && std::fabs(clip.unprocessed[0].first - 1.0) < 1e-9 &&
            std::fabs(clip.unprocessed[0].second - 1.5) < 1e-9;
  for (size_t i = 0; ok && i < n; ++i)
    ok = clip.live_out[i] == (i + delay < n ? 0.5f * ramp[i] : 0.0f);
  fs::remove_all(dir);
  return check(ok, "recording set aligns vm_aec's live output and reads its bypass interval");
}

}  // namespace

int main() {
  bool pass = test_fft();
  pass = test_resample() && pass;
  pass = test_gcc() && pass;
  pass = test_stoi() && pass;
  pass = test_json() && pass;
  pass = test_recording_set() && pass;
  pass = test_live_recording() && pass;
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
