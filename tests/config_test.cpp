// vm_aec's settings and state files:
// - the default settings text parses to the defaults; values, case and a UTF-8 BOM; unknown keys and
//   invalid values fail and name the line;
// - Banana's and Potato's channel layouts for strips and buses, none for basic VoiceMeeter or an
//   unknown type; strips 1-5 and buses A1-A5, B1-B3 in the settings;
// - registration refused for basic VoiceMeeter, an unknown type, and a strip or bus the type lacks
//   unless its channels are given;
// - load_config() writes the default file when there is none;
// - state.ini: two device pairs with non-ASCII names and an '=' in a name, every field, round trip
//   through save() and load(); put() replaces a pair and keeps the 16 most recent;
// - state.ini with the reference machine's device names, "Micrófono (Logi C270 HD WebCam)" and
//   "Altavoces (USB Audio 2.0)": written as UTF-8 and read back byte for byte; a pair with an
//   empty device name is neither stored nor found;
// - store() leaves state.ini untouched while a learned state is unchanged, also after a reload,
//   and writes it when the delay moves.

#include "aec_processor.h"
#include "config.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace {

using live::Config;
using live::DelayState;
using live::DevicePair;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

bool fails_with(const std::string& text, const std::string& needle) {
  Config config;
  std::string error;
  const bool ok = live::parse_config(text, config, error);
  std::printf("  \"%s\" -> %s\n", needle.c_str(), ok ? "accepted" : error.c_str());
  return !ok && error.find(needle) != std::string::npos;
}

void test_config() {
  Config config;
  std::string error;
  expect(live::parse_config(live::kDefaultConfigText, config, error) && config.strip == 1 &&
             config.reference == "A1" && !config.stream_delay_ms,
         "default text gives strip 1, A1, auto");

  Config custom;
  expect(live::parse_config("\xEF\xBB\xBF[routing]\nstrip = 2\nreference = b1\n[aec]\n"
                            "stream_delay = 48\n",
                            custom, error) &&
             custom.strip == 2 && custom.reference == "B1" && custom.stream_delay_ms == 48,
         "strip 2, b1, fixed 48 ms with a BOM");
  expect(live::parse_config("[aec]\nstream_delay = AUTO\n", custom, error) &&
             !custom.stream_delay_ms && custom.strip == 2,
         "AUTO; other settings keep their value");
  const vmec::AecSettings recommended = vmec::recommended_aec_settings();
  const auto nearend_threshold = [](const webrtc::EchoCanceller3Config& c) {
    return c.suppressor.dominant_nearend_detection.enr_threshold;
  };
  expect(config.nearend_threshold == nearend_threshold(recommended.aec3) &&
             config.nearend_threshold == nearend_threshold(*recommended.aec3_multichannel),
         "near-end threshold default: the recommended settings'");
  expect(live::parse_config("[aec]\nnearend_threshold = 0.1\n", custom, error) &&
             custom.nearend_threshold == 0.1,
         "near-end threshold 0.1");
  vmec::AecSettings changed = recommended;
  vmec::set_nearend_threshold(changed, 0.1f);
  expect(nearend_threshold(changed.aec3) == 0.1f &&
             nearend_threshold(*changed.aec3_multichannel) == 0.1f,
         "near-end threshold set in both AEC3 configurations");

  Config log;
  expect(live::parse_config("[log]\nfolder = D:\\Registros\\Micr\xC3\xB3" "fono\nmax_size_kb = 64\n"
                            "files = 3\n",
                            log, error) &&
             log.log_folder.wstring() == L"D:\\Registros\\Micr\u00F3fono" &&
             log.log_max_size_kb == 64 && log.log_files == 3,
         "log folder read as UTF-8, size and files");
  expect(live::parse_config("[log]\nfolder = %SystemRoot%\\logs\n", log, error) &&
             log.log_folder.wstring().find(L'%') == std::wstring::npos &&
             log.log_folder.filename() == "logs",
         "environment variables expanded in the log folder");
  expect(config.log_folder.empty() && config.log_max_size_kb == 1024 && config.log_files == 5,
         "log defaults");
  expect(config.replay_seconds == 60 && config.replay_folder.empty(), "replay defaults");
  expect(config.ns.engine == vmec::NsEngine::kRnnoise && config.ns.level == vmec::NsLevel::kModerate,
         "noise suppression defaults: rnnoise, moderate");
  Config ns;
  expect(live::parse_config("[ns]\nengine = WebRTC\nlevel = very_high\n", ns, error) &&
             ns.ns.engine == vmec::NsEngine::kWebRtc && ns.ns.level == vmec::NsLevel::kVeryHigh,
         "noise suppression webrtc, very_high");
  expect(live::parse_config("[ns]\nengine = off\n", ns, error) && ns.ns.engine == vmec::NsEngine::kOff,
         "noise suppression off");
  Config replay;
  expect(live::parse_config("[replay]\nseconds = 120\nfolder = %SystemRoot%\\replays\n", replay,
                            error) &&
             replay.replay_seconds == 120 && replay.replay_folder.filename() == "replays",
         "replay seconds and folder");

  std::printf("rejected:\n");
  expect(fails_with("[log]\nfiles = 0\n", "files must be"), "0 log files rejected");
  expect(fails_with("[replay]\nseconds = 5\n", "seconds must be"), "5 s replay rejected");
  expect(fails_with("[routing]\nstrip = 6\n", "line 2: strip must be 1-5"), "strip 6 rejected");
  expect(fails_with("[routing]\nreference = A6\n", "reference must be A1-A5 or B1-B3"),
         "A6 rejected");
  expect(fails_with("[routing]\nreference = B4\n", "reference must be"), "B4 rejected");
  expect(fails_with("[routing]\nreference = C1\n", "reference must be"), "C1 rejected");
  expect(fails_with("[aec]\nstream_delay = 501\n", "stream_delay must be"), "501 ms rejected");
  expect(fails_with("[aec]\nstream_delay = 44 ms\n", "stream_delay must be"), "44 ms rejected");
  expect(fails_with("[aec]\nnearend_threshold = 1.5\n", "nearend_threshold must be 0-1"),
         "near-end threshold 1.5 rejected");
  expect(fails_with("[aec]\nnearend_threshold = 0,1\n", "nearend_threshold must be 0-1"),
         "decimal comma rejected");
  expect(fails_with("[aec]\n\nstreamdelay = 44\n", "line 3: unknown setting"), "typo rejected");
  expect(fails_with("[routing\n", "line 1"), "bad header rejected");
  expect(fails_with("[ns]\nengine = deepfilter\n", "engine must be"), "unknown engine rejected");
  expect(fails_with("[ns]\nlevel = max\n", "level must be"), "unknown level rejected");
  expect(fails_with("strip\n", "expected key = value"), "line without = rejected");

  Config potato;
  expect(live::parse_config("[routing]\nstrip = 5\nreference = b3\n", potato, error) &&
             potato.strip == 5 && potato.reference == "B3",
         "Potato's strip 5 and B3 accepted");
}

