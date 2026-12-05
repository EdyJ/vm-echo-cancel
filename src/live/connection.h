#pragma once

#include "vmremote.h"

#include <functional>
#include <string>
#include <vector>

namespace live {

// Keeps vm_aec logged in to VoiceMeeter with its IN | OUT audio callback registered, without user
// action:
// - VoiceMeeter not running, at the start or later: logged in, waiting; registers once
//   VBVMR_GetVoicemeeterType answers.
// - VoiceMeeter closed and reopened, or its engine restarted: the registration is kept, since the
//   callbacks resume by themselves (M1, M4).
// - VoiceMeeter running but no callbacks for reregister_seconds: unregisters, logs out, logs in
//   and registers again. While that brings no callbacks, the wait doubles up to
//   max_reregister_seconds.
// - Another client holding the inserts, or the before-register hook refusing: retries every
//   busy_retry_seconds.
// Main thread only; not real-time safe.
class Connection {
 public:
  struct Options {
    double poll_seconds = 1.0;        // between checks of VoiceMeeter
    double reregister_seconds = 30.0;
    double max_reregister_seconds = 600.0;
    double busy_retry_seconds = 10.0;
  };

  struct Event {
    std::string kind;  // "connect", "error"
    std::string text;
  };

  Connection(const T_VBVMR_INTERFACE& api, T_VBVMR_VBAUDIOCALLBACK callback, void* user)
      : Connection(api, callback, user, Options()) {}
  Connection(const T_VBVMR_INTERFACE& api, T_VBVMR_VBAUDIOCALLBACK callback, void* user,
             const Options& options);
  ~Connection() { close(nullptr); }
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  // `now`: seconds on any steady clock; `last_callback`: the time of the latest audio callback on
  // that clock, or a negative value before the first. Appends what happened to `events`.
  void poll(double now, double last_callback, std::vector<Event>& events);
  // Unregisters and logs out.
  void close(std::vector<Event>* events);

  // Called with VoiceMeeter running, right before each registration attempt; false skips the
  // attempt, which is retried after busy_retry_seconds.
  void set_before_register(std::function<bool()> f) { before_register_ = std::move(f); }

  bool registered() const { return registered_; }
  bool voicemeeter_running() const { return running_; }
  // Registrations so far, the first included.
  int registrations() const { return registrations_; }

 private:
  bool log_in(std::vector<Event>& events);
  void register_callback(double now, std::vector<Event>& events);

  const T_VBVMR_INTERFACE& api_;
  const T_VBVMR_VBAUDIOCALLBACK callback_;
  void* const user_;
  const Options options_;
  std::function<bool()> before_register_;

  double next_poll_ = -1e300;
  double next_register_ = -1e300;
  bool logged_in_ = false;
  bool login_failed_ = false;
  bool registered_ = false;
  bool busy_reported_ = false;
  bool running_ = false;
  bool running_known_ = false;
  double registered_at_ = 0.0;
  double running_since_ = 0.0;
  double reregister_after_ = 0.0;
  int registrations_ = 0;
};

}  // namespace live
