#pragma once

#include "runtime_status.h"

#include <cstddef>
#include <string>

namespace live {

// The tray icon's tooltip holds at most this many characters (NOTIFYICONDATAW::szTip).
constexpr size_t kTooltipChars = 127;

// "vm_aec: AEC on", "vm_aec: bypass", ...: the tooltip's first line and the menu's header.
std::string mode_text(const RuntimeStatus& status);

// The mode; while connected, the stream delay with its mode against the echo delay, and ERLE, with
// noise suppression (NS) on or off in AEC mode (bypass and the watchdog output the raw mic); while
// registration is refused, why; the latest replay save. Lines end in '\n' except the last; cut to kTooltipChars.
std::string tooltip_text(const RuntimeStatus& status);

// When the tray notifies: only when echo cancellation is off without the user asking for it.
// - Registration refused (RuntimeStatus::refused): once per reason.
// - The watchdog latched: once per latch.
// - No callbacks for kLostSeconds after callbacks had arrived: once per loss. Callbacks that have not
//   arrived yet (VoiceMeeter starting after vm_aec at login) are not a loss.
class TrayAlerts {
 public:
  enum class Alert { None, Refused, WatchdogLatched, ConnectionLost };
  // Longer than VoiceMeeter's restarts (18.5 s without callbacks closing and reopening it).
  static constexpr double kLostSeconds = 30.0;

  // Main thread, with `now` in seconds on a steady clock that stops while the machine sleeps, or a
  // sleep counts as time without callbacks; one alert per call at most.
  Alert update(double now, const RuntimeStatus& status);

 private:
  std::string refused_reported_;
  bool latch_reported_ = false;
  bool connected_ = false;  // callbacks have arrived at least once
  bool quiet_ = false;
  double quiet_since_ = 0.0;
  bool loss_reported_ = false;
};

// The notification's title and text for an alert raised on `status`.
std::string alert_title(TrayAlerts::Alert alert);
std::string alert_text(TrayAlerts::Alert alert, const RuntimeStatus& status);

}  // namespace live
