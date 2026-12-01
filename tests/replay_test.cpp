// The replay buffer behind vm_aec's callback path (LiveAec as probe::Probe's hook), on synthetic
// Banana buffers, 192 samples at 48 kHz, for 15 s: a 60 ms echo of a speech-like reference, 3
// blocks of mic zeros at 12 s (a resync), bypass from 12.8 s to 13.2 s, and an IN, IN, OUT, OUT
// reorder at 14 s.
// - The callback allocates nothing with the buffer attached.
// - save_replay() of 10 s writes 10.000 s, intact, with the resync at its position and the
//   reorder's two incomplete cycles as anomalies.
// - The harness's RecordingSet loads it through the saved set: the mic sample for sample as fed,
//   the live output, and the bypass as an unprocessed interval.
// - aec_harness --live runs on the saved set and writes metrics.
// - A buffer the callback has lapped after newest() is no longer intact.
// - 44.1 kHz blocks of 192 samples are skipped, and a save reports why instead of writing files.

#include "clips.h"
#include "live_aec.h"
#include "probe.h"
#include "replay_buffer.h"
#include "replay_save.h"
#include "test_signals.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <VoicemeeterRemote.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <new>
#include <string>
#include <vector>

namespace {

std::atomic<bool> g_count_allocations{false};
std::atomic<uint64_t> g_allocations{0};

}  // namespace

void* operator new(size_t size) {
  if (g_count_allocations.load(std::memory_order_relaxed))
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

namespace fs = std::filesystem;
using namespace test_signals;

constexpr int kBlock = 192;
constexpr int kChannels = 64;
constexpr int kCycles = 3750;  // 15 s
constexpr int kResyncCycle = 3000;
constexpr int kResyncBlocks = 3;
constexpr int kBypassFrom = 3200, kBypassTo = 3300;
constexpr int kReorderCycle = 3500;
constexpr double kSaveSeconds = 10.0;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

struct Insert {
  Insert() : read(kChannels, std::vector<float>(kBlock)), write(kChannels, std::vector<float>(kBlock)) {}
  void run(probe::Probe& probe, long command, const float* signal) {
    VBVMR_T_AUDIOBUFFER buffer{};
    buffer.audiobuffer_sr = 48000;
    buffer.audiobuffer_nbs = kBlock;
    buffer.audiobuffer_nbi = kChannels;
    buffer.audiobuffer_nbo = kChannels;
    for (int c = 0; c < kChannels; ++c) {
      for (int n = 0; n < kBlock; ++n) read[c][n] = c < 2 ? signal[n] : 0.0f;
      buffer.audiobuffer_r[c] = read[c].data();
      buffer.audiobuffer_w[c] = write[c].data();
    }
    g_count_allocations = true;
    probe::Probe::callback(&probe, command, &buffer, 1);
    g_count_allocations = false;
  }
  std::vector<std::vector<float>> read, write;
};

int run_harness(const fs::path& folder, const fs::path& manifest, const fs::path& out) {
  std::wstring command = L"\"" + fs::path(AEC_HARNESS_EXE).wstring() + L"\" --captures \"" +
                         folder.wstring() + L"\" --manifest \"" + manifest.wstring() +
                         L"\" --live --no-audio --out \"" + out.wstring() + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si,
                      &pi))
    return -1;
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return static_cast<int>(code);
}

void test_lapped() {
  probe::ReplayBuffer buffer(1.0, 48000, kBlock);
  std::vector<float> block(kBlock, 0.5f);
  float* planes[] = {block.data(), block.data()};
  auto feed = [&](int cycles, uint64_t& cycle) {
    for (int i = 0; i < cycles; ++i, ++cycle) {
      buffer.write(probe::Stream::In, 1, cycle, 0, planes, 2, {0, 1}, 48000, kBlock, {});
      buffer.write(probe::Stream::Out, 1, cycle, 0, planes, 2, {0, 1}, 48000, kBlock, {});
    }
  };
  uint64_t cycle = 0;
  feed(300, cycle);
  const probe::ReplayBuffer::Range r = buffer.newest(1.0);
  expect(r.size() == 250 && buffer.intact(r.first), "1 s range intact before lapping");
  feed(1250, cycle);  // 5 s: the whole ring
  expect(!buffer.intact(r.first), "a lapped range is not intact");
}

// 44.1 kHz with 192-sample blocks is skipped, not saved with 48 kHz headers; a save says why.
void test_other_format() {
  probe::ReplayBuffer buffer(1.0, 48000, kBlock);
  std::vector<float> block(kBlock, 0.5f);
  float* planes[] = {block.data(), block.data()};
  for (uint64_t cycle = 0; cycle < 300; ++cycle) {
    buffer.write(probe::Stream::In, 1, cycle, 0, planes, 2, {0, 1}, 44100, kBlock, {});
    buffer.write(probe::Stream::Out, 1, cycle, 0, planes, 2, {0, 1}, 44100, kBlock, {});
  }
  live::ReplayContext context;
  context.folder = fs::temp_directory_path() / "vmec_replay_format_test";
  context.base_name = "format";
  const live::ReplayResult r = live::save_replay(buffer, 1.0, context);
  std::printf("44.1 kHz: %s\n", r.error.c_str());
  expect(buffer.skipping() && buffer.skipped_blocks() == 600 && buffer.newest(1.0).size() == 0,
         "44.1 kHz blocks skipped");
  expect(!r.ok && r.error == "replay unavailable: VoiceMeeter runs 44100 Hz / 192-sample blocks; "
                             "replay supports 48000 / 192 for now",
         "the save gives the reason");
  expect(!fs::exists(context.folder), "nothing written");
  buffer.write(probe::Stream::In, 2, 0, 0, planes, 2, {0, 1}, 48000, kBlock, {});
  expect(!buffer.skipping() && buffer.unavailable_reason().empty(), "48 kHz again: available");
}

}  // namespace

