// live::EventLog: lines carry a timestamp, the kind and the text; at the size cap the file
// rotates into numbered files, the oldest beyond `files` is deleted, no file exceeds the cap and
// the lines stay in order across the files; reopening appends. A viewer holding vm_aec.log or
// vm_aec.1.log without delete sharing stops rotation without losing a line, with one error line,
// and rotation resumes once it lets go.

#include "event_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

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

// Opens `path` for reading as a viewer that does not share delete access.
HANDLE hold(const fs::path& path) {
  return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// Event numbers across the files, oldest first, and the error lines.
std::vector<int> numbers_in(const fs::path& dir, int& errors) {
  std::vector<int> numbers;
  errors = 0;
  for (const char* name : {"vm_aec.2.log", "vm_aec.1.log", "vm_aec.log"})
    for (const std::string& line : lines_of(dir / name)) {
      if (line.find("  error     ") != std::string::npos) ++errors;
      else numbers.push_back(number_in(line));
    }
  return numbers;
}

bool consecutive_from_zero(const std::vector<int>& numbers, int last) {
  bool ok = !numbers.empty() && numbers.back() == last;
  for (size_t i = 0; i < numbers.size(); ++i) ok &= numbers[i] == static_cast<int>(i);
  return ok;
}

// A viewer holding vm_aec.log, then vm_aec.1.log, across rotations: the log keeps growing with one
// error line and loses nothing; rotation resumes once the viewer lets go.
void test_held_open() {
  const fs::path dir = fs::temp_directory_path() / "vmec_event_log_held";
  fs::remove_all(dir);
  const fs::path file = dir / "vm_aec.log";
  live::EventLog log;
  std::string error;
  expect(log.open(file, 1000, 3, error), "open: " + error);
  int n = 0;
  for (; n < 10; ++n) log.write("test", "event " + std::to_string(n));

  HANDLE viewer = hold(file);
  expect(viewer != INVALID_HANDLE_VALUE, "viewer holds vm_aec.log");
  for (; n < 60; ++n) log.write("test", "event " + std::to_string(n));
  int errors = 0;
  std::vector<int> numbers = numbers_in(dir, errors);
  std::printf("held vm_aec.log: %zu events, %d error lines, vm_aec.log %llu bytes\n",
              numbers.size(), errors, static_cast<unsigned long long>(fs::file_size(file)));
  expect(!fs::exists(dir / "vm_aec.1.log") && consecutive_from_zero(numbers, 59) && errors == 1,
         "no rotation while held: every event kept, one error line");
  CloseHandle(viewer);

  log.write("test", "event " + std::to_string(n++));
  expect(fs::exists(dir / "vm_aec.1.log") && lines_of(file).size() == 1,
         "rotates at the next line once released");

  viewer = hold(dir / "vm_aec.1.log");
  for (; n < 100; ++n) log.write("test", "event " + std::to_string(n));
  numbers = numbers_in(dir, errors);
  std::printf("held vm_aec.1.log: %zu events, %d error lines\n", numbers.size(), errors);
  expect(consecutive_from_zero(numbers, 99) && errors == 2,
         "vm_aec.1.log held: every event kept, one more error line");
  CloseHandle(viewer);
  log.write("test", "event " + std::to_string(n++));
  log.close();
  numbers = numbers_in(dir, errors);
  expect(lines_of(file).size() == 1 && numbers.back() == 100, "rotates again once released");

  bool leftovers = false;
  for (const auto& entry : fs::directory_iterator(dir))
    leftovers |= entry.path().filename().u8string().find("rotating") != std::string::npos;
  expect(!leftovers, "no staged file left behind");
  fs::remove_all(dir);
}

}  // namespace

int main() {
  test_held_open();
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
