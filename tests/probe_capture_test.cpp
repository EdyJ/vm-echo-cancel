// Drives probe::Probe::callback with synthetic VoiceMeeter buffers (Banana channel counts, IN then
// OUT each cycle) and checks:
// - pass-through: every output equals its input, including a channel whose read and write
//   pointers are the same buffer, and strip 1 is zeroed only while silence_strip1 is set;
// - capture: cycles dropped because the audio ring was full become zeros at the right position in
//   both files, every other sample lands at (cycle * samples per call + n), and the files end at
//   the same length;
// - sidecar: drop, zero-fill and order fields, and the pause before the late cycles as a
//   discontinuity.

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

void run_buffer(probe::Probe& probe, long command, FakeBuffers& fake, int cycle) {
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
    for (int n = 0; n < kFrames; ++n) {
      const float expected = silenced && c < 2 ? 0.0f : value(in, c, cycle, n) + c * 1e-3f;
      if (out[n] != expected) {
        expect(false, silenced ? "silenced strip 1 output" : "pass-through output");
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

}  // namespace

int main() {
  const auto out_dir = std::filesystem::temp_directory_path() / "vmec_probe_capture_test";
  std::filesystem::remove_all(out_dir);
  std::filesystem::create_directories(out_dir);

  probe::Probe probe(true);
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
  writer.stop();
  expect(!writer.failed(), "writer failed");

  const auto mic = read_wav(out_dir / "test_mic.wav");
  const auto ref = read_wav(out_dir / "test_ref.wav");
  const size_t frames = static_cast<size_t>(kCycles + 1) * kFrames;
  expect(mic.size() == frames * 2 && ref.size() == frames * 2, "file lengths");
  if (g_ok) {
    for (size_t k = 0; k < frames && g_ok; ++k) {
      const int cycle = static_cast<int>(k / kFrames);
      const int n = static_cast<int>(k % kFrames);
      const bool dropped = cycle >= kAcceptedCycles && cycle < kAcceptedCycles + kDroppedCycles;
      for (int c = 0; c < 2; ++c) {
        const float m = dropped ? 0.0f : value(true, c, cycle, n) + c * 1e-3f;
        const float r = dropped || cycle == kCycles ? 0.0f : value(false, c, cycle, n) + c * 1e-3f;
        expect(mic[k * 2 + c] == m, "mic sample");
        expect(ref[k * 2 + c] == r, "ref sample");
      }
    }
  }

  std::string json;
  {
    std::ifstream json_file(out_dir / "test.json", std::ios::binary);
    json.assign(std::istreambuf_iterator<char>(json_file), std::istreambuf_iterator<char>());
  }
  const std::string dropped_samples = std::to_string(kDroppedCycles * kFrames);
  for (const std::string field :
       {std::string("\"complete\": true"), std::string("\"audio_ring_full\": 176"),
        "\"zero_fill_samples\": {\"mic\": " + dropped_samples +
            ", \"ref\": " + std::to_string((kDroppedCycles + 1) * kFrames) + "}",
        std::string("\"cycle_order\": \"IN,OUT\""), std::string("\"incomplete_cycles\": 1"),
        std::string("\"live_ref_delay_samples\": 512"), std::string("\"position_mismatches\": 0"),
        std::string("\"reason\": \"end padding\""),
        "\"discontinuities\": [\n    {\"position\": " +
            std::to_string((kAcceptedCycles + kDroppedCycles) * kFrames) + ","}) {
    if (json.find(field) == std::string::npos) {
      std::printf("FAIL: sidecar lacks %s\n", field.c_str());
      g_ok = false;
    }
  }

  if (!g_ok) return 1;
  std::filesystem::remove_all(out_dir);
  std::printf("PASS: %d cycles passed through, %d dropped cycles zero-filled in place\n", kCycles + 1,
              kDroppedCycles);
  return 0;
}
