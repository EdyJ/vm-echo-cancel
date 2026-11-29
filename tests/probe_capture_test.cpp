// Drives probe::Probe::callback with synthetic VoiceMeeter buffers (Banana channel counts, IN then
// OUT each cycle) and checks:
// - pass-through: every output equals its input, including a channel whose read and write
//   pointers are the same buffer, and strip 1 is zeroed only while silence_strip1 is set;
// - capture: cycles dropped because the audio ring was full become zeros at the right position in
//   both files, every other sample lands at (cycle * samples per call + n), and the files end at
//   the same length;
// - pairing: after a second STARTING, a leading OUT with no IN gets a cycle of its own, so the
//   following IN/OUT pairs stay aligned in a second file pair;
// - sidecar: drop, zero-fill and order fields, and the pause before the late cycles as a
//   discontinuity;
// - block hook: its output replaces strip 1 and is recorded as an out file aligned with mic, and
//   its state changes and markers are listed in the sidecar at their positions.

#include "capture_writer.h"
#include "probe.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <VoicemeeterRemote.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kFrames = 512;
constexpr int kInChannels = 22;   // Banana input insert
constexpr int kOutChannels = 40;  // Banana output insert
constexpr int kSharedChannel = 5;
constexpr int kRingSlots = 1024;  // probe.cpp kAudioSlots
constexpr int kAcceptedCycles = kRingSlots / 2;
constexpr int kDroppedCycles = 88;
constexpr int kLateCycles = 100;
constexpr int kCycles = kAcceptedCycles + kDroppedCycles + kLateCycles;
constexpr int kSecondCycles = 4;

// Distinct exact float per stream, channel, cycle and sample.
float value(bool mic, int channel, int cycle, int n) {
  const float v = static_cast<float>(cycle * 1000 + n) + (channel == 1 ? 0.5f : 0.0f);
  return mic ? v : -v;
}

struct FakeBuffers {
  explicit FakeBuffers(int channels) : read(channels, std::vector<float>(kFrames)),
                                       write(channels, std::vector<float>(kFrames)) {}
  std::vector<std::vector<float>> read, write;
};

bool g_ok = true;
void expect(bool condition, const char* what) {
  if (!condition && g_ok) std::printf("FAIL: %s\n", what);
  g_ok = g_ok && condition;
}

// Negates strip 1 in the input insert. Reports Processed, then Bypass from kHookBypassCycle on,
// and places a marker at kHookMarkerCycle.
constexpr int kHookCycles = 20;
constexpr int kHookBypassCycle = 12;
constexpr int kHookMarkerCycle = 5;
constexpr int32_t kHookOutputDelay = 7;

class NegatingHook : public probe::BlockHook {
 public:
  void on_starting(int32_t, int32_t frames) override { starting_frames = frames; }
  probe::HookState on_in(const probe::BlockView& block) override {
    for (int c = 0; c < 2; ++c)
      for (int n = 0; n < block.frames; ++n) block.write[c][n] = -block.read[c][n];
    probe::HookState state;
    state.mode = in_calls >= kHookBypassCycle ? probe::HookMode::Bypass : probe::HookMode::Processed;
    state.stream_delay_ms = 48;
    state.output_delay_samples = kHookOutputDelay;
    state.markers = in_calls >= kHookMarkerCycle ? 1 : 0;
    ++in_calls;
    return state;
  }
  void on_out(const probe::BlockView&) override { ++out_calls; }

  int in_calls = 0, out_calls = 0;
  int32_t starting_frames = 0;
};

void run_buffer(probe::Probe& probe, long command, FakeBuffers& fake, int cycle,
                bool negated_strip = false) {
  const bool in = command == VBVMR_CBCOMMAND_BUFFER_IN;
  const int channels = static_cast<int>(fake.read.size());
  VBVMR_T_AUDIOBUFFER buffer{};
  buffer.audiobuffer_sr = 48000;
  buffer.audiobuffer_nbs = kFrames;
  buffer.audiobuffer_nbi = channels;
  buffer.audiobuffer_nbo = channels;
  for (int c = 0; c < channels; ++c) {
    for (int n = 0; n < kFrames; ++n) fake.read[c][n] = value(in, c, cycle, n) + c * 1e-3f;
    std::fill(fake.write[c].begin(), fake.write[c].end(), 12345.0f);
    buffer.audiobuffer_r[c] = fake.read[c].data();
    buffer.audiobuffer_w[c] = c == kSharedChannel ? fake.read[c].data() : fake.write[c].data();
  }
  probe::Probe::callback(&probe, command, &buffer, 1);

  const bool silenced = in && probe.silence_strip1.load();
  for (int c = 0; c < channels; ++c) {
    const float* out = buffer.audiobuffer_w[c];
    const bool negated = in && negated_strip && c < 2;
    for (int n = 0; n < kFrames; ++n) {
      const float input = value(in, c, cycle, n) + c * 1e-3f;
      const float expected = silenced && c < 2 ? 0.0f : negated ? -input : input;
      if (out[n] != expected) {
        expect(false, silenced ? "silenced strip 1 output"
                               : negated ? "hook output" : "pass-through output");
        return;
      }
    }
  }
}

