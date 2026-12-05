#include "tray_status.h"

#include <cmath>
#include <cstdio>

namespace live {
namespace {

std::string one_decimal(double v) {
  char text[32];
  std::snprintf(text, sizeof text, "%.1f", v);
  return text;
}

}  // namespace

std::string mode_text(const RuntimeStatus& status) {
  switch (status.mode) {
    case RuntimeStatus::Mode::Aec: return "vm_aec: AEC on";
    case RuntimeStatus::Mode::Bypass: return "vm_aec: bypass";
    case RuntimeStatus::Mode::Watchdog:
      return status.watchdog_latched ? "vm_aec: watchdog latched" : "vm_aec: watchdog, re-arming";
    case RuntimeStatus::Mode::NoCallbacks:
      return status.refused.empty() ? "vm_aec: not connected to VoiceMeeter" : "vm_aec: not started";
  }
  return "vm_aec";
}

std::string tooltip_text(const RuntimeStatus& status) {
  std::string text = mode_text(status);
  if (status.mode == RuntimeStatus::Mode::NoCallbacks && !status.refused.empty()) {
    text += "\n" + status.refused;
  } else if (status.mode != RuntimeStatus::Mode::NoCallbacks) {
    text += "\ndelay " + std::to_string(status.stream_delay_ms) + " ms (" + status.delay_mode +
            "), echo " + (status.echo_ms ? one_decimal(*status.echo_ms) : "--") + " ms";
    if (status.low_delay) text += " too near";
    text += "\nERLE " + (std::isnan(status.erle_db) ? "--" : one_decimal(status.erle_db) + " dB");
    if (status.ns && status.mode == RuntimeStatus::Mode::Aec)
      text += *status.ns ? ", NS on" : ", NS off";
  }
  switch (status.replay) {
    case RuntimeStatus::Replay::None: break;
    case RuntimeStatus::Replay::Saving: text += "\nreplay saving"; break;
    case RuntimeStatus::Replay::Saved: text += "\nreplay saved " + status.replay_time; break;
    case RuntimeStatus::Replay::Failed: text += "\nreplay failed " + status.replay_time; break;
  }
  if (text.size() > kTooltipChars) text.resize(kTooltipChars);
  return text;
}

TrayAlerts::Alert TrayAlerts::update(double now, const RuntimeStatus& status) {
  if (status.refused != refused_reported_) {
    refused_reported_ = status.refused;
    if (!status.refused.empty()) return Alert::Refused;
  }
  if (status.mode != RuntimeStatus::Mode::NoCallbacks) {
    connected_ = true;
    quiet_ = loss_reported_ = false;
  } else if (connected_ && !quiet_) {
    quiet_ = true;
    quiet_since_ = now;
  }
  if (!status.watchdog_latched) {
    latch_reported_ = false;
  } else if (!latch_reported_) {
    latch_reported_ = true;
    return Alert::WatchdogLatched;
  }
  if (quiet_ && !loss_reported_ && now - quiet_since_ >= kLostSeconds) {
    loss_reported_ = true;
    return Alert::ConnectionLost;
  }
  return Alert::None;
}

std::string alert_title(TrayAlerts::Alert alert) {
  return alert == TrayAlerts::Alert::None ? "" : "Echo cancellation is off";
}

std::string alert_text(TrayAlerts::Alert alert, const RuntimeStatus& status) {
  switch (alert) {
    case TrayAlerts::Alert::None: return "";
    case TrayAlerts::Alert::Refused:
      return status.refused + ". vm_aec does not register with VoiceMeeter; the event log has the "
                              "details.";
    case TrayAlerts::Alert::WatchdogLatched:
      return "The watchdog latched after 3 trips within an hour: the mic goes out unprocessed. "
             "Re-arm it from the tray menu.";
    case TrayAlerts::Alert::ConnectionLost:
      return "No audio from VoiceMeeter for " +
             std::to_string(static_cast<int>(TrayAlerts::kLostSeconds)) + " s. vm_aec keeps trying to connect; is VoiceMeeter running?";
  }
  return "";
}

}  // namespace live
