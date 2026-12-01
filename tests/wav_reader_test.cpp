// read_wav and WavFileReader: read back a stereo float file written by WavWriter, sample for
// sample (whole, and in pieces), and reject a 16-bit PCM file.

#include "wav_reader.h"
#include "wav_writer.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kSampleRate = 48000;
constexpr size_t kFrames = 10007;
constexpr size_t kPiece = 1000;

float sample(size_t frame, int channel) {
  return static_cast<float>(frame % 997) / 997.0f * (channel == 0 ? 1.0f : -0.5f);
}

void put16(std::ofstream& out, uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); }
void put32(std::ofstream& out, uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); }

}  // namespace

int main() {
  const std::filesystem::path dir = std::filesystem::temp_directory_path();
  const std::filesystem::path float_path = dir / "vmec_wav_reader_float.wav";
  const std::filesystem::path pcm_path = dir / "vmec_wav_reader_pcm16.wav";
  bool pass = true;

  {
    std::vector<float> left(kFrames), right(kFrames);
    for (size_t n = 0; n < kFrames; ++n) {
      left[n] = sample(n, 0);
      right[n] = sample(n, 1);
    }
    const float* const planes[] = {left.data(), right.data()};
    vmec::WavWriter writer;
    std::string error;
    if (!writer.open(float_path, kSampleRate, 2, error) || !writer.write(planes, kFrames) ||
        !writer.close()) {
      std::printf("FAIL: cannot write %s %s\n", float_path.string().c_str(), error.c_str());
      return 1;
    }
  }

  vmec::WavData data;
  std::string error;
  if (!vmec::read_wav(float_path, data, error)) {
    std::printf("FAIL: %s\n", error.c_str());
    pass = false;
  } else if (data.sample_rate != kSampleRate || data.channels.size() != 2 ||
             data.frames() != kFrames) {
    std::printf("FAIL: read %u Hz, %zu channels, %zu frames\n", data.sample_rate,
                data.channels.size(), data.frames());
    pass = false;
  } else {
    size_t mismatches = 0;
    for (int c = 0; c < 2; ++c)
      for (size_t n = 0; n < kFrames; ++n) {
        const float expected = sample(n, c);
        if (std::memcmp(&data.channels[c][n], &expected, sizeof(float)) != 0) ++mismatches;
      }
    std::printf("float file: %zu frames, %zu mismatching samples\n", data.frames(), mismatches);
    if (mismatches) pass = false;
  }

  {
    vmec::WavFileReader reader;
    std::vector<float> left(kPiece), right(kPiece);
    float* const planes[] = {left.data(), right.data()};
    size_t frames = 0, mismatches = 0;
    if (!reader.open(float_path, error)) {
      std::printf("FAIL: %s\n", error.c_str());
      pass = false;
    } else {
      for (size_t n; (n = reader.read(planes, kPiece)) > 0; frames += n)
        for (size_t i = 0; i < n; ++i) {
          const float expected[] = {sample(frames + i, 0), sample(frames + i, 1)};
          if (std::memcmp(&left[i], &expected[0], sizeof(float)) != 0 ||
              std::memcmp(&right[i], &expected[1], sizeof(float)) != 0)
            ++mismatches;
        }
      std::printf("float file in %zu-frame pieces: %zu frames, %zu mismatching frames\n", kPiece,
                  frames, mismatches);
      if (frames != kFrames || mismatches) pass = false;
    }
  }

  {
    std::ofstream out(pcm_path, std::ios::binary);
    out.write("RIFF", 4);
    put32(out, 36 + 4);
    out.write("WAVEfmt ", 8);
    put32(out, 16);
    put16(out, 1);
    put16(out, 1);
    put32(out, kSampleRate);
    put32(out, kSampleRate * 2);
    put16(out, 2);
    put16(out, 16);
    out.write("data", 4);
    put32(out, 4);
    put32(out, 0);
  }
  vmec::WavData pcm;
  if (vmec::read_wav(pcm_path, pcm, error)) {
    std::printf("FAIL: 16-bit PCM file was accepted\n");
    pass = false;
  } else {
    std::printf("16-bit PCM rejected: %s\n", error.c_str());
  }

  std::filesystem::remove(float_path);
  std::filesystem::remove(pcm_path);
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
