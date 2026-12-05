// live::Connection against a fake VoiceMeeter Remote API, polled once a second:
// - VoiceMeeter not running at the start: waits, then registers once it answers;
// - VoiceMeeter closed and reopened, callbacks resuming: the registration is kept;
// - VoiceMeeter running without callbacks for 30 s: logs out, logs in and registers again; while
//   that brings none, after 60 s, then 120 s; 30 s again once callbacks have flowed;
// - the inserts held by another client: one error, retries every 10 s;
// - a failing login: one error, retried at the next poll;
// - a failing VBVMR_AudioCallbackStart: an error event;
// - the before-register hook refusing: no registration, asked again every 10 s;
// - close(): unregisters and logs out.

#include "connection.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

struct Fake {
  bool running = false;
  long login_result = 0;
  long register_result = 0;
  long start_result = 0;
  int logins = 0, logouts = 0, registers = 0, starts = 0, stops = 0, unregisters = 0;
  bool registered = false;
} g;

long __stdcall fake_login() {
  ++g.logins;
  return g.login_result < 0 ? g.login_result : g.running ? 0 : 1;
}
long __stdcall fake_logout() {
  ++g.logouts;
  return 0;
}
long __stdcall fake_type(long* type) {
  if (!g.running) return -2;
  *type = 2;
  return 0;
}
long __stdcall fake_register(long, T_VBVMR_VBAUDIOCALLBACK, void*, char name[64]) {
  ++g.registers;
  if (g.register_result == 1) std::snprintf(name, 64, "%s", "vm_probe");
  if (g.register_result == 0) g.registered = true;
  return g.register_result;
}
long __stdcall fake_start() {
  ++g.starts;
  return g.start_result;
}
long __stdcall fake_stop() {
  ++g.stops;
  return 0;
}
long __stdcall fake_unregister() {
  ++g.unregisters;
  g.registered = false;
  return 0;
}
long __stdcall fake_callback(void*, long, void*, long) { return 0; }

T_VBVMR_INTERFACE fake_api() {
  T_VBVMR_INTERFACE api{};
  api.VBVMR_Login = fake_login;
  api.VBVMR_Logout = fake_logout;
  api.VBVMR_GetVoicemeeterType = fake_type;
  api.VBVMR_AudioCallbackRegister = fake_register;
  api.VBVMR_AudioCallbackStart = fake_start;
  api.VBVMR_AudioCallbackStop = fake_stop;
  api.VBVMR_AudioCallbackUnregister = fake_unregister;
  return api;
}

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

// Polls once a second from `from` to `to` (exclusive); callbacks arrive while `callbacks` and
// the fake is registered with VoiceMeeter running.
struct Clock {
  double t = 0.0;
  double last_callback = -1.0;
  std::vector<live::Connection::Event> events;

  void run(live::Connection& c, double until, bool callbacks) {
    for (; t < until; t += 1.0) {
      if (callbacks && g.registered && g.running) last_callback = t;
      const size_t before = events.size();
      c.poll(t, last_callback, events);
      for (size_t i = before; i < events.size(); ++i)
        std::printf("  [%4.0f] %-7s %s\n", t, events[i].kind.c_str(), events[i].text.c_str());
    }
  }
};

