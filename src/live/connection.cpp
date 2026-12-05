#include "connection.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace live {
namespace {

constexpr char kClientName[] = "vm-echo-cancel";

std::string format(const char* f, double a) {
  char text[160];
  std::snprintf(text, sizeof text, f, a);
  return text;
}

}  // namespace

Connection::Connection(const T_VBVMR_INTERFACE& api, T_VBVMR_VBAUDIOCALLBACK callback, void* user,
                       const Options& options)
    : api_(api),
      callback_(callback),
      user_(user),
      options_(options),
      reregister_after_(options.reregister_seconds) {}

bool Connection::log_in(std::vector<Event>& events) {
  const long result = api_.VBVMR_Login();
  if (result < 0) {
    if (!login_failed_)
      events.push_back({"error", "VBVMR_Login failed (" + std::to_string(result) + "); retrying"});
    login_failed_ = true;
    return false;
  }
  login_failed_ = false;
  logged_in_ = true;
  return true;
}

void Connection::register_callback(double now, std::vector<Event>& events) {
  if (before_register_ && !before_register_()) {
    next_register_ = now + options_.busy_retry_seconds;
    return;
  }
  char name[64] = {};
  std::snprintf(name, sizeof name, "%s", kClientName);
  const long result = api_.VBVMR_AudioCallbackRegister(
      VBVMR_AUDIOCALLBACK_IN | VBVMR_AUDIOCALLBACK_OUT, callback_, user_, name);
  if (result == 0) {
    const long started = api_.VBVMR_AudioCallbackStart();
    registered_ = true;
    registered_at_ = now;
    busy_reported_ = false;
    events.push_back({"connect", std::string(registrations_ == 0 ? "registered" : "registered again") +
                                     " IN | OUT, start -> " + std::to_string(started)});
    if (started != 0)
      events.push_back({"error", "VBVMR_AudioCallbackStart failed (" + std::to_string(started) + ")"});
    ++registrations_;
    return;
  }
  next_register_ = now + options_.busy_retry_seconds;
  if (result == 1) {
    if (!busy_reported_)
      events.push_back({"error", "the inserts are held by \"" + std::string(name, strnlen(name, 64)) +
                                     "\"; retrying every " +
                                     std::to_string(static_cast<int>(options_.busy_retry_seconds)) +
                                     " s"});
    busy_reported_ = true;
  } else {
    events.push_back({"error", "VBVMR_AudioCallbackRegister failed (" + std::to_string(result) +
                                   "); retrying"});
  }
}

void Connection::poll(double now, double last_callback, std::vector<Event>& events) {
  if (now < next_poll_) return;
  next_poll_ = now + options_.poll_seconds;
  if (!logged_in_ && !log_in(events)) return;

  long type = 0;
  const bool running = api_.VBVMR_GetVoicemeeterType(&type) == 0;
  if (!running_known_ || running != running_) {
    if (running_known_ || !running)
      events.push_back({"connect", running ? "VoiceMeeter is back"
                                           : "VoiceMeeter is not running; waiting for it"});
    if (running) running_since_ = now;
    running_ = running;
    running_known_ = true;
  }

  if (!registered_) {
    if (running_ && now >= next_register_) register_callback(now, events);
    return;
  }
  if (last_callback >= registered_at_) reregister_after_ = options_.reregister_seconds;
  if (!running_) return;
  const double quiet_since = std::max({last_callback, registered_at_, running_since_});
  if (now - quiet_since < reregister_after_) return;
  events.push_back({"connect", format("no callbacks for %.0f s while VoiceMeeter runs; logging in "
                                      "and registering again",
                                      now - quiet_since)});
  reregister_after_ = std::min(2.0 * reregister_after_, options_.max_reregister_seconds);
  api_.VBVMR_AudioCallbackStop();
  api_.VBVMR_AudioCallbackUnregister();
  api_.VBVMR_Logout();
  registered_ = false;
  logged_in_ = false;
  if (log_in(events)) register_callback(now, events);
}

void Connection::close(std::vector<Event>* events) {
  if (registered_) {
    const long result = api_.VBVMR_AudioCallbackUnregister();
    if (events != nullptr) events->push_back({"connect", "unregistered -> " + std::to_string(result)});
    registered_ = false;
  }
  if (logged_in_) api_.VBVMR_Logout();
  logged_in_ = false;
}

}  // namespace live
