#include "config.h"

#include "ini.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace live {
namespace {

constexpr int kMaxStreamDelayMs = 500;
constexpr int kBusChannels = 8;

// VBVMR_GetVoicemeeterType 2 and 3. Potato's buffer layout is "Voicemeeter 8" in the SDK header.
constexpr Layout kBanana{"Voicemeeter Banana", 3, 3, 2, true};
constexpr Layout kPotato{"Voicemeeter Potato", 5, 5, 3, false};
// The largest of each, for the settings file.
constexpr int kMaxStrips = 5;
constexpr int kMaxABuses = 5;
constexpr int kMaxBBuses = 3;

std::string upper(std::string s) {
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool parse_int(const std::string& text, int low, int high, int& value) {
  if (text.empty()) return false;
  char* end = nullptr;
  const long v = std::strtol(text.c_str(), &end, 10);
  if (*end != '\0' || v < low || v > high) return false;
  value = static_cast<int>(v);
  return true;
}

bool parse_double(const std::string& text, double& value) {
  if (text.empty()) return false;
  char* end = nullptr;
  value = std::strtod(text.c_str(), &end);
  return *end == '\0';
}

bool read_text(const std::filesystem::path& path, std::string& text) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  text = ss.str();
  return true;
}

bool write_text(const std::filesystem::path& path, const std::string& text, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  out.close();
  if (!out) {
    error = "cannot write " + path.u8string();
    return false;
  }
  return true;
}

std::filesystem::path known_folder(REFKNOWNFOLDERID id) {
  PWSTR path = nullptr;
  std::filesystem::path result;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path)))
    result = std::filesystem::path(path) / "vm-echo-cancel";
  CoTaskMemFree(path);
  return result;
}

// A UTF-8 folder setting with environment variables expanded; empty stays empty.
std::filesystem::path folder_path(const std::string& value) {
  if (value.empty()) return {};
  const std::wstring wide = std::filesystem::u8path(value).wstring();
  const DWORD n = ExpandEnvironmentStringsW(wide.c_str(), nullptr, 0);
  if (n == 0) return std::filesystem::u8path(value);
  std::wstring expanded(n, L'\0');
  ExpandEnvironmentStringsW(wide.c_str(), expanded.data(), n);
  expanded.resize(n - 1);
  return std::filesystem::path(expanded);
}

// "A1".."A9" or "B1".."B9" in any case: the bus letter, upper case, and its number.
bool parse_bus(const std::string& bus, char& kind, int& number) {
  const std::string name = upper(bus);
  if (name.size() != 2 || (name[0] != 'A' && name[0] != 'B') || name[1] < '1' || name[1] > '9')
    return false;
  kind = name[0];
  number = name[1] - '0';
  return true;
}

const char* stage_key(DelayState::Stage stage) { return stage_name(stage); }

bool parse_stage(const std::string& text, DelayState::Stage& stage) {
  for (DelayState::Stage s : {DelayState::Stage::FirstRun, DelayState::Stage::Settling,
                              DelayState::Stage::Learned})
    if (text == stage_key(s)) {
      stage = s;
      return true;
    }
  return false;
}

}  // namespace

// src/live/vm_aec.default.ini, embedded at configure time.
const char* const kDefaultConfigText =
#include "default_config.inc"
    ;

