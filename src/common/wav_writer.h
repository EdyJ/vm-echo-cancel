#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace vmec {

// Writes 32-bit float (WAVE_FORMAT_IEEE_FLOAT) WAV files from planar channel buffers. Not
// real-time safe: it allocates and does file I/O. The header carries the sizes as of the last
// update_header() or close(), so a file left by a crash is readable up to that point.
class WavWriter {
 public:
  WavWriter() = default;
  ~WavWriter();
  WavWriter(const WavWriter&) = delete;
  WavWriter& operator=(const WavWriter&) = delete;

  bool open(const std::filesystem::path& path, uint32_t sample_rate, uint16_t channels,
            std::string& error);
  // `planes` holds `channels` pointers to `frames` samples each.
  bool write(const float* const* planes, size_t frames);
  bool write_silence(size_t frames);
  bool update_header();
  bool close();

  bool is_open() const { return file_ != nullptr; }
  uint64_t frames_written() const { return frames_; }
  const std::filesystem::path& path() const { return path_; }

 private:
  bool write_header();
  // False when closed or when `frames` more would overflow the 32-bit RIFF sizes.
  bool can_append(size_t frames) const;

  FILE* file_ = nullptr;
  std::filesystem::path path_;
  uint32_t sample_rate_ = 0;
  uint16_t channels_ = 0;
  uint64_t frames_ = 0;
  std::vector<float> interleaved_;
};

}  // namespace vmec