void test_channels() {
  expect(live::layout_for(1) == nullptr && live::layout_for(0) == nullptr &&
             live::layout_for(4) == nullptr,
         "basic VoiceMeeter and unknown types have no layout");
  const live::Layout* banana = live::layout_for(2);
  const live::Layout* potato = live::layout_for(3);
  expect(banana == &live::banana_layout() && banana->verified, "type 2 is Banana, verified");
  expect(potato != nullptr && !potato->verified, "type 3 is Potato, from the SDK header");
  if (banana == nullptr || potato == nullptr) return;

  probe::Probe::Channels c{};
  expect(live::strip_channels(*banana, 1, c) && c[0] == 0 && c[1] == 1, "Banana strip 1 = 0, 1");
  expect(live::strip_channels(*banana, 3, c) && c[0] == 4 && c[1] == 5, "Banana strip 3 = 4, 5");
  expect(!live::strip_channels(*banana, 4, c), "Banana: no strip 4");
  expect(live::bus_channels(*banana, "A1", c) && c[0] == 0 && c[1] == 1, "Banana A1 = 0, 1");
  expect(live::bus_channels(*banana, "B1", c) && c[0] == 24 && c[1] == 25, "Banana B1 = 24, 25");
  expect(live::bus_channels(*banana, "B2", c) && c[0] == 32 && c[1] == 33, "Banana B2 = 32, 33");
  expect(!live::bus_channels(*banana, "A4", c) && !live::bus_channels(*banana, "B3", c),
         "Banana: no A4, no B3");
  expect(live::bus_index(*banana, "a3") == 2 && live::bus_index(*banana, "B2") == 4,
         "Banana A3 is Bus[2], B2 Bus[4]");

  expect(live::strip_channels(*potato, 5, c) && c[0] == 8 && c[1] == 9, "Potato strip 5 = 8, 9");
  expect(!live::strip_channels(*potato, 6, c), "Potato: no strip 6");
  expect(live::bus_channels(*potato, "A1", c) && c[0] == 0 && c[1] == 1, "Potato A1 = 0, 1");
  expect(live::bus_channels(*potato, "A5", c) && c[0] == 32 && c[1] == 33, "Potato A5 = 32, 33");
  expect(live::bus_channels(*potato, "B1", c) && c[0] == 40 && c[1] == 41, "Potato B1 = 40, 41");
  expect(live::bus_channels(*potato, "B3", c) && c[0] == 56 && c[1] == 57, "Potato B3 = 56, 57");
  expect(live::bus_index(*potato, "B1") == 5 && live::bus_index(*potato, "B3") == 7,
         "Potato B1 is Bus[5], B3 Bus[7]");

  expect(live::bus_is_physical("A5") && !live::bus_is_physical("B1"), "A buses physical, B virtual");
}

