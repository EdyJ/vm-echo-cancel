#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace live {

// vm_aec's event log: one UTF-8 line per event, "yyyy-mm-dd hh:mm:ss.mmm  kind      text", local
// time. Before a line would take the file past max_bytes, it is renamed <stem>.1<ext>, older files
// move up to <stem>.<files - 1><ext> and the oldest is deleted. Appends to an existing file.
// Thread-safe; not real-time safe.
class EventLog {
 public:
  EventLog() = default;
  ~EventLog() { close(); }
  EventLog(const EventLog&) = delete;
  EventLog& operator=(const EventLog&) = delete;

  bool open(const std::filesystem::path& file, uint64_t max_bytes, int files, std::string& error);
  void write(const std::string& kind, const std::string& text);
  void close();

  bool is_open() const { return file_ != nullptr; }
  const std::filesystem::path& path() const { return path_; }

  // The local time as the log writes it.
  static std::string timestamp();

 private:
  std::filesystem::path numbered(int n) const;
  void rotate();

  std::mutex mutex_;
  FILE* file_ = nullptr;
  std::filesystem::path path_;
  uint64_t max_bytes_ = 0;
  int files_ = 1;
  uint64_t size_ = 0;
};

}  // namespace live