int main() {
  live::LiveConfig config;
  live::LiveAec live(config, 48000, kBlock);
  probe::Probe probe(false, {0, 1}, {0, 1}, &live);
  probe::ReplayBuffer buffer(kSaveSeconds, 48000, kBlock);
  probe.set_replay(&buffer);

  const size_t total = static_cast<size_t>(kCycles + 2) * kBlock;
  const std::vector<float> ref = speech_like(total, 21, 4.0, -20.0);
  const std::vector<float> noise = speech_like(total, 22, 50.0, -55.0);
  const size_t echo = kSampleRate * 60 / 1000;
  std::vector<float> mic(total);
  for (size_t n = 0; n < total; ++n) mic[n] = (n >= echo ? 0.3f * ref[n - echo] : 0.0f) + noise[n] + 1e-4f;
  for (size_t n = kResyncCycle * kBlock; n < (kResyncCycle + kResyncBlocks) * kBlock; ++n) mic[n] = 0.0f;

  Insert in, out;
  VBVMR_T_AUDIOINFO info{48000, kBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &info, 0);
  std::vector<float> fed;  // the mic as the buffer places it, cycle by cycle
  const std::vector<float> zeros(kBlock, 0.0f);
  for (int cycle = 0; cycle < kCycles; ++cycle) {
    const float* m = &mic[static_cast<size_t>(cycle) * kBlock];
    const float* r = &ref[static_cast<size_t>(cycle) * kBlock];
    live.set_bypass(cycle >= kBypassFrom && cycle < kBypassTo);
    if (cycle == kReorderCycle) {
      // IN, IN, OUT, OUT: the first IN's cycle lacks an OUT, the second OUT gets a cycle alone.
      const float* m2 = m + kBlock;
      in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, m);
      in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, m2);
      out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, r);
      out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, r + kBlock);
      fed.insert(fed.end(), m, m + 2 * kBlock);
      fed.insert(fed.end(), zeros.begin(), zeros.end());
      ++cycle;
    } else {
      in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, m);
      out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, r);
      fed.insert(fed.end(), m, m + kBlock);
    }
    while (probe.events().front()) probe.events().pop();
    while (live.tracker_ring().front()) live.tracker_ring().pop();
    if (cycle % 100 == 0) live.service();
  }
  // The cycle of the last OUT is still open: its block is not saved.
  in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, &mic[static_cast<size_t>(kCycles) * kBlock]);
  expect(g_allocations.load() == 0,
         "no heap allocation in the callback (" + std::to_string(g_allocations.load()) + ")");

  const fs::path folder = fs::temp_directory_path() / "vmec_replay_test";
  fs::remove_all(folder);
  live::ReplayContext context;
  context.folder = folder;
  context.base_name = "20261201-120000_replay";
  context.voicemeeter_type = "Voicemeeter Banana";
  context.stream_delay_mode = "auto";
  context.stream_delay_ms = live.stream_delay_ms();
  context.filter_blocks = live.filter_blocks();
  context.aec_stats = live.aec_stats();
  const live::ReplayResult saved = live::save_replay(buffer, kSaveSeconds, context);
  std::printf("saved %s: %.3f s, intact %d, %d resyncs, %d anomalies, %d pauses%s%s\n",
              saved.sidecar.u8string().c_str(), saved.seconds, saved.intact, saved.resyncs,
              saved.anomalies, saved.pauses, saved.ok ? "" : ", error: ", saved.error.c_str());
  expect(saved.ok && saved.intact && std::fabs(saved.seconds - kSaveSeconds) < 1e-9,
         "10 s saved, intact");
  expect(saved.resyncs == 1 && saved.anomalies == 2 && saved.pauses == 0,
         "one resync and the reorder's two incomplete cycles");

  harness::RecordingSet set;
  std::string error;
  harness::Clip clip;
  expect(set.load(saved.manifest, folder, error) && set.build("replay", clip, error),
         "the harness loads the replay: " + error);
  const size_t first = fed.size() - static_cast<size_t>(kSaveSeconds * 48000);
  bool same = clip.mic.size() == static_cast<size_t>(kSaveSeconds * 48000);
  for (size_t n = 0; same && n < clip.mic.size(); ++n) same = clip.mic[n] == fed[first + n];
  expect(same, "mic sample for sample as fed");
  expect(!clip.live_out.empty() && clip.live_output_delay == live.latency_samples() +
                                                                 live.engine_delay_samples(),
         "live output at the output delay");
  const double bypass_from = (kBypassFrom * kBlock - static_cast<double>(first)) / 48000.0;
  expect(clip.unprocessed.size() == 1 &&
             std::fabs(clip.unprocessed[0].first - bypass_from) < 0.05 &&
             std::fabs(clip.unprocessed[0].second - clip.unprocessed[0].first - 0.4) < 0.05,
         "bypass is the one unprocessed interval");

  const int code = run_harness(folder, saved.manifest, folder / "harness");
  expect(code == 0 && fs::exists(folder / "harness" / "replay" / "metrics.json"),
         "aec_harness --live runs on the replay (exit code " + std::to_string(code) + ")");

  test_lapped();
  test_other_format();
  fs::remove_all(folder);
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