void test_refusal() {
  Config config;
  expect(live::refusal(2, config, false, false).empty() &&
             live::refusal(3, config, false, false).empty(),
         "strip 1 and A1 on Banana and Potato");
  const std::string basic = live::refusal(1, config, false, false);
  std::printf("  type 1 -> %s\n", basic.c_str());
  expect(basic.find("VoiceMeeter (basic) is not supported") == 0, "basic VoiceMeeter refused");
  expect(live::refusal(9, config, true, true).find("type 9 is not supported") != std::string::npos,
         "an unknown type refused, channels given or not");
  config.strip = 4;
  config.reference = "B3";
  const std::string strip4 = live::refusal(2, config, false, false);
  std::printf("  Banana, strip 4 -> %s\n", strip4.c_str());
  expect(strip4 == "strip 4 does not exist in Voicemeeter Banana", "Banana: strip 4 refused");
  expect(live::refusal(2, config, true, false) == "bus B3 does not exist in Voicemeeter Banana",
         "Banana: B3 refused");
  expect(live::refusal(2, config, true, true).empty(), "channels given: not checked");
  expect(live::refusal(3, config, false, false).empty(), "Potato: strip 4 and B3");
}

void test_load_creates() {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / "vmec_config_test";
  std::filesystem::remove_all(dir);
  Config config;
  bool created = false;
  std::string error;
  expect(live::load_config(dir / "vm_aec.ini", config, created, error) && created &&
             std::filesystem::exists(dir / "vm_aec.ini"),
         "load_config writes the default file");
  expect(live::load_config(dir / "vm_aec.ini", config, created, error) && !created,
         "and reads it the next time");
  std::filesystem::remove_all(dir);
}

void test_state() {
  const DevicePair c270{"Microphone (C270 HD WEBCAM)", "Speakers (Sound Blaster X4)"};
  const DevicePair other{"Micr\xC3\xB3" "fono = USB", "Altavoces (Realtek\xC2\xAE Audio)"};
  DelayState learned;
  learned.stage = DelayState::Stage::Learned;
  learned.stream_delay_ms = 44;
  learned.far_end_ms = 128;
  learned.lowest_ms = 48.6;
  DelayState settling;
  settling.stage = DelayState::Stage::Settling;
  settling.stream_delay_ms = 108;
  settling.far_end_ms = 204;
  settling.stage_seconds = 1800.0;
  settling.stage_windows = 57;
  settling.lowest_ms = 120.2;

  live::StateFile file;
  file.put(c270, settling, "2026-12-01 09:00:00");
  file.put(other, settling, "2026-12-01 09:30:00");
  file.put(c270, learned, "2026-12-01 10:00:00");
  expect(file.size() == 2, "put replaces a pair");

  const std::filesystem::path path = std::filesystem::temp_directory_path() / "vmec_state_test.ini";
  std::string error;
  live::StateFile read;
  expect(file.save(path, error) && read.load(path, error), "save and load: " + error);
  std::printf("state.ini:\n%s", read.text().c_str());
  const auto a = read.find(c270);
  const auto b = read.find(other);
  expect(a && a->stage == DelayState::Stage::Learned && a->stream_delay_ms == 44 &&
             a->far_end_ms == 128 && a->lowest_ms && *a->lowest_ms == 48.6 && !read.find({"x", "y"}),
         "learned pair round trip");
  expect(b && b->stage == DelayState::Stage::Settling && b->stream_delay_ms == 108 &&
             b->far_end_ms == 204 && b->stage_seconds == 1800.0 && b->stage_windows == 57 &&
             b->lowest_ms && *b->lowest_ms == 120.2,
         "settling pair round trip, non-ASCII names with '='");
  std::filesystem::remove(path);

  live::StateFile missing;
  expect(missing.load(path, error) && missing.size() == 0, "a missing file is an empty state");

  for (int i = 0; i < 20; ++i) file.put({"mic " + std::to_string(i), "spk"}, learned, "t");
  expect(file.size() == live::StateFile::kMaxPairs && file.find({"mic 19", "spk"}) &&
             !file.find({"mic 3", "spk"}) && !file.find(c270),
         "keeps the 16 most recent pairs");

  live::StateFile bad;
  expect(!bad.parse("[pair]\nstage = later\n", error) && error.find("line 2") != std::string::npos,
         "invalid stage rejected");
}