void test_started_before_voicemeeter() {
  std::printf("started before VoiceMeeter, then closed and reopened, then silent:\n");
  g = Fake();
  const T_VBVMR_INTERFACE api = fake_api();
  live::Connection c(api, fake_callback, nullptr);
  Clock clock;
  clock.run(c, 10, true);
  expect(g.logins == 1 && g.registers == 0 && !c.registered(), "waits while VoiceMeeter is not running");
  g.running = true;
  clock.run(c, 20, true);
  expect(c.registered() && g.registers == 1 && g.starts == 1, "registers once it runs");

  g.running = false;  // closed: no callbacks, registration kept
  clock.run(c, 60, true);
  g.running = true;   // reopened: callbacks resume by themselves
  clock.run(c, 120, true);
  expect(g.registers == 1 && g.unregisters == 0 && g.logouts == 0 && c.registrations() == 1,
         "closing and reopening keeps the registration");

  clock.run(c, 180, false);  // running, but no callbacks
  expect(g.registers == 2 && g.unregisters == 1 && g.logouts == 1 && g.logins == 2 &&
             c.registrations() == 2 && c.registered(),
         "30 s without callbacks while running: logs in and registers again");

  std::vector<live::Connection::Event> closing;
  c.close(&closing);
  expect(g.unregisters == 2 && g.logouts == 2 && !c.registered() && closing.size() == 1,
         "close unregisters and logs out");
}

void test_reregister_timing() {
  std::printf("reopened without callbacks:\n");
  g = Fake();
  g.running = true;
  const T_VBVMR_INTERFACE api = fake_api();
  live::Connection c(api, fake_callback, nullptr);
  Clock clock;
  clock.run(c, 10, true);
  g.running = false;
  clock.run(c, 100, true);  // 90 s closed: no re-registration while it is not running
  expect(g.registers == 1, "no re-registration while VoiceMeeter is closed");
  g.running = true;
  clock.run(c, 129, false);
  expect(g.registers == 1, "not before 30 s after VoiceMeeter is back");
  clock.run(c, 131, false);
  expect(g.registers == 2, "30 s after VoiceMeeter is back without callbacks");
  clock.run(c, 400, false);
  expect(g.registers == 4, "still none: again after 60 s, then 120 s");
  clock.run(c, 410, true);
  clock.run(c, 441, false);
  expect(g.registers == 5, "after callbacks flowed, 30 s again");
}

void test_busy_and_login_failure() {
  std::printf("inserts held by another client, and a failing login:\n");
  g = Fake();
  g.running = true;
  g.login_result = -1;
  const T_VBVMR_INTERFACE api = fake_api();
  live::Connection c(api, fake_callback, nullptr);
  Clock clock;
  clock.run(c, 3, true);
  expect(g.logins == 3 && clock.events.size() == 1 && clock.events[0].kind == "error",
         "a failing login is retried every poll, reported once");
  g.login_result = 0;
  g.register_result = 1;
  clock.run(c, 30, true);
  expect(g.registers == 3 && clock.events.size() == 2 && !c.registered(),
         "busy inserts retried every 10 s, reported once");
  g.register_result = 0;
  clock.run(c, 45, true);
  expect(c.registered() && g.registers == 4, "registers once the inserts are free");
}

void test_start_failure() {
  std::printf("VBVMR_AudioCallbackStart failing:\n");
  g = Fake();
  g.running = true;
  g.start_result = -1;
  const T_VBVMR_INTERFACE api = fake_api();
  live::Connection c(api, fake_callback, nullptr);
  Clock clock;
  clock.run(c, 1, true);
  expect(clock.events.size() == 2 && clock.events[1].kind == "error",
         "a failing start is an error event");
}

void test_refused() {
  std::printf("before-register hook refusing, then accepting:\n");
  g = Fake();
  g.running = true;
  const T_VBVMR_INTERFACE api = fake_api();
  live::Connection c(api, fake_callback, nullptr);
  int calls = 0;
  bool accept = false;
  c.set_before_register([&] {
    ++calls;
    return accept;
  });
  Clock clock;
  clock.run(c, 25, true);
  expect(g.registers == 0 && !c.registered() && calls == 3 && clock.events.empty(),
         "refused: never registered, asked again every 10 s, no events of its own");
  accept = true;
  clock.run(c, 35, true);
  expect(g.registers == 1 && c.registered() && calls == 4, "accepted: registers");
}

}  // namespace

int main() {
  test_started_before_voicemeeter();
  test_reregister_timing();
  test_busy_and_login_failure();
  test_start_failure();
  test_refused();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
