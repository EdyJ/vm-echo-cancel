// WavWriter: writes a stereo float file in several calls plus silence, then checks the header
// fields and every sample, both after update_header() on the open file and after close().

#include "wav_writer.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kSampleRate = 48000;
constexpr size_t kBlockFrames = 5000;  // spans more than one internal write chunk
constexpr size_t kBlocks = 3;
constexpr size_t kSilenceFrames = 700;

float sample(size_t frame, int channel) {
  return static_cast<float>(frame % 1000) / 1000.0f * (channel == 0 ? 1.0f : -1.0f);
}

uint32_t get32(const std::vector<unsigned char>& b, size_t at) {
  uint32_t v;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}
uint16_t get16(const std::vector<unsigned char>& b, size_t at) {
  uint16_t v;
  std::memcpy(&v, b.data() + at, 2);
  return v;
}
bool tag_at(const std::vector<unsigned char>& b, size_t at, const char* tag) {
  return std::memcmp(b.data() + at, tag, 4) == 0;
}

// Checks a file holding `audio_frames` frames of sample() followed by `silence_frames` zeros.
bool check(const std::filesystem::path& path, size_t audio_frames, size_t silence_frames,
           const char* when) {
  std::ifstream in(path, std::ios::binary);
  const std::vector<unsigned char> b((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
  const size_t frames = audio_frames + silence_frames;
  const uint32_t data_bytes = static_cast<uint32_t>(frames * 2 * sizeof(float));
  auto fail = [&](const char* what) {
    std::printf("FAIL (%s): %s\n", when, what);
    return false;
  };
  if (b.size() != 58 + data_bytes) {
    std::printf("FAIL (%s): file is %zu bytes, expected %u\n", when, b.size(), 58 + data_bytes);
    return false;
  }
  if (!tag_at(b, 0, "RIFF") || get32(b, 4) != 50 + data_bytes || !tag_at(b, 8, "WAVE"))
    return fail("RIFF header");
  if (!tag_at(b, 12, "fmt ") || get32(b, 16) != 18 || get16(b, 20) != 3 || get16(b, 22) != 2 ||
      get32(b, 24) != kSampleRate || get32(b, 28) != kSampleRate * 8 || get16(b, 32) != 8 ||
      get16(b, 34) != 32 || get16(b, 36) != 0)
    return fail("fmt chunk");
  if (!tag_at(b, 38, "fact") || get32(b, 42) != 4 || get32(b, 46) != frames)
    return fail("fact chunk");
  if (!tag_at(b, 50, "data") || get32(b, 54) != data_bytes) return fail("data chunk header");
  const float* data = reinterpret_cast<const float*>(b.data() + 58);
  for (size_t f = 0; f < frames; ++f) {
    for (int c = 0; c < 2; ++c) {
      const float expected = f < audio_frames ? sample(f, c) : 0.0f;
      if (data[f * 2 + c] != expected) return fail("sample mismatch");
    }
  }
  return true;
}

}  // namespace

int main() {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "vmec_wav_writer_test.wav";

  std::vector<float> left(kBlockFrames), right(kBlockFrames);
  const float* planes[2] = {left.data(), right.data()};

  vmec::WavWriter writer;
  std::string error;
  if (!writer.open(path, kSampleRate, 2, error)) {
    std::printf("FAIL: %s\n", error.c_str());
    return 1;
  }
  for (size_t block = 0; block < kBlocks; ++block) {
    for (size_t f = 0; f < kBlockFrames; ++f) {
      left[f] = sample(block * kBlockFrames + f, 0);
      right[f] = sample(block * kBlockFrames + f, 1);
    }
    if (!writer.write(planes, kBlockFrames)) {
      std::printf("FAIL: write\n");
      return 1;
    }
  }
  if (!writer.update_header() || !check(path, kBlocks * kBlockFrames, 0, "open")) return 1;

  if (!writer.write_silence(kSilenceFrames) || !writer.close()) {
    std::printf("FAIL: write_silence or close\n");
    return 1;
  }
  if (!check(path, kBlocks * kBlockFrames, kSilenceFrames, "closed")) return 1;

  std::filesystem::remove(path);
  std::printf("PASS: %zu frames of float stereo plus %zu of silence round-trip\n",
              kBlocks * kBlockFrames, kSilenceFrames);
  return 0;
}
