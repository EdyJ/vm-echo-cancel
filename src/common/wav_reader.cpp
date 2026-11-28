#include "wav_reader.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace vmec {
namespace {

constexpr uint16_t kFormatIeeeFloat = 3;
constexpr uint16_t kFormatExtensible = 0xFFFE;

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

}  // namespace

bool read_wav(const std::filesystem::path& path, WavData& data, std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "cannot open " + path.string();
    return false;
  }
  const std::vector<unsigned char> b((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
  if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0 ||
      std::memcmp(b.data() + 8, "WAVE", 4) != 0) {
    error = path.string() + " is not a RIFF/WAVE file";
    return false;
  }

  uint16_t channels = 0, bits = 0;
  bool have_format = false;
  for (size_t at = 12; at + 8 <= b.size();) {
    const uint32_t size = get32(b, at + 4);
    const size_t body = at + 8;
    if (body + size > b.size() && std::memcmp(b.data() + at, "data", 4) != 0) break;
    if (std::memcmp(b.data() + at, "fmt ", 4) == 0 && size >= 16) {
      uint16_t format = get16(b, body);
      channels = get16(b, body + 2);
      data.sample_rate = get32(b, body + 4);
      bits = get16(b, body + 14);
      // The subformat GUID starts with the format code.
      if (format == kFormatExtensible && size >= 40) format = get16(b, body + 24);
      if (format != kFormatIeeeFloat || bits != 32 || channels == 0) {
        error = path.string() + " is not 32-bit float";
        return false;
      }
      have_format = true;
    } else if (std::memcmp(b.data() + at, "data", 4) == 0) {
      if (!have_format) break;
      // The declared size, truncated to the end of the file.
      const size_t available = std::min<size_t>(size, b.size() - body);
      const size_t frames = available / (sizeof(float) * channels);
      data.channels.assign(channels, std::vector<float>(frames));
      const unsigned char* p = b.data() + body;
      for (size_t f = 0; f < frames; ++f)
        for (uint16_t c = 0; c < channels; ++c, p += sizeof(float))
          std::memcpy(&data.channels[c][f], p, sizeof(float));
      return true;
    }
    at = body + size + (size & 1);
  }
  error = path.string() + (have_format ? " has no data chunk" : " has no fmt chunk");
  return false;
}

}  // namespace vmec
