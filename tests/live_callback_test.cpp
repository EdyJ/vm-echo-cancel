// live::LiveAec as the block hook of probe::Probe, driven with synthetic VoiceMeeter buffers (34
// input and 64 output insert channels, 192 samples at 48 kHz, IN then OUT each cycle):
// - processing: strip 1 carries AecProcessor's output for the strip's mic and the previous cycle's
//   A1, sample for sample, with denormals flushed to zero; the callback thread's MXCSR is restored
//   after each call; every other channel passes through unchanged.
// - bypass: strip 1 carries the raw mic delayed by the processed path's latency (FIFO plus APM's
//   measured delay); AEC3 keeps adapting, so after bypass the output matches the reference run again.
// - a new stream delay and filter length (40 ms, 22 blocks) swap in a rebuilt engine at the same
//   block as AecProcessor::reconfigure() on the reference run.
// - reference anomalies: the first IN without an OUT counts as start-up; later, an IN without an
//   OUT and an OUT without an IN are counted.
// - watchdog: with a budget nothing meets, the third over-budget call trips it; later blocks carry
//   the delayed mic until it is re-armed.
// - format change: blocks of another size pass through until the worker has built a pipeline for
//   them, which the callback then swaps in.
// - noise suppression (RNNoise): switched off and on again, the output matches AecProcessor
//   switched at the same blocks; bypass delays the mic by the output delay, suppressor included.
// - real time: no heap allocation inside the callback, also with noise suppression switched.

#include "aec_processor.h"
#include "live_aec.h"
#include "probe.h"
#include "test_signals.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xmmintrin.h>

#include <VoicemeeterRemote.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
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

using namespace test_signals;

constexpr unsigned kFlushToZero = 0x8000;      // MXCSR.FTZ
constexpr unsigned kDenormalsAreZero = 0x0040;  // MXCSR.DAZ
constexpr int kBlock = 192;
constexpr int kOtherBlock = 256;
constexpr int kInChannels = 34;   // Banana 2.1.3.0 input insert
constexpr int kOutChannels = 64;  // Banana 2.1.3.0 output insert
constexpr int kProcessedCycles = 500;
constexpr int kBypassCycles = 250;
constexpr int kAfterCycles = 250;
constexpr int kReconfigureCycle = kProcessedCycles + kBypassCycles + kAfterCycles / 2;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

float other_value(int channel, int cycle, int n) {
  return static_cast<float>(channel * 1e-3 + cycle * 1e-6 + n * 1e-9);
}

// One insert's buffers. Channels 0 and 1 carry the given signal, the others other_value().
struct Insert {
  explicit Insert(int channels) : read(channels, std::vector<float>(kOtherBlock)),
                                  write(channels, std::vector<float>(kOtherBlock)) {}

  // Runs one callback; returns false if a channel other than 0-1 did not pass through.
  bool run(probe::Probe& probe, long command, int cycle, const float* left, const float* right,
           int frames = kBlock) {
    const int channels = static_cast<int>(read.size());
    VBVMR_T_AUDIOBUFFER buffer{};
    buffer.audiobuffer_sr = 48000;
    buffer.audiobuffer_nbs = frames;
    buffer.audiobuffer_nbi = channels;
    buffer.audiobuffer_nbo = channels;
    for (int c = 0; c < channels; ++c) {
      for (int n = 0; n < frames; ++n)
        read[c][n] = c == 0 ? left[n] : c == 1 ? right[n] : other_value(c, cycle, n);
      std::fill(write[c].begin(), write[c].end(), 12345.0f);
      buffer.audiobuffer_r[c] = read[c].data();
      buffer.audiobuffer_w[c] = write[c].data();
    }
    g_count_allocations.store(true);
    probe::Probe::callback(&probe, command, &buffer, 1);
    g_count_allocations.store(false);
    for (int c = 2; c < channels; ++c)
      for (int n = 0; n < frames; ++n)
        if (write[c][n] != read[c][n]) return false;
    return true;
  }

  std::vector<std::vector<float>> read, write;
};

struct Signals {
  std::vector<float> mic, ref_l, ref_r;
};