std::vector<float> read_wav(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (bytes.size() < 58) return {};
  std::vector<float> samples((bytes.size() - 58) / sizeof(float));
  std::memcpy(samples.data(), bytes.data() + 58, samples.size() * sizeof(float));
  return samples;
}

// Checks <base>_mic.wav and <base>_ref.wav: `cycles` blocks each, block f holding value(.., f, ..)
// where present(f) says so for mic and ref, zeros elsewhere.
template <typename Present>
void check_pair(const std::filesystem::path& base, int cycles, Present present) {
  const auto mic = read_wav(base.string() + "_mic.wav");
  const auto ref = read_wav(base.string() + "_ref.wav");
  const size_t frames = static_cast<size_t>(cycles) * kFrames;
  expect(mic.size() == frames * 2 && ref.size() == frames * 2, "file lengths");
  for (size_t k = 0; k < frames && g_ok; ++k) {
    const int cycle = static_cast<int>(k / kFrames);
    const int n = static_cast<int>(k % kFrames);
    const auto [has_mic, has_ref] = present(cycle);
    for (int c = 0; c < 2; ++c) {
      expect(mic[k * 2 + c] == (has_mic ? value(true, c, cycle, n) + c * 1e-3f : 0.0f), "mic sample");
      expect(ref[k * 2 + c] == (has_ref ? value(false, c, cycle, n) + c * 1e-3f : 0.0f), "ref sample");
    }
  }
}

void check_sidecar(const std::filesystem::path& path, const std::vector<std::string>& fields) {
  std::string json;
  {
    std::ifstream file(path, std::ios::binary);
    json.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  }
  for (const std::string& field : fields) {
    if (json.find(field) == std::string::npos) {
      std::printf("FAIL: %s lacks %s\n", path.filename().string().c_str(), field.c_str());
      g_ok = false;
    }
  }
}

}  // namespace

