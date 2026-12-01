// live::WatchdogPolicy: a trip is re-armed 60 s later; the third trip within an hour latches until
// a manual re-arm, which also clears the count; trips more than an hour apart never latch.

#include "watchdog_policy.h"

#include <cstdio>
#include <string>

namespace {

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

}  // namespace

int main() {
  live::WatchdogPolicy p;
  expect(!p.on_trip(0.0) && !p.poll(59.9) && p.poll(60.0) && !p.poll(61.0),
         "first trip re-armed after 60 s, once");
  expect(!p.on_trip(100.0) && p.poll(160.0), "second trip re-armed");
  expect(p.on_trip(200.0) && p.latched() && !p.poll(1000.0), "third trip within an hour latches");
  p.manual_rearm();
  expect(!p.latched() && !p.on_trip(300.0) && p.poll(360.0),
         "manual re-arm clears the latch and the count");

  live::WatchdogPolicy spread;
  bool latched = false;
  for (double t : {0.0, 2000.0, 4000.0, 6000.0}) {
    latched |= spread.on_trip(t);
    spread.poll(t + 60.0);
  }
  expect(!latched, "trips more than an hour apart never latch");

  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
