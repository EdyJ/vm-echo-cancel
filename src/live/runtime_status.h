#pragma once

#include <cmath>
#include <optional>
#include <string>

namespace live {

// What a front end shows of a running live::Runtime: the state as of the latest status tick (once
// a second), and the latest replay save.
struct RuntimeStatus {
  // In the order of the hourly summary's time per mode.
  enum class Mode { Aec, Bypass, Watchdog, NoCallbacks };
  enum class Replay { None, Saving, Saved, Failed };

  Mode mode = Mode::NoCallbacks;  // no callbacks: none for over 1 s, or none yet
  // Why vm_aec does not register with the running VoiceMeeter ("VoiceMeeter (basic) is not
  // supported", ...); empty while it may.
  std::string refused;
  bool watchdog_latched = false;  // re-armed only by hand
  int stream_delay_ms = 0;
  std::string delay_mode;          // "fixed", "auto", "auto, first-run", ...
  std::optional<double> echo_ms;   // the tracker's echo delay as AEC3 sees it
  bool low_delay = false;          // the echo delay is less than 1 ms above the stream delay
  double erle_db = std::nan("");   // AEC3's estimate
  std::optional<bool> ns;          // noise suppression on or off; none without a suppressor
  Replay replay = Replay::None;
  std::string replay_time;  // local "hh:mm:ss" the latest save finished
};

}  // namespace live
