#include "ini.h"

#include <sstream>

namespace vmec {
namespace {

std::string trim(const std::string& s) {
  const char* const space = " \t\r";
  const size_t first = s.find_first_not_of(space);
  if (first == std::string::npos) return "";
  return s.substr(first, s.find_last_not_of(space) - first + 1);
}

}  // namespace

bool parse_ini(const std::string& text, std::vector<IniEntry>& entries, std::string& error) {
  entries.clear();
  std::istringstream in(text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? text.substr(3) : text);
  std::string section;
  int section_index = 0;
  int number = 0;
  for (std::string raw; std::getline(in, raw);) {
    ++number;
    const std::string line = trim(raw);
    if (line.empty() || line[0] == ';' || line[0] == '#') continue;
    if (line[0] == '[') {
      if (line.back() != ']' || line.size() < 3) {
        error = "line " + std::to_string(number) + ": expected [section]";
        return false;
      }
      section = trim(line.substr(1, line.size() - 2));
      ++section_index;
      continue;
    }
    const size_t equals = line.find('=');
    if (equals == std::string::npos || trim(line.substr(0, equals)).empty()) {
      error = "line " + std::to_string(number) + ": expected key = value";
      return false;
    }
    entries.push_back({section, section_index, trim(line.substr(0, equals)),
                       trim(line.substr(equals + 1)), number});
  }
  return true;
}

}  // namespace vmec
