#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace vmec {

// A whole WAV file in memory, one vector per channel.
struct WavData {
  uint32_t sample_rate = 0;
  std::vector<std::vector<float>> channels;

  size_t frames() const { return channels.empty() ? 0 : channels[0].size(); }
};

// Reads a 32-bit float WAV file (WAVE_FORMAT_IEEE_FLOAT, or WAVE_FORMAT_EXTENSIBLE with the float
// subformat), as WavWriter writes it, in consecutive pieces. The data chunk's declared size is
// truncated to the end of the file. Not real-time safe.
class WavFileReader {
 public:
  WavFileReader() = default;
  ~WavFileReader();
  WavFileReader(const WavFileReader&) = delete;
  WavFileReader& operator=(const WavFileReader&) = delete;

  bool open(const std::filesystem::path& path, std::string& error);
  // Reads up to `frames` frames into `channels()` planes; returns the number read, 0 at the end or
  // on a read error.
  size_t read(float* const* planes, size_t frames);
  void close();

  uint32_t sample_rate() const { return sample_rate_; }
  uint16_t channels() const { return channels_; }
  uint64_t frames() const { return frames_; }
  uint64_t frames_left() const { return frames_ - position_; }

 private:
  FILE* file_ = nullptr;
  uint32_t sample_rate_ = 0;
  uint16_t channels_ = 0;
  uint64_t frames_ = 0;
  uint64_t position_ = 0;
  std::vector<float> interleaved_;
};

// The whole file, through WavFileReader.
bool read_wav(const std::filesystem::path& path, WavData& data, std::string& error);

}  // namespace vmec
