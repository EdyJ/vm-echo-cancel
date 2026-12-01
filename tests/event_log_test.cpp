// live::EventLog: lines carry a timestamp, the kind and the text; at the size cap the file
// rotates into numbered files, the oldest beyond `files` is deleted, no file exceeds the cap and
// the lines stay in order across the files; reopening appends.

#include "event_log.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

std::vector<std::string> lines_of(const fs::path& path) {
  std::vector<std::string> lines;
  std::ifstream in(path, std::ios::binary);
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

int number_in(const std::string& line) {
  const size_t at = line.rfind("event ");
  return at == std::string::npos ? -1 : std::stoi(line.substr(at + 6));
}

}  // namespace

int main() {
  const fs::path dir = fs::temp_directory_path() / "vmec_event_log_test";
  fs::remove_all(dir);
  const fs::path file = dir / "logs" / "vm_aec.log";
  constexpr uint64_t kCap = 1000;

  live::EventLog log;
  std::string error;
  expect(log.open(file, kCap, 3, error), "open: " + error);
  for (int i = 0; i < 100; ++i) log.write("test", "event " + std::to_string(i));
  log.close();

  const std::vector<std::string> first = lines_of(file);
  std::printf("first line: %s\n", first.empty() ? "(none)" : first.front().c_str());
  expect(!first.empty() && first.front().size() > 34 && first.front()[4] == '-' &&
             first.front()[10] == ' ' && first.front()[19] == '.' &&
             first.front().substr(23, 13) == "  test      e",
         "line format: timestamp, kind, text");
  expect(fs::exists(dir / "logs" / "vm_aec.1.log") && fs::exists(dir / "logs" / "vm_aec.2.log") &&
             !fs::exists(dir / "logs" / "vm_aec.3.log"),
         "three files: vm_aec.log, .1 and .2");

  std::vector<int> numbers;
  for (const char* name : {"vm_aec.2.log", "vm_aec.1.log", "vm_aec.log"}) {
    const fs::path p = dir / "logs" / name;
    expect(fs::file_size(p) <= kCap, std::string(name) + " within the cap");
    for (const std::string& line : lines_of(p)) numbers.push_back(number_in(line));
  }
  bool consecutive = !numbers.empty() && numbers.back() == 99;
  for (size_t i = 1; i < numbers.size(); ++i) consecutive &= numbers[i] == numbers[i - 1] + 1;
  std::printf("kept events %d-%d in %zu lines\n", numbers.empty() ? -1 : numbers.front(),
              numbers.empty() ? -1 : numbers.back(), numbers.size());
  expect(consecutive, "lines in order across the files, newest last");

  expect(log.open(file, kCap, 3, error), "reopen: " + error);
  log.write("test", "event 100");
  log.close();
  const std::vector<std::string> after = lines_of(file);
  expect(after.size() == first.size() + 1 && number_in(after.back()) == 100, "reopening appends");

  fs::remove_all(dir);
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