void test_state_utf8() {
  // The reference machine's names, as VoiceMeeter returns them, in UTF-8.
  const DevicePair pair{"Micr\xC3\xB3" "fono (Logi C270 HD WebCam)", "Altavoces (USB Audio 2.0)"};
  DelayState s;
  s.stage = DelayState::Stage::Settling;
  s.stream_delay_ms = 48;
  s.far_end_ms = 144;
  s.stage_seconds = 600.0;
  s.stage_windows = 40;
  s.lowest_ms = 63.4;

  live::StateFile file;
  file.put(pair, s, "2026-12-01 12:00:00");
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "vmec_state_utf8_test.ini";
  std::string error;
  expect(file.save(path, error), "save: " + error);
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  expect(bytes.find("strip_device = Micr\xC3\xB3" "fono (Logi C270 HD WebCam)\n") !=
                 std::string::npos &&
             bytes.find("reference_device = Altavoces (USB Audio 2.0)\n") != std::string::npos,
         "names written as UTF-8 bytes");
  live::StateFile read;
  expect(read.load(path, error) && read.size() == 1, "load: " + error);
  const auto r = read.find(pair);
  expect(r && r->stage == DelayState::Stage::Settling && r->stream_delay_ms == 48 &&
             r->far_end_ms == 144 && r->stage_seconds == 600.0 && r->stage_windows == 40 &&
             r->lowest_ms && *r->lowest_ms == 63.4,
         "Micr\xC3\xB3" "fono / Altavoces pair round trip");
  expect(read.text() == file.text(), "the file reads back to the same text");
  std::filesystem::remove(path);

  live::StateFile empty;
  empty.put({"", "Altavoces (USB Audio 2.0)"}, s, "t");
  empty.put({"Micr\xC3\xB3" "fono (Logi C270 HD WebCam)", ""}, s, "t");
  expect(empty.size() == 0 && !empty.find({"", "Altavoces (USB Audio 2.0)"}),
         "a pair with an empty device name is not stored");
}

// store() with an unchanged learned state, also after a reload (the file rounds lowest_ms), leaves
// the file's last-write time alone; a new delay writes it.
void test_store_unchanged() {
  const DevicePair pair{"Micr\xC3\xB3" "fono (Logi C270 HD WebCam)", "Altavoces (USB Audio 2.0)"};
  DelayState s;
  s.stage = DelayState::Stage::Learned;
  s.stream_delay_ms = 44;
  s.far_end_ms = 128;
  s.lowest_ms = 50.63;
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "vmec_state_store_test.ini";
  std::filesystem::remove(path);
  std::string error;
  live::StateFile file;
  expect(file.store(path, pair, s, "2026-12-01 12:00:00", error) && std::filesystem::exists(path),
         "first store writes the file: " + error);
  const auto written = std::filesystem::last_write_time(path);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  for (int i = 0; i < 3; ++i) file.store(path, pair, s, "2026-12-01 12:05:00", error);
  live::StateFile reloaded;
  reloaded.load(path, error);
  reloaded.store(path, pair, s, "2026-12-01 12:10:00", error);
  expect(std::filesystem::last_write_time(path) == written,
         "unchanged learned state: file untouched, also after a reload");
  s.stream_delay_ms = 40;
  expect(reloaded.store(path, pair, s, "2026-12-01 12:15:00", error) &&
             std::filesystem::last_write_time(path) != written,
         "a new delay writes the file");
  std::filesystem::remove(path);
}

}  // namespace

int main() {
  test_config();
  test_channels();
  test_refusal();
  test_load_creates();
  test_state();
  test_state_utf8();
  test_store_unchanged();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