bool parse_config(const std::string& text, Config& config, std::string& error) {
  std::vector<vmec::IniEntry> entries;
  if (!vmec::parse_ini(text, entries, error)) return false;
  for (const vmec::IniEntry& e : entries) {
    const std::string where = "line " + std::to_string(e.line) + ": ";
    const std::string name = e.section + "." + e.key;
    if (name == "routing.strip") {
      if (!parse_int(e.value, 1, kMaxStrips, config.strip)) {
        error = where + "strip must be 1-" + std::to_string(kMaxStrips);
        return false;
      }
    } else if (name == "routing.reference") {
      char kind = 0;
      int number = 0;
      if (!parse_bus(e.value, kind, number) || number > (kind == 'A' ? kMaxABuses : kMaxBBuses)) {
        error = where + "reference must be A1-A" + std::to_string(kMaxABuses) + " or B1-B" +
                std::to_string(kMaxBBuses);
        return false;
      }
      config.reference = upper(e.value);
    } else if (name == "aec.stream_delay") {
      int ms = 0;
      if (upper(e.value) == "AUTO") {
        config.stream_delay_ms.reset();
      } else if (parse_int(e.value, 0, kMaxStreamDelayMs, ms)) {
        config.stream_delay_ms = ms;
      } else {
        error = where + "stream_delay must be auto or 0-" + std::to_string(kMaxStreamDelayMs);
        return false;
      }
    } else if (name == "aec.nearend_threshold") {
      double threshold = 0.0;
      if (!parse_double(e.value, threshold) || !(threshold >= 0.0 && threshold <= 1.0)) {
        error = where + "nearend_threshold must be 0-1";
        return false;
      }
      config.nearend_threshold = threshold;
    } else if (name == "ns.engine") {
      if (!vmec::parse_ns_engine(lower(e.value), config.ns.engine)) {
        error = where + "engine must be rnnoise, webrtc or off";
        return false;
      }
    } else if (name == "ns.level") {
      if (!vmec::parse_ns_level(lower(e.value), config.ns.level)) {
        error = where + "level must be low, moderate, high or very_high";
        return false;
      }
    } else if (name == "replay.seconds") {
      if (!parse_int(e.value, 10, 600, config.replay_seconds)) {
        error = where + "seconds must be 10-600";
        return false;
      }
    } else if (name == "replay.folder") {
      config.replay_folder = folder_path(e.value);
    } else if (name == "log.folder") {
      config.log_folder = folder_path(e.value);
    } else if (name == "log.max_size_kb") {
      if (!parse_int(e.value, 16, 102400, config.log_max_size_kb)) {
        error = where + "max_size_kb must be 16-102400";
        return false;
      }
    } else if (name == "log.files") {
      if (!parse_int(e.value, 1, 20, config.log_files)) {
        error = where + "files must be 1-20";
        return false;
      }
    } else {
      error = where + "unknown setting " + e.key + " in [" + e.section + "]";
      return false;
    }
  }
  return true;
}

bool load_config(const std::filesystem::path& path, Config& config, bool& created,
                 std::string& error) {
  created = false;
  std::string text;
  if (!std::filesystem::exists(path)) {
    if (!write_text(path, kDefaultConfigText, error)) return false;
    created = true;
  }
  if (!read_text(path, text)) {
    error = "cannot read " + path.u8string();
    return false;
  }
  if (!parse_config(text, config, error)) {
    error = path.u8string() + ", " + error;
    return false;
  }
  return true;
}

const Layout* layout_for(long type) {
  switch (type) {
    case 2: return &kBanana;
    case 3: return &kPotato;
    default: return nullptr;
  }
}

const Layout& banana_layout() { return kBanana; }

bool strip_channels(const Layout& layout, int strip, probe::Probe::Channels& channels) {
  if (strip < 1 || strip > layout.strips) return false;
  channels = {2 * (strip - 1), 2 * (strip - 1) + 1};
  return true;
}

int bus_index(const Layout& layout, const std::string& bus) {
  char kind = 0;
  int number = 0;
  if (!parse_bus(bus, kind, number)) return -1;
  if (kind == 'A') return number <= layout.a_buses ? number - 1 : -1;
  return number <= layout.b_buses ? layout.a_buses + number - 1 : -1;
}

bool bus_channels(const Layout& layout, const std::string& bus, probe::Probe::Channels& channels) {
  const int index = bus_index(layout, bus);
  if (index < 0) return false;
  channels = {kBusChannels * index, kBusChannels * index + 1};
  return true;
}

bool bus_is_physical(const std::string& bus) {
  char kind = 0;
  int number = 0;
  return parse_bus(bus, kind, number) && kind == 'A';
}

std::string refusal(long type, const Config& config, bool strip_given, bool ref_given) {
  const Layout* layout = layout_for(type);
  if (layout == nullptr)
    return (type == 1 ? std::string("VoiceMeeter (basic)")
                      : "VoiceMeeter type " + std::to_string(type)) +
           " is not supported; vm_aec needs Banana or Potato";
  probe::Probe::Channels channels{};
  if (!strip_given && !strip_channels(*layout, config.strip, channels))
    return "strip " + std::to_string(config.strip) + " does not exist in " + layout->name;
  if (!ref_given && !bus_channels(*layout, config.reference, channels))
    return "bus " + config.reference + " does not exist in " + layout->name;
  return "";
}

std::filesystem::path roaming_folder() { return known_folder(FOLDERID_RoamingAppData); }
std::filesystem::path local_folder() { return known_folder(FOLDERID_LocalAppData); }

bool StateFile::load(const std::filesystem::path& path, std::string& error) {
  entries_.clear();
  std::string text;
  if (!std::filesystem::exists(path)) return true;
  if (!read_text(path, text)) {
    error = "cannot read " + path.u8string();
    return false;
  }
  if (!parse(text, error)) {
    error = path.u8string() + ", " + error;
    return false;
  }
  return true;
}

