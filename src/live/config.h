#pragma once

#include "auto_delay.h"
#include "noise_suppressor.h"
#include "probe.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace live {

// vm_aec's settings file, vm_aec.ini. Command-line options override it.
struct Config {
  int strip = 1;                        // hardware input strip processed, 1-5
  std::string reference = "A1";         // bus used as the echo reference, A1-A5 or B1-B3
  std::optional<int> stream_delay_ms;   // fixed; unset: auto
  double nearend_threshold = 0.25;      // echo to near-end power ratio, 0-1
  vmec::NsSettings ns{vmec::NsEngine::kRnnoise, vmec::NsLevel::kModerate};
  int replay_seconds = 60;             // kept in memory for a replay save
  std::filesystem::path replay_folder;  // empty: local_folder() / "replays"
  std::filesystem::path log_folder;     // empty: local_folder() / "logs"
  int log_max_size_kb = 1024;           // per file, before rotation
  int log_files = 5;                    // vm_aec.log and its rotated copies
};

// The commented file vm_aec writes when there is none: every setting at its default.
extern const char* const kDefaultConfigText;

// Settings not in `text` keep their value in `config`. Fails on unknown sections or keys and on
// invalid values, naming the line.
bool parse_config(const std::string& text, Config& config, std::string& error);

// Reads `path` into `config`; writes kDefaultConfigText there first when the file does not exist.
bool load_config(const std::filesystem::path& path, Config& config, bool& created,
                 std::string& error);

// A VoiceMeeter type's hardware strips and buses. Insert channels (L, R): hardware strip n at
// 2(n-1), 2(n-1)+1 in the input insert; buses A1, A2, ..., then B1, B2, ..., 8 channels each from 0
// in the output insert.
struct Layout {
  const char* name;
  int strips;     // hardware inputs
  int a_buses;    // physical buses, A1..
  int b_buses;    // virtual buses, B1..
  bool verified;  // channel positions checked on a running VoiceMeeter; otherwise the SDK header's
};

// VBVMR_GetVoicemeeterType's 2 (Banana) and 3 (Potato); nullptr for basic VoiceMeeter (1) and
// unknown types.
const Layout* layout_for(long type);
// The layout assumed before VoiceMeeter answers.
const Layout& banana_layout();

// The strip's or bus's insert channels in `layout`; false if it has no such strip or bus.
bool strip_channels(const Layout& layout, int strip, probe::Probe::Channels& channels);
bool bus_channels(const Layout& layout, const std::string& bus, probe::Probe::Channels& channels);
// Bus[i] in VoiceMeeter's parameter names, or -1 if `layout` has no such bus.
int bus_index(const Layout& layout, const std::string& bus);
// An A bus, which drives a device.
bool bus_is_physical(const std::string& bus);
// Why vm_aec does not register with VoiceMeeter of `type` under `config`: a type without a layout,
// or a strip or bus it lacks unless its channels are given (`strip_given`, `ref_given`). Empty if
// it may register.
std::string refusal(long type, const Config& config, bool strip_given, bool ref_given);

// %APPDATA%\vm-echo-cancel, for the settings file; %LOCALAPPDATA%\vm-echo-cancel, for what vm_aec
// writes. Empty if Windows does not report the folder.
std::filesystem::path roaming_folder();
std::filesystem::path local_folder();

// The mic and speaker devices a learned delay belongs to: the strip's and the reference bus's
// devices as VoiceMeeter names them, in UTF-8. An empty name is a strip or bus without a device,
// or a name VoiceMeeter did not return.
struct DevicePair {
  std::string strip_device;
  std::string reference_device;
  bool operator==(const DevicePair& other) const {
    return strip_device == other.strip_device && reference_device == other.reference_device;
  }
  // Both names known: a delay can be learned for the pair.
  bool complete() const { return !strip_device.empty() && !reference_device.empty(); }
};

// state.ini: the learned delay per device pair, written by vm_aec as UTF-8.
class StateFile {
 public:
  static constexpr size_t kMaxPairs = 16;

  // A missing file is an empty state.
  bool load(const std::filesystem::path& path, std::string& error);
  bool parse(const std::string& text, std::string& error);
  // Through a temporary file in the same folder, replacing the old one.
  bool save(const std::filesystem::path& path, std::string& error) const;
  std::string text() const;

  std::optional<DelayState> find(const DevicePair& pair) const;
  // Stores `state` for `pair` as of `updated` (local "yyyy-mm-dd hh:mm:ss"); keeps the kMaxPairs
  // most recently updated pairs. An incomplete pair is not stored.
  void put(const DevicePair& pair, const DelayState& state, const std::string& updated);
  // put() and save(), unless the pair's entry would read the same in the file: then the file is
  // left untouched. A learned state changes only when its delay moves.
  bool store(const std::filesystem::path& path, const DevicePair& pair, const DelayState& state,
             const std::string& updated, std::string& error);
  size_t size() const { return entries_.size(); }

 private:
  // An entry's lines after the device names, as the file holds them.
  static std::string state_text(const DelayState& state);

  struct Entry {
    DevicePair pair;
    DelayState state;
    std::string updated;
  };
  std::vector<Entry> entries_;
};

}  // namespace live
