// The tray's tooltip and notifications: the tooltip's lines per mode, noise suppression on or off in
// AEC mode only, the longest reachable tooltip
// whole within the 127 characters, longer text cut; a notification once per watchdog latch and once
// per loss of callbacks for 30 s, none before the first callbacks; a refused registration's reason
// in the tooltip and one notification per reason.

#include "tray_status.h"

#include <cstdio>
#include <string>

namespace {

using live::RuntimeStatus;
using live::TrayAlerts;
using Mode = RuntimeStatus::Mode;
using Alert = TrayAlerts::Alert;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

bool ends_with(const std::string& s, const std::string& end) {
  return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

RuntimeStatus running(Mode mode) {
  RuntimeStatus s;
  s.mode = mode;
  s.stream_delay_ms = 36;
  s.delay_mode = "auto";
  s.echo_ms = 47.2;
  s.erle_db = 8.1;
  return s;
}

void test_tooltip() {
  RuntimeStatus s = running(Mode::Aec);
  expect(live::tooltip_text(s) == "vm_aec: AEC on\ndelay 36 ms (auto), echo 47.2 ms\nERLE 8.1 dB",
         "AEC on: mode, delays, ERLE");
  s.ns = true;
  expect(ends_with(live::tooltip_text(s), "\nERLE 8.1 dB, NS on"), "noise suppression on");
  s.ns = false;
  expect(ends_with(live::tooltip_text(s), "\nERLE 8.1 dB, NS off"), "noise suppression off");
  s.replay = RuntimeStatus::Replay::Saved;
  s.replay_time = "14:03:12";
  expect(ends_with(live::tooltip_text(s), "\nreplay saved 14:03:12"), "replay saved, with its time");

  RuntimeStatus quiet = running(Mode::NoCallbacks);
  expect(live::tooltip_text(quiet) == "vm_aec: not connected to VoiceMeeter",
         "not connected: the mode only");

  RuntimeStatus fresh;
  fresh.mode = Mode::Bypass;
  fresh.delay_mode = "auto, first-run";
  fresh.stream_delay_ms = 44;
  expect(live::tooltip_text(fresh) == "vm_aec: bypass\ndelay 44 ms (auto, first-run), echo -- ms\n"
                                      "ERLE --",
         "no echo delay or ERLE yet");

  RuntimeStatus worst = running(Mode::Watchdog);
  worst.stream_delay_ms = 500;
  worst.delay_mode = "auto, not learning";
  worst.echo_ms = 200.0;
  worst.low_delay = true;
  worst.erle_db = -12.3;
  worst.ns = false;  // not shown outside AEC mode
  worst.replay = RuntimeStatus::Replay::Failed;
  worst.replay_time = "23:59:59";
  const std::string text = live::tooltip_text(worst);
  expect(text.size() <= live::kTooltipChars && ends_with(text, "\nreplay failed 23:59:59") &&
             text.find("echo 200.0 ms too near") != std::string::npos &&
             text.find("NS") == std::string::npos,
         "the longest reachable tooltip is whole (" + std::to_string(text.size()) + " chars)");

  worst.delay_mode = std::string(200, 'x');
  expect(live::tooltip_text(worst).size() == live::kTooltipChars, "longer text is cut");
}

void test_alerts() {
  TrayAlerts a;
  RuntimeStatus quiet = running(Mode::NoCallbacks);
  bool any = false;
  for (double t = 0.0; t < 120.0; t += 1.0) any |= a.update(t, quiet) != Alert::None;
  expect(!any, "no callbacks yet: no alert");

  expect(a.update(120.0, running(Mode::Aec)) == Alert::None, "connected");
  expect(a.update(121.0, quiet) == Alert::None && a.update(150.9, quiet) == Alert::None,
         "quiet under 30 s: no alert");
  expect(a.update(151.0, quiet) == Alert::ConnectionLost, "quiet 30 s: connection lost");
  expect(a.update(500.0, quiet) == Alert::None, "connection lost once per loss");
  a.update(501.0, running(Mode::Bypass));
  a.update(502.0, quiet);
  expect(a.update(532.0, quiet) == Alert::ConnectionLost, "a new loss alerts again");

  RuntimeStatus latched = running(Mode::Watchdog);
  latched.watchdog_latched = true;
  expect(a.update(600.0, latched) == Alert::WatchdogLatched, "watchdog latched");
  expect(a.update(601.0, latched) == Alert::None, "latched once per latch");
  a.update(602.0, running(Mode::Aec));
  expect(a.update(603.0, latched) == Alert::WatchdogLatched, "a new latch alerts again");

  RuntimeStatus latched_quiet = quiet;
  latched_quiet.watchdog_latched = true;
  a.update(604.0, latched_quiet);
  expect(a.update(634.0, latched_quiet) == Alert::ConnectionLost,
         "a loss while latched still alerts");

  expect(live::alert_text(Alert::ConnectionLost, quiet).find("30 s") != std::string::npos,
         "the loss text names 30 s");
}

void test_refused() {
  RuntimeStatus refused;
  refused.refused = "VoiceMeeter type 12 is not supported; vm_aec needs Banana or Potato";
  const std::string text = live::tooltip_text(refused);
  expect(text == "vm_aec: not started\n" + refused.refused && text.size() <= live::kTooltipChars,
         "refused: the reason in the tooltip, whole");

  TrayAlerts a;
  expect(a.update(0.0, refused) == Alert::Refused, "refused: one notification");
  expect(a.update(1.0, refused) == Alert::None && a.update(100.0, refused) == Alert::None,
         "refused once per reason");
  expect(live::alert_text(Alert::Refused, refused).find(refused.refused) == 0,
         "the notification gives the reason");
  RuntimeStatus other = refused;
  other.refused = "strip 4 does not exist in Voicemeeter Banana";
  expect(a.update(101.0, other) == Alert::Refused, "another reason alerts again");
  expect(a.update(102.0, running(Mode::Aec)) == Alert::None &&
             a.update(103.0, refused) == Alert::Refused,
         "refused again after running");
}

}  // namespace

int main() {
  test_tooltip();
  test_alerts();
  test_refused();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
