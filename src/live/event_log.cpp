#include "event_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <share.h>

namespace live {

std::string EventLog::timestamp() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char text[32];
  std::snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear, st.wMonth,
                st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  return text;
}

bool EventLog::open(const std::filesystem::path& file, uint64_t max_bytes, int files,
                    std::string& error) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_ != nullptr) std::fclose(file_);
  path_ = file;
  max_bytes_ = max_bytes;
  files_ = files < 1 ? 1 : files;
  std::error_code ec;
  std::filesystem::create_directories(path_.parent_path(), ec);
  // Others may read the log while it is written.
  file_ = _wfsopen(path_.c_str(), L"ab", _SH_DENYWR);
  if (file_ == nullptr) {
    error = "cannot open " + path_.u8string();
    return false;
  }
  _fseeki64(file_, 0, SEEK_END);
  size_ = static_cast<uint64_t>(_ftelli64(file_));
  return true;
}

void EventLog::close() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_ != nullptr) std::fclose(file_);
  file_ = nullptr;
}

std::filesystem::path EventLog::numbered(int n) const {
  std::filesystem::path p = path_.parent_path() / path_.stem();
  p += "." + std::to_string(n);
  p += path_.extension();
  return p;
}

bool EventLog::rotate(std::string& failure) {
  std::fclose(file_);
  file_ = nullptr;
  namespace fs = std::filesystem;
  std::error_code ec, ignored;
  bool moved = false;
  if (files_ > 1) {
    // The log moves aside first, so that nothing else moves unless it can; a name of its own keeps
    // any earlier leftover.
    fs::path staged = path_;
    staged += ".rotating-" + std::to_string(GetTickCount64());
    fs::rename(path_, staged, ec);
    if (!ec) {
      fs::remove(numbered(files_ - 1), ignored);
      for (int n = files_ - 2; n >= 1; --n) fs::rename(numbered(n), numbered(n + 1), ignored);
      fs::rename(staged, numbered(1), ec);
      if (ec) fs::rename(staged, path_, ignored);
      moved = !ec;
    }
  } else {
    fs::remove(path_, ec);
    moved = !ec;
  }
  if (!moved) failure = ec.message();
  file_ = _wfsopen(path_.c_str(), moved ? L"wb" : L"ab", _SH_DENYWR);
  size_ = 0;
  if (file_ != nullptr && !moved) {
    _fseeki64(file_, 0, SEEK_END);
    size_ = static_cast<uint64_t>(_ftelli64(file_));
  }
  return moved;
}

void EventLog::append(const std::string& line) {
  std::fwrite(line.data(), 1, line.size(), file_);
  std::fflush(file_);
  size_ += line.size();
}

std::string EventLog::line(const std::string& kind, const std::string& text) {
  char head[48];
  std::snprintf(head, sizeof head, "%s  %-9s ", timestamp().c_str(), kind.c_str());
  return head + text + "\n";
}

void EventLog::write(const std::string& kind, const std::string& text) {
  const std::string entry = line(kind, text);
  std::lock_guard<std::mutex> lock(mutex_);
  if (file_ == nullptr) return;
  if (size_ > 0 && size_ + entry.size() > max_bytes_) {
    std::string failure;
    const bool rotated = rotate(failure);
    if (file_ == nullptr) return;
    if (!rotated && !rotation_failed_)
      append(line("error", "cannot rotate " + path_.filename().u8string() + " (" + failure +
                               "); appending to it until it can"));
    rotation_failed_ = !rotated;
  }
  append(entry);
}

}  // namespace live