Signals make_signals(int cycles) {
  const size_t total = static_cast<size_t>(cycles + 1) * kOtherBlock;
  Signals s;
  s.ref_l = speech_like(total, 11, 4.0, -20.0);
  const std::vector<float> other = speech_like(total, 12, 5.0, -20.0);
  s.ref_r.resize(total);
  for (size_t n = 0; n < total; ++n) s.ref_r[n] = 0.6f * s.ref_l[n] + 0.8f * other[n];
  const std::vector<float> near_end = speech_like(total, 13, 3.0, -30.0);
  const size_t delay = kSampleRate * 50 / 1000;
  s.mic.assign(total, 0.0f);
  for (size_t n = 0; n < total; ++n) {
    if (n >= delay) s.mic[n] = 0.3f * 0.5f * (s.ref_l[n - delay] + s.ref_r[n - delay]);
    if (n >= total / 2) s.mic[n] += near_end[n];
  }
  return s;
}

bool equal(const float* a, const float* b, int n) {
  for (int i = 0; i < n; ++i)
    if (a[i] != b[i]) return false;
  return true;
}

void drain(probe::Probe& probe, live::LiveAec& live) {
  while (probe.events().front()) probe.events().pop();
  while (live.tracker_ring().front()) live.tracker_ring().pop();
}

