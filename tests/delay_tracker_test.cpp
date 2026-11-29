// live::DelayTracker on 192-sample blocks:
// - synthetic: a speech-like reference echoed 60 ms late, then 80 ms late from 30 s, with a silent
//   stretch and mic noise. The calibration reports 60 ms, the jump is found once at 30 s, the level
//   range is 60-80 ms and the suggested stream delay 56 ms (whole 4 ms blocks, one block below the
//   lowest level); silent windows are rejected.
// - recorded: M2's music-long take (when captures/ holds it), with the reference one block late as
//   in the live input insert. The level stays in the 54-75 ms echo band measured in M1, less the
//   4 ms block. The one jump is the 768 zero samples VoiceMeeter inserted into the mic at 6.42 s.

#include "delay_tracker.h"
#include "test_signals.h"
#include "wav_reader.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace test_signals;

constexpr int kBlock = 192;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

void feed(live::DelayTracker& tracker, const std::vector<float>& mic, const std::vector<float>& ref) {
  for (size_t at = 0; at + kBlock <= mic.size(); at += kBlock)
    tracker.add(mic.data() + at, ref.data() + at, kBlock);
}

std::string range(const live::DelayTracker& t) {
  char text[160];
  std::snprintf(text, sizeof text, "calibrated %.2f ms, level %.2f-%.2f ms, suggests %d ms, %d accepted / %d rejected windows, %zu jumps",
                t.calibrated_ms().value_or(NAN), t.min_level_ms().value_or(NAN),
                t.max_level_ms().value_or(NAN), t.suggested_stream_delay_ms().value_or(-1),
                t.accepted_windows(), t.rejected_windows(), t.jumps().size());
  return text;
}

void test_synthetic() {
  const size_t total = static_cast<size_t>(50 * kSampleRate);
  const size_t jump_at = static_cast<size_t>(30 * kSampleRate);
  const size_t silent_from = static_cast<size_t>(12 * kSampleRate);
  const size_t silent_to = static_cast<size_t>(17 * kSampleRate);
  std::vector<float> ref = speech_like(total, 7, 4.0, -20.0);
  for (size_t n = silent_from; n < silent_to; ++n) ref[n] = 0.0f;
  const std::vector<float> noise = speech_like(total, 99, 50.0, -50.0);
  std::vector<float> mic(total);
  for (size_t n = 0; n < total; ++n) {
    const size_t delay = n < jump_at ? kSampleRate * 60 / 1000 : kSampleRate * 80 / 1000;
    mic[n] = (n >= delay ? 0.3f * ref[n - delay] : 0.0f) + noise[n];
  }
  live::DelayTracker tracker(kSampleRate);
  feed(tracker, mic, ref);
  std::printf("synthetic: %s\n", range(tracker).c_str());

  expect(tracker.calibrated_ms() && std::fabs(*tracker.calibrated_ms() - 60.0) < 0.05,
         "calibrated at 60 ms");
  expect(tracker.min_level_ms() && std::fabs(*tracker.min_level_ms() - 60.0) < 0.05 &&
             tracker.max_level_ms() && std::fabs(*tracker.max_level_ms() - 80.0) < 0.05,
         "level range 60-80 ms");
  expect(tracker.suggested_stream_delay_ms() == 56, "suggested stream delay 56 ms");
  expect(tracker.rejected_windows() >= 4, "silent windows rejected");
  expect(tracker.jumps().size() == 1, "one jump");
  if (tracker.jumps().size() == 1) {
    const auto& j = tracker.jumps()[0];
    std::printf("synthetic: jump at %.1f s, %.2f -> %.2f ms\n", j.time_seconds, j.from_ms, j.to_ms);
    expect(std::fabs(j.time_seconds - 30.0) <= 1.0 && std::fabs(j.from_ms - 60.0) < 0.05 &&
               std::fabs(j.to_ms - 80.0) < 0.05,
           "jump from 60 to 80 ms at 30 s");
  }
}

void test_recorded() {
  const std::filesystem::path base =
      std::filesystem::path(VMEC_SOURCE_DIR) / "captures" / "20261127-182958_music-long";
  vmec::WavData mic, ref;
  std::string error;
  if (!vmec::read_wav(base.string() + "_mic.wav", mic, error) ||
      !vmec::read_wav(base.string() + "_ref.wav", ref, error)) {
    std::printf("recorded: skipped (%s)\n", error.c_str());
    return;
  }
  const size_t n = std::min(mic.frames(), ref.frames());
  std::vector<float> m(n), r(n, 0.0f);
  for (size_t i = 0; i < n; ++i) m[i] = 0.5f * (mic.channels[0][i] + mic.channels[1][i]);
  for (size_t i = kBlock; i < n; ++i)
    r[i] = 0.5f * (ref.channels[0][i - kBlock] + ref.channels[1][i - kBlock]);
  live::DelayTracker tracker(static_cast<int>(mic.sample_rate));
  feed(tracker, m, r);
  std::printf("recorded music-long: %s\n", range(tracker).c_str());
  expect(tracker.calibrated_ms().has_value(), "music-long calibrates");
  expect(tracker.min_level_ms() && *tracker.min_level_ms() >= 50.0 && tracker.max_level_ms() &&
             *tracker.max_level_ms() <= 71.0,
         "music-long level within 50-71 ms");
  expect(tracker.suggested_stream_delay_ms() == 48, "music-long suggests 48 ms");
  expect(tracker.jumps().size() == 1, "music-long has one jump");
  if (tracker.jumps().size() == 1) {
    const auto& j = tracker.jumps()[0];
    std::printf("recorded music-long: jump at %.1f s, %.2f -> %.2f ms\n", j.time_seconds,
                j.from_ms, j.to_ms);
    expect(j.time_seconds >= 6.0 && j.time_seconds <= 8.0 && std::fabs(j.to_ms - j.from_ms - 16.0) < 1.0,
           "music-long jumps by 16 ms at 6.42 s");
  }
}

}  // namespace

int main() {
  test_synthetic();
  test_recorded();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