int main() {
  const auto out_dir = std::filesystem::temp_directory_path() / "vmec_probe_capture_test";
  std::filesystem::remove_all(out_dir);
  std::filesystem::create_directories(out_dir);

  probe::Probe probe(true, {0, 1}, {0, 1});
  probe::CaptureInfo info;
  info.out_dir = out_dir;
  info.base_name = "test";
  probe::CaptureWriter writer(probe, info);

  VBVMR_T_AUDIOINFO audio_info{48000, kFrames};
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &audio_info, 0);

  FakeBuffers in(kInChannels), out(kOutChannels);
  // The writer is not running yet: the ring fills after kAcceptedCycles and later blocks drop.
  for (int cycle = 0; cycle < kAcceptedCycles + kDroppedCycles; ++cycle) {
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_IN, in, cycle);
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_OUT, out, cycle);
  }
  expect(probe.audio_drops.load() == 2 * kDroppedCycles, "audio drop count");

  writer.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  for (int cycle = kAcceptedCycles + kDroppedCycles; cycle < kCycles; ++cycle) {
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_IN, in, cycle);
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_OUT, out, cycle);
  }
  // A last cycle with strip 1 silenced and no OUT: the ref file gets end padding.
  probe.silence_strip1.store(true);
  run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_IN, in, kCycles);
  probe.silence_strip1.store(false);

  // A second STARTING opens a second pair. It begins with an OUT that has no IN before it: that
  // OUT gets a cycle of its own, and each following IN still pairs with the OUT after it.
  probe::Probe::callback(&probe, VBVMR_CBCOMMAND_STARTING, &audio_info, 0);
  run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_OUT, out, 0);
  for (int cycle = 1; cycle < kSecondCycles; ++cycle) {
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_IN, in, cycle);
    run_buffer(probe, VBVMR_CBCOMMAND_BUFFER_OUT, out, cycle);
  }
  writer.stop();
  expect(!writer.failed(), "writer failed");

  check_pair(out_dir / "test", kCycles + 1, [](int cycle) {
    const bool dropped = cycle >= kAcceptedCycles && cycle < kAcceptedCycles + kDroppedCycles;
    return std::pair{!dropped, !dropped && cycle != kCycles};
  });
  check_sidecar(out_dir / "test.json",
                {"\"complete\": true", "\"audio_ring_full\": 176",
                 "\"zero_fill_samples\": {\"mic\": " + std::to_string(kDroppedCycles * kFrames) +
                     ", \"ref\": " + std::to_string((kDroppedCycles + 1) * kFrames) + "}",
                 "\"complete_cycles\": " + std::to_string(kCycles - kDroppedCycles),
                 "\"in_only_cycles\": 1", "\"out_only_cycles\": 0",
                 "\"live_ref_delay_samples\": 512", "\"position_mismatches\": 0",
                 "\"reason\": \"end padding\"",
                 "\"discontinuities\": [\n    {\"position\": " +
                     std::to_string((kAcceptedCycles + kDroppedCycles) * kFrames) + ","});

  check_pair(out_dir / "test_2", kSecondCycles,
             [](int cycle) { return std::pair{cycle != 0, true}; });
  check_sidecar(out_dir / "test_2.json",
                {"\"complete\": true", "\"out_only_cycles\": 1", "\"in_only_cycles\": 0",
                 "\"position_mismatches\": 0",
                 "\"complete_cycles\": " + std::to_string(kSecondCycles - 1),
                 "{\"stream\": \"mic\", \"position\": 0, \"samples\": 512, \"reason\": \"missing "
                 "block\"}"});

  // A block hook: its output replaces strip 1 and is recorded as the out file, aligned with mic;
  // its state changes and markers land in the sidecar at their block's position.
  {
    NegatingHook hook;
    probe::Probe hooked(true, {0, 1}, {0, 1}, &hook);
    probe::CaptureInfo hooked_info;
    hooked_info.out_dir = out_dir;
    hooked_info.base_name = "hooked";
    probe::CaptureWriter hooked_writer(hooked, hooked_info);
    hooked_writer.start();
    probe::Probe::callback(&hooked, VBVMR_CBCOMMAND_STARTING, &audio_info, 0);
    for (int cycle = 0; cycle < kHookCycles; ++cycle) {
      run_buffer(hooked, VBVMR_CBCOMMAND_BUFFER_IN, in, cycle, true);
      run_buffer(hooked, VBVMR_CBCOMMAND_BUFFER_OUT, out, cycle);
    }
    hooked_writer.stop();
    expect(!hooked_writer.failed(), "hooked writer failed");
    expect(hook.starting_frames == kFrames && hook.in_calls == kHookCycles &&
               hook.out_calls == kHookCycles,
           "hook calls");

    check_pair(out_dir / "hooked", kHookCycles, [](int) { return std::pair{true, true}; });
    const auto mic = read_wav(out_dir / "hooked_mic.wav");
    const auto processed = read_wav(out_dir / "hooked_out.wav");
    expect(processed.size() == mic.size(), "out file length");
    for (size_t k = 0; k < mic.size() && k < processed.size() && g_ok; ++k)
      expect(processed[k] == -mic[k], "out sample");
    check_sidecar(out_dir / "hooked.json",
                  {"\"out\": \"hooked_out.wav\"", "\"zero_fill_samples\": {\"mic\": 0, \"ref\": 0, \"out\": 0}",
                   "\"output_delay_samples\": " + std::to_string(kHookOutputDelay) + ",",
                   "{\"position\": 0, \"mode\": \"processed\", \"stream_delay_ms\": 48",
                   "{\"position\": " + std::to_string(kHookBypassCycle * kFrames) +
                       ", \"mode\": \"bypass\"",
                   "\"markers\": [" + std::to_string(kHookMarkerCycle * kFrames) + "]"});
  }

  if (!g_ok) return 1;
  std::filesystem::remove_all(out_dir);
  std::printf("PASS: %d cycles passed through, %d dropped cycles zero-filled in place, a leading "
              "OUT-only cycle kept apart\n",
              kCycles + 1 + kSecondCycles, kDroppedCycles);
  return 0;
}
