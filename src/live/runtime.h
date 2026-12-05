#pragma once

#include "capture_writer.h"
#include "config.h"
#include "connection.h"
#include "event_log.h"
#include "live_aec.h"
#include "probe.h"
#include "replay_buffer.h"
#include "replay_save.h"
#include "runtime_status.h"
#include "session.h"
#include "timing.h"
#include "vmremote.h"
#include "watchdog_policy.h"
#include "worker.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace live {

struct RuntimeOptions {
  Config settings;  // command-line overrides applied
  // Input insert channels processed and output insert channels used as the reference; unset: the
  // strip's and the reference bus's in the running VoiceMeeter's layout.
  std::optional<probe::Probe::Channels> strip;
  std::optional<probe::Probe::Channels> ref;
  std::filesystem::path config_file;
  bool config_created = false;  // the settings file was written with the defaults
  std::filesystem::path state_file;
  bool calibrate = true;  // track the echo delay; needs a fixed stream delay when off
  bool bypass = false;
  // Recording: <record_dir>/<record_base_name>_{mic,ref,out}.wav and .json.
  bool record = false;
  std::filesystem::path record_dir;
  std::string record_base_name;
  // Receives the status line once a second, without a newline; none when empty.
  std::function<void(const std::string& line)> status;
};

// Reads the settings file options.config_file (default: roaming_folder() / "vm_aec.ini", written
// with the defaults when missing) into options.settings.
bool load_settings(RuntimeOptions& options, std::string& error);
// The state file when none is set: local_folder() / "state.ini".
void apply_settings(RuntimeOptions& options);

// vm_aec without a front end: echo cancellation in VoiceMeeter's callback, kept connected
// (Connection), the stream delay learned or fixed, the watchdog re-armed (WatchdogPolicy), events
// in the event log and on the console, and a summary line per hour. The console front end and the
// tray app drive it from their main thread.
class Runtime {
 public:
  // Receives each console line, newline included: events and diagnostics.
  using Console = std::function<void(const std::string& line)>;

  Runtime(RuntimeOptions options, Console console);
  ~Runtime();
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Opens the event log, loads VoiceMeeter's remote DLL, builds the processing and starts the
  // worker; connecting to VoiceMeeter happens in poll(). Fails if VoiceMeeter is not installed.
  bool start(std::string& error);
  // Main thread, about every 50 ms.
  void poll();
  // Unregisters, stops the worker and the recording, saves the learned state and logs the summary.
  void stop();

  double seconds() const;  // since start()
  bool recording_failed() const { return writer_ != nullptr && writer_->failed(); }
  const RuntimeStatus& status() const { return status_; }
  bool bypass() const { return live_ != nullptr && live_->bypass(); }
  // A noise suppressor runs (the settings name an engine, at 48 kHz); ns_enabled(): switched on.
  bool has_ns() const { return live_ != nullptr && live_->ns_delay_samples() >= 0; }
  bool ns_enabled() const { return has_ns() && live_->ns_enabled(); }
  bool watchdog_latched() const { return watchdog_.latched(); }
  std::filesystem::path log_folder() const { return log_.path().parent_path(); }

  // Main thread.
  void toggle_bypass();
  void toggle_ns();
  void adopt_suggestion();
  void reset_aec();
  void add_marker();
  void rearm_watchdog();
  // Saves the replay buffer on a thread of its own; poll() logs the result.
  void save_replay();

 private:
  struct Hour;

  void event(const char* kind, const char* format, ...);
  void say(const char* format, ...);
  bool drain_events();
  // Selects the running VoiceMeeter's layout and the insert channels; false refuses to register.
  bool before_register();
  void apply_pair(const DevicePair& pair, bool first);
  void save_state();
  void check_counters();
  void check_watchdog(double now);
  void check_tracker();
  void status_tick(double now);
  void log_summary(double now);
  void report_replay(ReplayResult result);
  std::string delay_mode();
  std::string describe_pair(const DelayState& state) const;
  double last_callback_seconds() const;

  RuntimeOptions options_;
  Console console_;
  EventLog log_;
  vmremote::Library library_;
  const T_VBVMR_INTERFACE* api_ = nullptr;
  std::string dll_version_;
  probe::VoicemeeterInfo vm_;
  bool auto_delay_ = true;
  const Layout* layout_ = &banana_layout();  // of the VoiceMeeter registered with, or assumed
  probe::Probe::Channels strip_{0, 1}, ref_{0, 1};
  std::optional<long> refused_type_;  // the VoiceMeeter type registration was refused for

  std::unique_ptr<LiveAec> live_;
  std::unique_ptr<probe::ReplayBuffer> replay_;
  std::filesystem::path replay_folder_;
  std::unique_ptr<probe::Probe> probe_;
  std::unique_ptr<Worker> worker_;
  std::unique_ptr<Connection> connection_;
  std::unique_ptr<probe::CaptureWriter> writer_;

  StateFile state_file_;
  DelayState seed_;
  DevicePair pair_;
  bool pair_known_ = false;
  double next_state_save_ = 0.0;

  double qpc_frequency_ = 0.0;
  int64_t t0_ = 0;
  int64_t last_buffer_qpc_ = 0;
  Timing window_[2], total_[2];  // IN, OUT
  uint32_t thread_ids_[2] = {0, 0};
  uint64_t pauses_ = 0;
  double longest_pause_ms_ = 0.0;
  LiveCounters reported_{};
  uint64_t reported_event_drops_ = 0, reported_audio_drops_ = 0, reported_oversize_ = 0;
  uint64_t resyncs_ = 0;
  WatchdogPolicy watchdog_;
  bool calibration_reported_ = false;
  std::optional<int> suggestion_reported_;
  size_t jumps_reported_ = 0;
  bool low_delay_ = false;
  uint64_t low_delay_warnings_ = 0;
  uint64_t delay_changes_ = 0;
  uint64_t reference_seconds_seen_ = 0;
  double next_status_ = 0.0;
  RuntimeStatus status_;
  bool recording_failure_reported_ = false;
  std::unique_ptr<Hour> hour_;
  std::future<ReplayResult> replay_save_;  // reads replay_, so declared after it
  bool replay_unavailable_ = false;        // reported, until the format is back
  bool started_ = false;
  bool stopped_ = false;
};

}  // namespace live
