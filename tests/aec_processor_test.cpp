// AecProcessor on synthetic 48 kHz signals (see test_signals.h).
//
// - Bypass: for block sizes 192, 128, 441 and 512, the output is the mono mic delayed by exactly
//   latency_samples() (384 for 192-sample blocks), on both channels.
// - Framing: with AEC3 on and 192-sample blocks, the output equals APM run directly on 10 ms
//   frames, delayed by 384 samples, sample for sample. Stereo and mono reference with
//   AecSettings{}, and recommended_aec_settings() with its external delay. The echo must drop by
//   at least 10 dB.
// - Reset: after 2 s of another signal and a reset, the output matches a fresh processor's
//   output on the same input. service() then destroys the retired engine and builds a new standby.
// - Reconfigure: after 2 s at 44 ms / 21 blocks and a switch to 40 ms / 22 blocks, the active engine
//   runs on until service() has built a 22-block standby; from the swap on, the output matches a
//   fresh 40 ms / 22-block processor's output on the same input.
// - Engine delay: measure_engine_delay() is the same at 21, 24 and 40 filter blocks, so a
//   filter-length swap keeps the bypass delay line aligned.
// - Real time: process() makes no heap allocation, including across the reset and the reconfigure.
// - Stats: published every frame with stats_interval_frames = 1, with a delay estimate.

#include "aec3_factory.h"
#include "aec_processor.h"
#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"
#include "test_signals.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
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

constexpr int kFrameSamples = kSampleRate / 100;
constexpr int kEchoDelaySamples = kSampleRate * 50 / 1000;
constexpr double kEchoGainDb = -10.0;
constexpr double kMinEchoReductionDb = 10.0;

struct Signals {
  std::vector<float> left, right, mic;
};

// Far-end only for `far_seconds`, then double-talk for `near_seconds`; the echo is the reference
// mix delayed 50 ms and attenuated 10 dB.
Signals make_signals(double far_seconds, double near_seconds, uint32_t seed) {
  const size_t near_start = static_cast<size_t>(far_seconds * kSampleRate);
  const size_t total = near_start + static_cast<size_t>(near_seconds * kSampleRate);
  Signals s;
  s.left = speech_like(total, seed, 4.0, -20.0);
  const std::vector<float> other = speech_like(total, seed + 100, 5.0, -20.0);
  s.right.resize(total);
  for (size_t n = 0; n < total; ++n) s.right[n] = 0.6f * s.left[n] + 0.8f * other[n];
  const std::vector<float> near_end = speech_like(total - near_start, seed + 200, 3.0, -25.0);
  const double echo_gain = db_to_gain(kEchoGainDb);
  s.mic.assign(total, 0.0f);
  for (size_t n = kEchoDelaySamples; n < total; ++n) {
    const size_t k = n - kEchoDelaySamples;
    s.mic[n] = static_cast<float>(echo_gain * 0.5 * (s.left[k] + s.right[k]));
  }
  for (size_t n = near_start; n < total; ++n) s.mic[n] += near_end[n - near_start];
  return s;
}

struct Run {
  std::vector<float> out;  // output channel 0
  bool channels_match = true;
  uint64_t allocations = 0;  // inside process()
};

// Feeds whole blocks of `s`, with the mic on both channels.
Run run_processor(vmec::AecProcessor& processor, const Signals& s, size_t begin, size_t end) {
  const int block = processor.settings().block_samples;
  Run run;
  run.out.resize((end - begin) / block * block);
  std::vector<float> out1(block);
  for (size_t at = begin; at + block <= end; at += block) {
    float* const out0 = run.out.data() + (at - begin);
    const float* const mic[] = {s.mic.data() + at, s.mic.data() + at};
    const float* const ref[] = {s.left.data() + at, s.right.data() + at};
    float* const dest[] = {out0, out1.data()};
    g_allocations = 0;
    g_count_allocations = true;
    processor.process(mic, ref, dest);
    g_count_allocations = false;
    run.allocations += g_allocations;
    if (std::memcmp(out0, out1.data(), block * sizeof(float)) != 0) run.channels_match = false;
  }
  return run;
}

size_t count_mismatches(const float* a, const float* b, size_t n) {
  size_t mismatches = 0;
  for (size_t i = 0; i < n; ++i)
    if (std::memcmp(a + i, b + i, sizeof(float)) != 0) ++mismatches;
  return mismatches;
}

bool check_bypass() {
  const Signals s = make_signals(1.0, 1.0, 1);
  bool pass = true;
  for (int block : {192, 128, 441, 512}) {
    vmec::AecSettings settings;
    settings.enabled = false;
    settings.block_samples = block;
    vmec::AecProcessor processor(settings);
    const Run run = run_processor(processor, s, 0, s.mic.size());
    const std::vector<float>& out = run.out;
    const size_t latency = processor.latency_samples();
    const bool leading_zeros =
        std::all_of(out.begin(), out.begin() + latency, [](float x) { return x == 0.0f; });
    const size_t mismatches =
        count_mismatches(out.data() + latency, s.mic.data(), out.size() - latency);
    std::printf("bypass, %3d-sample blocks: latency %zu, %zu mismatching samples%s\n", block,
                latency, mismatches, run.channels_match ? "" : ", channels differ");
    if (block == 192 && latency != 384) pass = false;
    if (!leading_zeros || mismatches || !run.channels_match) pass = false;
  }
  return pass;
}