void test_processing() {
  live::LiveConfig config;
  live::LiveAec live(config, 48000, kBlock);
  probe::Probe probe(false, {0, 1}, {0, 1}, &live);
  vmec::AecSettings settings = config.aec;
  vmec::AecProcessor reference(settings);
  const int output_delay = live.latency_samples() + live.engine_delay_samples();
  std::printf("output delay %d samples (FIFO %d + APM %d)\n", output_delay, live.latency_samples(),
              live.engine_delay_samples());
  expect(live.latency_samples() == 384, "FIFO latency 384");
  expect(live.engine_delay_samples() > 0 && live.engine_delay_samples() < 960, "APM delay measured");

  const int cycles = kProcessedCycles + kBypassCycles + kAfterCycles;
  const Signals s = make_signals(cycles + 8);
  Insert in(kInChannels), out(kOutChannels);
  std::vector<float> ref_l(kBlock, 0.0f), ref_r(kBlock, 0.0f), expect_l(kBlock), expect_r(kBlock);

  VBVMR_T_AUDIOINFO info{48000, kBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &info, 0);
  bool passed_through = true, processed_match = true, bypass_match = true, both_channels = true;
  bool csr_restored = true;
  const unsigned csr = _mm_getcsr();
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const size_t at = static_cast<size_t>(cycle) * kBlock;
    const bool bypass = cycle >= kProcessedCycles && cycle < kProcessedCycles + kBypassCycles;
    live.set_bypass(bypass);
    if (cycle == kReconfigureCycle) {
      live.set_aec_config(40, 22);
      reference.reconfigure(22, 40);
    }
    passed_through &= in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycle, &s.mic[at], &s.mic[at]);

    csr_restored &= _mm_getcsr() == csr;

    // The reference run: same mic, the previous cycle's A1 (silence before the first OUT), with
    // denormals flushed to zero as in the hook.
    const float* mic_planes[] = {&s.mic[at], &s.mic[at]};
    const float* ref_planes[] = {ref_l.data(), ref_r.data()};
    float* out_planes[] = {expect_l.data(), expect_r.data()};
    _mm_setcsr(csr | kFlushToZero | kDenormalsAreZero);
    reference.process(mic_planes, ref_planes, out_planes);
    _mm_setcsr(csr);
    reference.service();

    both_channels &= equal(in.write[0].data(), in.write[1].data(), kBlock);
    if (bypass) {
      for (int i = 0; i < kBlock; ++i) {
        const long long k = static_cast<long long>(at) + i - output_delay;
        bypass_match &= in.write[0][i] == (k >= 0 ? s.mic[k] : 0.0f);
      }
    } else {
      processed_match &= equal(in.write[0].data(), expect_l.data(), kBlock);
    }

    passed_through &= out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycle, &s.ref_l[at], &s.ref_r[at]);
    std::copy(&s.ref_l[at], &s.ref_l[at] + kBlock, ref_l.begin());
    std::copy(&s.ref_r[at], &s.ref_r[at] + kBlock, ref_r.begin());
    live.service();
    drain(probe, live);
  }
  expect(passed_through, "other channels pass through");
  expect(processed_match, "processed output matches AecProcessor with the previous cycle's A1");
  expect(bypass_match, "bypass output is the mic delayed by the output delay");
  expect(both_channels, "both strip channels carry the same output");
  expect(csr_restored, "the callback thread's MXCSR is restored");
  const vmec::AecStats stats = live.aec_stats();
  expect(stats.filter_blocks == 22 && stats.reconfigurations == 1 && live.stream_delay_ms() == 40,
         "40 ms / 22 blocks swapped in");

  live::LiveCounters c = live.counters();
  expect(c.ref_missing_startup == 1 && c.ref_missing == 0 && c.ref_unused == 0 &&
             c.ref_unused_startup == 0,
         "only the first IN lacks a reference");
  expect(c.processed_blocks == static_cast<uint64_t>(cycles), "every block processed");

  // An IN without an OUT before it, then an OUT without an IN after it.
  const size_t at = static_cast<size_t>(cycles) * kBlock;
  in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycles, &s.mic[at], &s.mic[at]);
  in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycles + 1, &s.mic[at + kBlock], &s.mic[at + kBlock]);
  out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycles + 1, &s.ref_l[at], &s.ref_r[at]);
  out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycles + 2, &s.ref_l[at], &s.ref_r[at]);
  c = live.counters();
  expect(c.ref_missing == 1 && c.ref_unused == 1,
         "reference anomalies counted (missing " + std::to_string(c.ref_missing) + ", unused " +
             std::to_string(c.ref_unused) + ")");

  // Another block size: passed through until the worker has a pipeline for it.
  VBVMR_T_AUDIOINFO other{48000, kOtherBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &other, 0);
  in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, 0, &s.mic[0], &s.mic[0], kOtherBlock);
  expect(equal(in.write[0].data(), &s.mic[0], kOtherBlock), "unmatched format passes through");
  expect(live.counters().passthrough_blocks == 1, "pass-through counted");
  live.service();  // builds the 256-sample pipeline
  for (int cycle = 1; cycle < 4; ++cycle) {
    const size_t k = static_cast<size_t>(cycle) * kOtherBlock;
    in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycle, &s.mic[k], &s.mic[k], kOtherBlock);
    out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycle, &s.ref_l[k], &s.ref_r[k], kOtherBlock);
  }
  live.service();  // destroys the retired pipeline
  c = live.counters();
  expect(c.pipelines == 2 && c.passthrough_blocks == 1 &&
             c.processed_blocks == static_cast<uint64_t>(cycles) + 2 + 3,
         "new pipeline swapped in");
  expect(live.latency_samples() == 448, "FIFO latency 448 for 256-sample blocks");

  expect(g_allocations.load() == 0,
         "no heap allocation in the callback (" + std::to_string(g_allocations.load()) + ")");
}

void test_watchdog() {
  live::LiveConfig config;
  config.budget_us = 1e-3;  // every call is over budget
  live::LiveAec live(config, 48000, kBlock);
  probe::Probe probe(false, {0, 1}, {0, 1}, &live);
  const int output_delay = live.latency_samples() + live.engine_delay_samples();
  const Signals s = make_signals(40);
  Insert in(kInChannels), out(kOutChannels);
  VBVMR_T_AUDIOINFO info{48000, kBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &info, 0);

  bool delayed = true;
  for (int cycle = 0; cycle < 20; ++cycle) {
    if (cycle == 10) live.rearm_watchdog();
    const size_t at = static_cast<size_t>(cycle) * kBlock;
    in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycle, &s.mic[at], &s.mic[at]);
    out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycle, &s.ref_l[at], &s.ref_r[at]);
    const bool tripped = (cycle >= 3 && cycle < 10) || cycle >= 13;
    if (tripped) {
      for (int i = 0; i < kBlock; ++i) {
        const long long k = static_cast<long long>(at) + i - output_delay;
        delayed &= in.write[0][i] == (k >= 0 ? s.mic[k] : 0.0f);
      }
    }
    drain(probe, live);
  }
  const live::LiveCounters c = live.counters();
  expect(c.over_budget == 20 && c.watchdog_trips == 2 && c.watchdog_tripped &&
             c.processed_blocks == 6 && c.watchdog_blocks == 14,
         "watchdog trips on the third over-budget call and re-arms");
  expect(delayed, "watchdog output is the delayed mic");
}

