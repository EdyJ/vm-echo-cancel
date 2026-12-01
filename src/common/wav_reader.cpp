#include "wav_reader.h"

#include <algorithm>
#include <cstring>

namespace vmec {
namespace {

constexpr uint16_t kFormatIeeeFloat = 3;
constexpr uint16_t kFormatExtensible = 0xFFFE;
constexpr size_t kReadFrames = 4096;

uint32_t get32(const unsigned char* b) {
  uint32_t v;
  std::memcpy(&v, b, 4);
  return v;
}
uint16_t get16(const unsigned char* b) {
  uint16_t v;
  std::memcpy(&v, b, 2);
  return v;
}

}  // namespace

WavFileReader::~WavFileReader() { close(); }

void WavFileReader::close() {
  if (file_ != nullptr) std::fclose(file_);
  file_ = nullptr;
  frames_ = position_ = 0;
}

bool WavFileReader::open(const std::filesystem::path& path, std::string& error) {
  close();
  if (_wfopen_s(&file_, path.c_str(), L"rb") != 0 || file_ == nullptr) {
    file_ = nullptr;
    error = "cannot open " + path.string();
    return false;
  }
  _fseeki64(file_, 0, SEEK_END);
  const int64_t file_size = _ftelli64(file_);
  _fseeki64(file_, 0, SEEK_SET);

  unsigned char header[12];
  if (std::fread(header, 1, sizeof header, file_) != sizeof header ||
      std::memcmp(header, "RIFF", 4) != 0 || std::memcmp(header + 8, "WAVE", 4) != 0) {
    close();
    error = path.string() + " is not a RIFF/WAVE file";
    return false;
  }

  bool have_format = false;
  for (int64_t at = 12; at + 8 <= file_size;) {
    unsigned char chunk[8];
    _fseeki64(file_, at, SEEK_SET);
    if (std::fread(chunk, 1, sizeof chunk, file_) != sizeof chunk) break;
    const uint32_t size = get32(chunk + 4);
    const int64_t body = at + 8;
    const bool is_data = std::memcmp(chunk, "data", 4) == 0;
    if (body + size > file_size && !is_data) break;
    if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
      unsigned char fmt[40] = {};
      const size_t want = std::min<size_t>(size, sizeof fmt);
      if (std::fread(fmt, 1, want, file_) != want) break;
      uint16_t format = get16(fmt);
      channels_ = get16(fmt + 2);
      sample_rate_ = get32(fmt + 4);
      const uint16_t bits = get16(fmt + 14);
      // The subformat GUID starts with the format code.
      if (format == kFormatExtensible && size >= 40) format = get16(fmt + 24);
      if (format != kFormatIeeeFloat || bits != 32 || channels_ == 0) {
        close();
        error = path.string() + " is not 32-bit float";
        return false;
      }
      have_format = true;
    } else if (is_data) {
      if (!have_format) break;
      const int64_t available = std::min<int64_t>(size, file_size - body);
      frames_ = static_cast<uint64_t>(available) / (sizeof(float) * channels_);
      position_ = 0;
      return true;
    }
    at = body + size + (size & 1);
  }
  close();
  error = path.string() + (have_format ? " has no data chunk" : " has no fmt chunk");
  return false;
}

size_t WavFileReader::read(float* const* planes, size_t frames) {
  if (file_ == nullptr) return 0;
  size_t done = 0;
  while (done < frames && position_ < frames_) {
    const size_t n = static_cast<size_t>(
        std::min<uint64_t>({frames - done, frames_left(), static_cast<uint64_t>(kReadFrames)}));
    interleaved_.resize(n * channels_);
    if (std::fread(interleaved_.data(), sizeof(float) * channels_, n, file_) != n) {
      position_ = frames_;
      return 0;
    }
    const float* p = interleaved_.data();
    for (size_t f = 0; f < n; ++f)
      for (uint16_t c = 0; c < channels_; ++c) planes[c][done + f] = *p++;
    done += n;
    position_ += n;
  }
  return done;
}

bool read_wav(const std::filesystem::path& path, WavData& data, std::string& error) {
  WavFileReader reader;
  if (!reader.open(path, error)) return false;
  data.sample_rate = reader.sample_rate();
  data.channels.assign(reader.channels(), std::vector<float>(static_cast<size_t>(reader.frames())));
  std::vector<float*> planes;
  for (auto& channel : data.channels) planes.push_back(channel.data());
  if (reader.read(planes.data(), static_cast<size_t>(reader.frames())) != reader.frames()) {
    error = "cannot read " + path.string();
    return false;
  }
  return true;
}

}  // namespace vmec