// APM configured as AecProcessor configures it for `settings`, run directly on 10 ms frames.
std::vector<float> run_direct(const Signals& s, vmec::AecSettings settings) {
  const int ref_channels = settings.ref_channels;
  settings.aec3.multi_channel.detect_stereo_content = false;
  if (settings.aec3_multichannel)
    settings.aec3_multichannel->multi_channel.detect_stereo_content = false;
  rtc::scoped_refptr<webrtc::AudioProcessing> apm =
      webrtc::AudioProcessingBuilder()
          .SetEchoControlFactory(
              std::make_unique<vmec::Aec3Factory>(settings.aec3, settings.aec3_multichannel))
          .Create();
  webrtc::AudioProcessing::Config config;
  config.echo_canceller.enabled = true;
  config.echo_canceller.mobile_mode = false;
  config.echo_canceller.enforce_high_pass_filtering = settings.high_pass;
  config.high_pass_filter.enabled = settings.high_pass;
  config.pipeline.multi_channel_render = ref_channels > 1;
  apm->ApplyConfig(config);
  const webrtc::StreamConfig mic_config(kSampleRate, 1);
  const webrtc::StreamConfig ref_config(kSampleRate, ref_channels);
  apm->Initialize({{mic_config, mic_config, ref_config, ref_config}});
  std::vector<float> out(s.mic.size() / kFrameSamples * kFrameSamples);
  std::vector<float> mono(kFrameSamples);
  for (size_t at = 0; at < out.size(); at += kFrameSamples) {
    for (int i = 0; i < kFrameSamples; ++i) mono[i] = 0.5f * (s.left[at + i] + s.right[at + i]);
    const float* const stereo_ref[] = {s.left.data() + at, s.right.data() + at};
    const float* const mono_ref[] = {mono.data()};
    const float* const mic[] = {s.mic.data() + at};
    float* const dest[] = {out.data() + at};
    apm->AnalyzeReverseStream(ref_channels > 1 ? stereo_ref : mono_ref, ref_config);
    if (settings.stream_delay_ms >= 0) apm->set_stream_delay_ms(settings.stream_delay_ms);
    apm->ProcessStream(mic, mic_config, mic_config, dest);
  }
  return out;
}

bool check_framing(vmec::AecSettings settings, const char* name) {
  const Signals s = make_signals(8.0, 4.0, 1);
  settings.stats_interval_frames = 1;
  vmec::AecProcessor processor(settings);
  const Run run = run_processor(processor, s, 0, s.mic.size());
  const std::vector<float>& out = run.out;

  const std::vector<float> direct = run_direct(s, settings);
  const size_t latency = processor.latency_samples();
  const size_t compared = std::min(out.size() - latency, direct.size());
  const size_t mismatches = count_mismatches(out.data() + latency, direct.data(), compared);

  const size_t begin = 2 * kSampleRate, end = 8 * kSampleRate;
  double in = 0, echo_out = 0;
  for (size_t n = begin; n < end; ++n) {
    in += double(s.mic[n]) * s.mic[n];
    echo_out += double(out[n + latency]) * out[n + latency];
  }
  const double reduction_db = ratio_db(in, echo_out);

  const vmec::AecStats stats = processor.stats();
  const uint64_t frames = s.mic.size() / 192 * 192 / kFrameSamples;
  std::printf(
      "framing, %s: %zu mismatching samples of %zu, echo reduction %.2f dB, "
      "%llu allocations in process(), stats: %llu frames, delay %d ms, ERLE %.2f dB\n",
      name, mismatches, compared, reduction_db,
      static_cast<unsigned long long>(run.allocations),
      static_cast<unsigned long long>(stats.frames), stats.delay_ms, stats.erle_db);
  return mismatches == 0 && run.channels_match && reduction_db >= kMinEchoReductionDb &&
         run.allocations == 0 && stats.frames == frames && stats.delay_ms >= 0 &&
         stats.apm_errors == 0;
}

