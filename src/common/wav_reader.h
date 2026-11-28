#pragma once

#include <cstdint>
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
// subformat), as WavWriter writes it. Not real-time safe.
bool read_wav(const std::filesystem::path& path, WavData& data, std::string& error);

}  // namespace vmec