bool StateFile::parse(const std::string& text, std::string& error) {
  entries_.clear();
  std::vector<vmec::IniEntry> lines;
  if (!vmec::parse_ini(text, lines, error)) return false;
  int section = -1;
  for (const vmec::IniEntry& e : lines) {
    const std::string where = "line " + std::to_string(e.line) + ": ";
    if (e.section != "pair") {
      error = where + "outside a [pair] section";
      return false;
    }
    if (e.section_index != section) {
      section = e.section_index;
      entries_.emplace_back();
    }
    Entry& entry = entries_.back();
    DelayState& s = entry.state;
    bool ok = true;
    if (e.key == "strip_device") entry.pair.strip_device = e.value;
    else if (e.key == "reference_device") entry.pair.reference_device = e.value;
    else if (e.key == "updated") entry.updated = e.value;
    else if (e.key == "stage") ok = parse_stage(e.value, s.stage);
    else if (e.key == "stream_delay_ms") ok = parse_int(e.value, 0, kMaxStreamDelayMs, s.stream_delay_ms);
    else if (e.key == "far_end_ms") ok = parse_int(e.value, 0, 4 * kMaxStreamDelayMs, s.far_end_ms);
    else if (e.key == "stage_seconds") ok = parse_double(e.value, s.stage_seconds);
    else if (e.key == "stage_windows") ok = parse_int(e.value, 0, 1 << 30, s.stage_windows);
    else if (e.key == "lowest_ms") {
      double v = 0.0;
      if (e.value.empty()) s.lowest_ms.reset();
      else if ((ok = parse_double(e.value, v))) s.lowest_ms = v;
    } else {
      error = where + "unknown key " + e.key;
      return false;
    }
    if (!ok) {
      error = where + "invalid " + e.key;
      return false;
    }
  }
  return true;
}

std::string StateFile::text() const {
  std::string out =
      "; Stream delay learned by vm_aec for each pair of mic and speaker devices.\n"
      "; Written by vm_aec; delete a [pair] section to make it learn that pair again.\n";
  for (const Entry& e : entries_)
    out += "\n[pair]\nstrip_device = " + e.pair.strip_device +
           "\nreference_device = " + e.pair.reference_device + "\n" + state_text(e.state) +
           "updated = " + e.updated + "\n";
  return out;
}

std::string StateFile::state_text(const DelayState& s) {
  char numbers[256];
  std::snprintf(numbers, sizeof numbers,
                "stage = %s\nstream_delay_ms = %d\nfar_end_ms = %d\nstage_seconds = %.0f\n"
                "stage_windows = %d\n",
                stage_key(s.stage), s.stream_delay_ms, s.far_end_ms, s.stage_seconds,
                s.stage_windows);
  char lowest[32] = "";
  if (s.lowest_ms) std::snprintf(lowest, sizeof lowest, "%.1f", *s.lowest_ms);
  return std::string(numbers) + "lowest_ms = " + lowest + "\n";
}

bool StateFile::store(const std::filesystem::path& path, const DevicePair& pair,
                      const DelayState& state, const std::string& updated, std::string& error) {
  if (!pair.complete()) return true;
  const auto saved = find(pair);
  if (saved && state_text(*saved) == state_text(state)) return true;
  put(pair, state, updated);
  return save(path, error);
}

bool StateFile::save(const std::filesystem::path& path, std::string& error) const {
  std::filesystem::path temporary = path;
  temporary += ".tmp";
  if (!write_text(temporary, text(), error)) return false;
  if (!MoveFileExW(temporary.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    error = "cannot replace " + path.u8string() + " (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  return true;
}

std::optional<DelayState> StateFile::find(const DevicePair& pair) const {
  if (!pair.complete()) return std::nullopt;
  for (const Entry& e : entries_)
    if (e.pair == pair) return e.state;
  return std::nullopt;
}

void StateFile::put(const DevicePair& pair, const DelayState& state, const std::string& updated) {
  if (!pair.complete()) return;
  auto it = std::find_if(entries_.begin(), entries_.end(),
                         [&](const Entry& e) { return e.pair == pair; });
  if (it != entries_.end()) entries_.erase(it);
  entries_.insert(entries_.begin(), Entry{pair, state, updated});
  if (entries_.size() > kMaxPairs) entries_.resize(kMaxPairs);
}

}  // namespace live
