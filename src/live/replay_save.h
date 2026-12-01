#pragma once

#include "aec_processor.h"
#include "probe.h"
#include "replay_buffer.h"

#include <filesystem>
#include <optional>
#include <string>

namespace live {

// What a replay's sidecar records beside the audio: the setup and the state when it was saved.
struct ReplayContext {
  std::filesystem::path folder;
  std::string base_name;  // <yyyymmdd-hhmmss>_replay
  probe::Probe::Channels in_channels{0, 1};
  probe::Probe::Channels out_channels{0, 1};
  std::string voicemeeter_type, voicemeeter_version, remote_dll, remote_dll_version, patch_insert;
  std::string stream_delay_mode;  // "auto", "fixed", ...
  int stream_delay_ms = 0;
  int filter_blocks = 0;
  vmec::AecStats aec_stats;
  std::optional<double> echo_level_ms, echo_min_ms, echo_max_ms;
};

struct ReplayResult {
  bool ok = false;
  std::string error;
  std::filesystem::path sidecar;   // <base>.json
  std::filesystem::path manifest;  // <base>_set.json
  double seconds = 0.0;
  bool intact = true;  // false: the callback overwrote part of the window while it was saved
  int resyncs = 0, anomalies = 0, pauses = 0;
};

// Writes the newest `seconds` of `buffer` as <folder>/<base>_{mic,ref,out}.wav (stereo float, as
// vm_aec --record writes them), <base>.json (the same sidecar, plus a "replay" section: the stream
// delay, AEC3's statistics, the echo delay, and the resyncs and anomalies in the window) and
// <base>_set.json, a one-recording set for aec_harness --live. Not real-time safe; reads the buffer
// while the callback keeps writing it.
ReplayResult save_replay(const probe::ReplayBuffer& buffer, double seconds,
                         const ReplayContext& context);

}  // namespace live
