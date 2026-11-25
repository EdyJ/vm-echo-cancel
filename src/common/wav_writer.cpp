#include "wav_writer.h"

#include <share.h>

#include <algorithm>
#include <cstring>

namespace vmec {
namespace {

constexpr uint16_t kFormatIeeeFloat = 3;
constexpr uint16_t kBitsPerSample = 32;
// RIFF header (12) + fmt chunk (8 + 18) + fact chunk (8 + 4) + data chunk header (8).
constexpr uint32_t kHeaderBytes = 58;
constexpr uint64_t kMaxDataBytes = UINT32_MAX - kHeaderBytes;
constexpr size_t kWriteChunkFrames = 4096;

void put16(unsigned char*& p, uint16_t v) {
  std::memcpy(p, &v, 2);
  p += 2;
}
void put32(unsigned char*& p, uint32_t v) {
  std::memcpy(p, &v, 4);
  p += 4;
}
void put_tag(unsigned char*& p, const char (&tag)[5]) {
  std::memcpy(p, tag, 4);
  p += 4;
}

}  // namespace

WavWriter::~WavWriter() { close(); }

bool WavWriter::open(const std::filesystem::path& path, uint32_t sample_rate, uint16_t channels,
                     std::string& error) {
  close();
  path_ = path;
  sample_rate_ = sample_rate;
  channels_ = channels;
  frames_ = 0;
  file_ = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
  if (file_ == nullptr) {
    error = "cannot create " + path.string();
    return false;
  }
  std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);
  interleaved_.assign(kWriteChunkFrames * channels, 0.0f);
  if (!write_header()) {
    error = "cannot write header to " + path.string();
    std::fclose(file_);
    file_ = nullptr;
    return false;
  }
  return true;
}

bool WavWriter::can_append(size_t frames) const {
  const uint64_t bytes = (frames_ + frames) * channels_ * sizeof(float);
  return file_ != nullptr && bytes <= kMaxDataBytes;
}

bool WavWriter::write(const float* const* planes, size_t frames) {
  if (!can_append(frames)) return false;
  for (size_t done = 0; done < frames;) {
    const size_t n = std::min(frames - done, kWriteChunkFrames);
    for (size_t f = 0; f < n; ++f)
      for (uint16_t c = 0; c < channels_; ++c) interleaved_[f * channels_ + c] = planes[c][done + f];
    if (std::fwrite(interleaved_.data(), sizeof(float) * channels_, n, file_) != n) return false;
    done += n;
    frames_ += n;
  }
  return true;
}

bool WavWriter::write_silence(size_t frames) {
  if (!can_append(frames)) return false;
  std::fill(interleaved_.begin(), interleaved_.end(), 0.0f);
  for (size_t done = 0; done < frames;) {
    const size_t n = std::min(frames - done, kWriteChunkFrames);
    if (std::fwrite(interleaved_.data(), sizeof(float) * channels_, n, file_) != n) return false;
    done += n;
    frames_ += n;
  }
  return true;
}

bool WavWriter::write_header() {
  const uint16_t block_align = channels_ * sizeof(float);
  const uint32_t data_bytes = static_cast<uint32_t>(frames_ * block_align);

  unsigned char header[kHeaderBytes];
  unsigned char* p = header;
  put_tag(p, "RIFF");
  put32(p, kHeaderBytes - 8 + data_bytes);
  put_tag(p, "WAVE");
  put_tag(p, "fmt ");
  put32(p, 18);
  put16(p, kFormatIeeeFloat);
  put16(p, channels_);
  put32(p, sample_rate_);
  put32(p, sample_rate_ * block_align);
  put16(p, block_align);
  put16(p, kBitsPerSample);
  put16(p, 0);  // cbSize
  put_tag(p, "fact");
  put32(p, 4);
  put32(p, static_cast<uint32_t>(frames_));
  put_tag(p, "data");
  put32(p, data_bytes);

  const long long end = _ftelli64(file_);
  if (_fseeki64(file_, 0, SEEK_SET) != 0) return false;
  const bool ok = std::fwrite(header, 1, kHeaderBytes, file_) == kHeaderBytes;
  if (end > 0 && _fseeki64(file_, end, SEEK_SET) != 0) return false;
  return ok;
}

bool WavWriter::update_header() {
  if (file_ == nullptr) return false;
  return write_header() && std::fflush(file_) == 0;
}

bool WavWriter::close() {
  if (file_ == nullptr) return true;
  const bool ok = write_header();
  const bool closed = std::fclose(file_) == 0;
  file_ = nullptr;
  return ok && closed;
}

}  // namespace vmec
