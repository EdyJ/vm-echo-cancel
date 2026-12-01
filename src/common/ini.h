#pragma once

#include <string>
#include <vector>

namespace vmec {

// One `key = value` line of an INI file.
struct IniEntry {
  std::string section;  // as written between the brackets; empty before the first header
  int section_index;    // 0 before the first header, then 1, 2, ... for each header in order
  std::string key;
  std::string value;    // from after the first '=' to the end of the line, trimmed
  int line;             // 1-based
};

// Parses UTF-8 INI text: `[section]` headers and `key = value` lines. Blank lines and lines
// starting with ';' or '#' are skipped; there are no comments after a value. A leading UTF-8 BOM
// is ignored. Fails on any other line, naming it.
bool parse_ini(const std::string& text, std::vector<IniEntry>& entries, std::string& error);

}  // namespace vmec
