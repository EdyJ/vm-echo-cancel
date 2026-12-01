// live::AutoDelay replayed with the tracker over M3's hour and M4's call, as vm_aec's worker runs
// them: mono mic and reference, the reference one block late as the live input insert sees it.
// - Learned at 44 ms / 21 blocks: no change, no margin warning (the level never within 1 ms of the
//   stream delay); the lowest level is M3's 48.6 ms and M4's 50.6 ms.
// - From an empty state on M4's call: the first-run guess, then 44 ms / 21 blocks once settled.
// Skipped (exit code 77) when captures/ does not hold the recordings.

#include "auto_delay.h"
#include "delay_tracker.h"
#include "wav_reader.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace {

using live::AutoDelay;
using live::DelayState;

constexpr int kBlock = 192;
// The input insert sees the bus as of the previous cycle; both sidecars give 192 samples.
constexpr int kLiveRefDelay = 192;
constexpr size_t kChunkBlocks = 2500;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

struct Recording {
  const char* name;
  const char* base;  // under captures/
  double lowest_ms;
  bool settles;      // long enough for the first run to settle
};

struct Replay {
  std::vector<AutoDelay::Change> learned_changes, first_run_changes;
  DelayState first_run_state;
  int warnings = 0;
  std::optional<double> lowest_ms;
  double seconds = 0.0;
};

DelayState learned_44() {
  DelayState s;
  s.stage = DelayState::Stage::Learned;
  s.stream_delay_ms = 44;
  s.far_end_ms = 128;
  return s;
}

void print(const char* who, const AutoDelay::Change& c, double at) {
  std::printf("  %s at %.0f s: %s %d -> %d ms, %d -> %d blocks (level %.1f ms)\n", who, at,
              live::reason_name(c.reason), c.from_ms, c.to_ms, c.from_blocks, c.to_blocks,
              c.level_ms);
}

bool replay(const std::filesystem::path& base, Replay& r) {
  vmec::WavFileReader mic, ref;
  std::string error;
  if (!mic.open(base.string() + "_mic.wav", error) || !ref.open(base.string() + "_ref.wav", error) ||
      mic.channels() != 2 || ref.channels() != 2) {
    std::printf("%s\n", error.c_str());
    return false;
  }
  const int rate = static_cast<int>(mic.sample_rate());
  live::DelayTracker tracker(rate);
  AutoDelay learned(learned_44());
  AutoDelay first_run{DelayState()};
  bool low = false;

  const size_t chunk = kChunkBlocks * kBlock;
  std::vector<float> mic_l(chunk), mic_r(chunk), ref_l(chunk + kLiveRefDelay, 0.0f),
      ref_r(chunk + kLiveRefDelay, 0.0f), mono_mic(chunk), mono_ref(chunk);
  float* const mic_planes[] = {mic_l.data(), mic_r.data()};
  float* const ref_planes[] = {ref_l.data() + kLiveRefDelay, ref_r.data() + kLiveRefDelay};
  for (;;) {
    const size_t n = std::min(mic.read(mic_planes, chunk), ref.read(ref_planes, chunk)) /
                     kBlock * kBlock;
    if (n == 0) break;
    for (size_t i = 0; i < n; ++i) {
      mono_mic[i] = 0.5f * (mic_l[i] + mic_r[i]);
      mono_ref[i] = 0.5f * (ref_l[i] + ref_r[i]);
    }
    // The last kLiveRefDelay reference samples lead the next chunk.
    std::copy(ref_l.begin() + n, ref_l.begin() + n + kLiveRefDelay, ref_l.begin());
    std::copy(ref_r.begin() + n, ref_r.begin() + n + kLiveRefDelay, ref_r.begin());

    for (size_t at = 0; at < n; at += kBlock) {
      tracker.add(mono_mic.data() + at, mono_ref.data() + at, kBlock);
      if (const auto c = learned.observe(tracker)) {
        print("learned", *c, tracker.seconds());
        r.learned_changes.push_back(*c);
      }
      if (const auto c = first_run.observe(tracker)) {
        print("first run", *c, tracker.seconds());
        r.first_run_changes.push_back(*c);
      }
      // As vm_aec warns: the tracker's level less than 1 ms above the stream delay.
      const std::optional<double> level = tracker.level_ms();
      const bool now_low = level && *level < learned.stream_delay_ms() + 1.0;
      if (now_low && !low) ++r.warnings;
      low = now_low;
    }
  }
  r.first_run_state = first_run.state();
  r.lowest_ms = tracker.min_level_ms();
  r.seconds = tracker.seconds();
  std::printf("  %.0f s, %d/%d windows accepted, level %.1f-%.1f ms, %zu jumps, %d warnings\n",
              r.seconds, tracker.accepted_windows(),
              tracker.accepted_windows() + tracker.rejected_windows(),
              tracker.min_level_ms().value_or(NAN), tracker.max_level_ms().value_or(NAN),
              tracker.jumps().size(), r.warnings);
  return true;
}

}  // namespace

int main() {
  const std::filesystem::path captures = std::filesystem::path(VMEC_SOURCE_DIR) / "captures";
  const Recording recordings[] = {
      {"M3 hour", "m3/20261128-201220_hour", 48.6, false},
      {"M4 call", "m4/20261130-112623_call-1", 50.6, true},
  };
  for (const Recording& rec : recordings) {
    if (!std::filesystem::exists(captures / (std::string(rec.base) + "_mic.wav"))) {
      std::printf("skipped: captures/%s_mic.wav not found\n", rec.base);
      return 77;
    }
  }

  for (const Recording& rec : recordings) {
    std::printf("%s:\n", rec.name);
    Replay r;
    if (!replay(captures / rec.base, r)) {
      expect(false, std::string(rec.name) + " readable");
      continue;
    }
    expect(r.learned_changes.empty(), std::string(rec.name) + ": learned 44 ms / 21 blocks unchanged");
    expect(r.warnings == 0, std::string(rec.name) + ": no margin warning");
    expect(r.lowest_ms && std::fabs(*r.lowest_ms - rec.lowest_ms) < 0.05,
           std::string(rec.name) + ": lowest level " + std::to_string(rec.lowest_ms) + " ms");
    const live::AutoDelay end(r.first_run_state);
    std::printf("  first run ends %s at %d ms, %d blocks\n",
                live::stage_name(r.first_run_state.stage), end.stream_delay_ms(),
                end.filter_blocks());
    if (rec.settles)
      expect(r.first_run_state.stage == DelayState::Stage::Learned && end.stream_delay_ms() == 44 &&
                 end.filter_blocks() == 21,
             std::string(rec.name) + ": first run settles at 44 ms / 21 blocks");
  }
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