bool check_reset() {
  const Signals before = make_signals(2.0, 0.0, 7);
  const Signals after = make_signals(4.0, 2.0, 1);
  Signals joined = before;
  joined.left.insert(joined.left.end(), after.left.begin(), after.left.end());
  joined.right.insert(joined.right.end(), after.right.begin(), after.right.end());
  joined.mic.insert(joined.mic.end(), after.mic.begin(), after.mic.end());

  vmec::AecSettings settings;
  vmec::AecProcessor reset_processor(settings);
  vmec::AecProcessor fresh_processor(settings);
  // 2 s is a whole number of 192-sample blocks and of 10 ms frames, so the reset lands on the
  // first frame of `after`.
  const size_t split = before.mic.size();
  run_processor(reset_processor, joined, 0, split);
  reset_processor.request_reset();
  reset_processor.request_reset();
  const Run reset_run = run_processor(reset_processor, joined, split, joined.mic.size());
  const Run fresh_run = run_processor(fresh_processor, after, 0, after.mic.size());

  // The first latency_samples() after the split still come from the old engine.
  const size_t latency = reset_processor.latency_samples();
  const size_t mismatches =
      count_mismatches(reset_run.out.data() + latency, fresh_run.out.data() + latency,
                       fresh_run.out.size() - latency);
  const uint64_t resets = reset_processor.stats().resets;
  const bool first_service = reset_processor.service();
  const bool second_service = reset_processor.service();
  std::printf(
      "reset: %zu mismatching samples, %llu resets, %llu allocations in process(), "
      "service() %d then %d\n",
      mismatches, static_cast<unsigned long long>(resets),
      static_cast<unsigned long long>(reset_run.allocations), first_service, second_service);
  return mismatches == 0 && resets == 1 && reset_run.allocations == 0 && first_service &&
         !second_service;
}

bool check_reconfigure() {
  const Signals before = make_signals(2.0, 0.0, 7);
  const Signals after = make_signals(4.0, 2.0, 1);
  Signals joined = before;
  joined.left.insert(joined.left.end(), after.left.begin(), after.left.end());
  joined.right.insert(joined.right.end(), after.right.begin(), after.right.end());
  joined.mic.insert(joined.mic.end(), after.mic.begin(), after.mic.end());

  const vmec::AecSettings settings = vmec::recommended_aec_settings();
  vmec::AecSettings target = settings;
  target.stream_delay_ms = 40;
  for (webrtc::EchoCanceller3Config* c : {&target.aec3, &*target.aec3_multichannel}) {
    c->filter.refined.length_blocks = 22;
    c->filter.coarse.length_blocks = 22;
    c->filter.refined_initial.length_blocks = 22;
    c->filter.coarse_initial.length_blocks = 22;
  }
  vmec::AecProcessor processor(settings);
  vmec::AecProcessor fresh_processor(target);
  const size_t split = before.mic.size();
  run_processor(processor, joined, 0, split);

  // Until service() runs, the standby still has 21 blocks: the active engine keeps running, and
  // the standby is retired. Two frames are five 192-sample blocks.
  processor.reconfigure(22, 40);
  const Signals pending = make_signals(0.1, 0.0, 3);
  const Run stale_run = run_processor(processor, pending, 0, kFrameSamples * 2);
  const int blocks_pending = processor.stats().filter_blocks;
  processor.service();  // destroys the retired standby and builds a 22-block one

  const Run run = run_processor(processor, after, 0, after.mic.size());
  const Run fresh_run = run_processor(fresh_processor, after, 0, after.mic.size());
  const size_t latency = processor.latency_samples();
  const size_t mismatches = count_mismatches(run.out.data() + latency, fresh_run.out.data() + latency,
                                             fresh_run.out.size() - latency);
  const vmec::AecStats stats = processor.stats();
  std::printf(
      "reconfigure 21 -> 22 blocks, 44 -> 40 ms: %d blocks while pending; then %zu mismatching "
      "samples against a fresh 22-block processor, %d blocks, %llu reconfigurations, %llu resets, "
      "%llu allocations in process()\n",
      blocks_pending, mismatches, stats.filter_blocks,
      static_cast<unsigned long long>(stats.reconfigurations),
      static_cast<unsigned long long>(stats.resets),
      static_cast<unsigned long long>(stale_run.allocations + run.allocations));
  return blocks_pending == 21 && mismatches == 0 && stats.filter_blocks == 22 &&
         stats.reconfigurations == 1 && stats.resets == 0 &&
         stale_run.allocations + run.allocations == 0;
}

// LiveAec keeps a pipeline's bypass delay line across a filter-length swap, so APM's own delay must
// not depend on the filter length.
bool check_engine_delay() {
  bool pass = true;
  int first = -1;
  for (int blocks : {21, 24, 40}) {
    vmec::AecSettings settings = vmec::recommended_aec_settings();
    vmec::set_filter_blocks(settings, blocks);
    const int delay = vmec::measure_engine_delay(settings);
    std::printf("engine delay at %d filter blocks: %d samples\n", blocks, delay);
    if (first < 0) first = delay;
    pass = pass && delay == first && delay > 0;
  }
  return pass;
}

}  // namespace

int main() {
  const bool bypass_ok = check_bypass();
  vmec::AecSettings mono;
  mono.ref_channels = 1;
  const bool stereo_ok = check_framing(vmec::AecSettings(), "stereo reference");
  const bool mono_ok = check_framing(mono, "mono reference");
  const bool recommended_ok = check_framing(vmec::recommended_aec_settings(), "recommended");
  const bool reset_ok = check_reset();
  const bool reconfigure_ok = check_reconfigure();
  const bool engine_delay_ok = check_engine_delay();
  const bool pass = bypass_ok && stereo_ok && mono_ok && recommended_ok && reset_ok &&
                    reconfigure_ok && engine_delay_ok;
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
