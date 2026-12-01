// live::Worker behind LiveAec and probe::Probe, driven with synthetic Banana buffers (IN then OUT,
// 192 samples at 48 kHz) for 3 s: a mic of noise with 3 blocks of exact zeros inserted at 1.2 s is
// one resync of 576 samples at 1.2 s; about 2 s of reference above -60 dBFS then silence count as
// 2 reference seconds; a block of exact zeros alone is no resync.

#include "live_aec.h"
#include "probe.h"
#include "worker.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <VoicemeeterRemote.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int kBlock = 192;
constexpr int kChannels = 64;
constexpr int kCycles = 750;  // 3 s
constexpr int kResyncCycle = 300;
constexpr int kResyncBlocks = 3;
constexpr int kLoneZeroCycle = 500;
// Within the first 2 s, also counting the block the live reference lags by.
constexpr int kReferenceCycles = 490;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

uint32_t g_state = 7;
float noise(float gain) {
  g_state ^= g_state << 13;
  g_state ^= g_state >> 17;
  g_state ^= g_state << 5;
  return gain * ((g_state % 2000) + 1.0f) / 2000.0f * (g_state & 1 ? 1.0f : -1.0f);
}

void run(probe::Probe& probe, long command, std::vector<std::vector<float>>& read,
         std::vector<std::vector<float>>& write) {
  VBVMR_T_AUDIOBUFFER buffer{};
  buffer.audiobuffer_sr = 48000;
  buffer.audiobuffer_nbs = kBlock;
  buffer.audiobuffer_nbi = kChannels;
  buffer.audiobuffer_nbo = kChannels;
  for (int c = 0; c < kChannels; ++c) {
    buffer.audiobuffer_r[c] = read[c].data();
    buffer.audiobuffer_w[c] = write[c].data();
  }
  probe::Probe::callback(&probe, command, &buffer, 1);
}

}  // namespace

int main() {
  live::LiveConfig config;
  live::LiveAec live(config, 48000, kBlock);
  probe::Probe probe(false, {0, 1}, {0, 1}, &live);
  live::Worker worker(live, true);
  worker.start();

  std::vector<std::vector<float>> in(kChannels, std::vector<float>(kBlock)),
      in_w(kChannels, std::vector<float>(kBlock)), out(kChannels, std::vector<float>(kBlock)),
      out_w(kChannels, std::vector<float>(kBlock));
  VBVMR_T_AUDIOINFO info{48000, kBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &info, 0);
  for (int cycle = 0; cycle < kCycles; ++cycle) {
    const bool zero_mic = (cycle >= kResyncCycle && cycle < kResyncCycle + kResyncBlocks) ||
                          cycle == kLoneZeroCycle;
    for (int i = 0; i < kBlock; ++i) in[0][i] = in[1][i] = zero_mic ? 0.0f : noise(0.01f);
    for (int i = 0; i < kBlock; ++i)
      out[0][i] = out[1][i] = cycle < kReferenceCycles ? noise(0.1f) : 0.0f;
    run(probe, VBVMR_CBCOMMAND_BUFFER_IN, in, in_w);
    run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, out, out_w);
    while (probe.events().front()) probe.events().pop();
    if (cycle % 100 == 99) Sleep(20);  // the tracker ring holds 512 blocks
  }
  Sleep(200);
  worker.stop();

  const std::vector<live::Resync> resyncs = worker.take_resyncs();
  for (const live::Resync& r : resyncs)
    std::printf("resync: %d samples at %.3f s\n", r.samples, r.audio_seconds);
  std::printf("reference seconds: %llu, tracker drops %llu\n",
              static_cast<unsigned long long>(worker.reference_seconds()),
              static_cast<unsigned long long>(live.counters().tracker_drops));
  expect(live.counters().tracker_drops == 0, "no tracker drops");
  expect(resyncs.size() == 1 && resyncs[0].samples == kResyncBlocks * kBlock &&
             std::fabs(resyncs[0].audio_seconds - kResyncCycle * kBlock / 48000.0) < 1e-9,
         "one resync of 576 samples at 1.2 s; a lone zero block is none");
  expect(worker.reference_seconds() == 2, "2 s with the reference active");
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