// RNNoise in the pipeline: switched off and on again through LiveAec, the output matches
// AecProcessor switched at the same blocks; bypass delays the mic by the output delay, which
// includes the suppressor's 960 samples; nothing allocates.
void test_noise_suppression() {
  live::LiveConfig config;
  config.aec.ns.engine = vmec::NsEngine::kRnnoise;
  live::LiveAec live(config, 48000, kBlock);
  probe::Probe probe(false, {0, 1}, {0, 1}, &live);
  vmec::AecProcessor reference(config.aec);
  const int output_delay = live.latency_samples() + live.engine_delay_samples();
  std::printf("with RNNoise: output delay %d samples, noise suppression %d\n", output_delay,
              live.ns_delay_samples());
  expect(live.ns_delay_samples() == 960 && reference.has_ns(), "RNNoise's 960 samples");

  const int cycles = 400, off_at = 100, on_at = 200, bypass_at = 300, bypass_to = 320;
  const Signals s = make_signals(cycles + 2);
  Insert in(kInChannels), out(kOutChannels);
  std::vector<float> ref_l(kBlock, 0.0f), ref_r(kBlock, 0.0f), expect_l(kBlock), expect_r(kBlock);
  VBVMR_T_AUDIOINFO info{48000, kBlock};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &info, 0);
  const uint64_t allocations_before = g_allocations.load();
  bool processed_match = true, bypass_match = true;
  const unsigned csr = _mm_getcsr();
  for (int cycle = 0; cycle < cycles; ++cycle) {
    const size_t at = static_cast<size_t>(cycle) * kBlock;
    const bool ns = cycle < off_at || cycle >= on_at;
    const bool bypass = cycle >= bypass_at && cycle < bypass_to;
    live.set_ns_enabled(ns);
    live.set_bypass(bypass);
    in.run(probe, VBVMR_CBCOMMAND_BUFFER_IN, cycle, &s.mic[at], &s.mic[at]);

    reference.set_ns_enabled(ns);
    const float* mic_planes[] = {&s.mic[at], &s.mic[at]};
    const float* ref_planes[] = {ref_l.data(), ref_r.data()};
    float* out_planes[] = {expect_l.data(), expect_r.data()};
    _mm_setcsr(csr | kFlushToZero | kDenormalsAreZero);
    reference.process(mic_planes, ref_planes, out_planes);
    _mm_setcsr(csr);
    reference.service();
    if (bypass) {
      for (int i = 0; i < kBlock; ++i) {
        const long long k = static_cast<long long>(at) + i - output_delay;
        bypass_match &= in.write[0][i] == (k >= 0 ? s.mic[k] : 0.0f);
      }
    } else {
      processed_match &= equal(in.write[0].data(), expect_l.data(), kBlock);
    }

    out.run(probe, VBVMR_CBCOMMAND_BUFFER_OUT, cycle, &s.ref_l[at], &s.ref_r[at]);
    std::copy(&s.ref_l[at], &s.ref_l[at] + kBlock, ref_l.begin());
    std::copy(&s.ref_r[at], &s.ref_r[at] + kBlock, ref_r.begin());
    live.service();
    drain(probe, live);
  }
  expect(processed_match, "with noise suppression switched off and on, the output matches "
                          "AecProcessor switched at the same blocks");
  expect(bypass_match, "bypass output is the mic delayed by the output delay with RNNoise");
  expect(g_allocations.load() == allocations_before,
         "no heap allocation in the callback with RNNoise switched both ways");
}

}  // namespace

int main() {
  test_processing();
  test_watchdog();
  test_noise_suppression();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
