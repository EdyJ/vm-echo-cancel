#include "runtime.h"

#include "version.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace live {
namespace {

constexpr double kStatusSeconds = 1.0;
constexpr double kPauseMs = 50.0;
// Warn while the echo delay is less than this above the stream delay: echo arriving before the
// stream delay is outside AEC3's filter.
constexpr double kLowDelayMarginMs = 1.0;
constexpr double kStateSaveSeconds = 300.0;
constexpr double kSummarySeconds = 3600.0;
// Seconds without a buffer callback before the status counts as no callbacks.
constexpr double kQuietSeconds = 1.0;
constexpr size_t kAudioSlots = 2048;
constexpr int kRecordedStreams = 3;

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

std::string vformat(const char* format, va_list args) {
  va_list copy;
  va_copy(copy, args);
  const int n = std::vsnprintf(nullptr, 0, format, copy);
  va_end(copy);
  std::string text(n > 0 ? static_cast<size_t>(n) : 0, '\0');
  if (n > 0) std::vsnprintf(text.data(), text.size() + 1, format, args);
  return text;
}

std::string ms_or_dash(const std::optional<double>& v) {
  if (!v) return "--";
  char text[32];
  std::snprintf(text, sizeof text, "%.1f", *v);
  return text;
}

std::string local_time_text() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char text[32];
  std::snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond);
  return text;
}

// The strip's and the reference bus's devices as VoiceMeeter names them; empty when it returns none.
DevicePair device_pair(const T_VBVMR_INTERFACE& api, const Layout& layout, const Config& config) {
  DevicePair pair;
  pair.strip_device =
      probe::parameter_string(api, "Strip[" + std::to_string(config.strip - 1) + "].device.name")
          .value_or("");
  if (bus_is_physical(config.reference))
    pair.reference_device =
        probe::parameter_string(api, "Bus[" + std::to_string(bus_index(layout, config.reference)) +
                                         "].device.name")
            .value_or("");
  else
    pair.reference_device = "(virtual bus " + config.reference + ")";
  return pair;
}

std::string device_text(const std::string& name) {
  return name.empty() ? "(none)" : "\"" + name + "\"";
}

std::string blocks_text(int delay_ms, int blocks) {
  char text[64];
  std::snprintf(text, sizeof text, "%d ms, %d blocks (window %d-%d ms)", delay_ms, blocks,
                delay_ms, delay_ms + 4 * blocks);
  return text;
}

std::string change_reason(const AutoDelay::Change& change) {
  char text[160];
  switch (change.reason) {
    case AutoDelay::Reason::FastGuess:
      std::snprintf(text, sizeof text, "first-run guess from the lowest echo delay so far, %.1f ms",
                    change.level_ms);
      break;
    case AutoDelay::Reason::Settled:
      std::snprintf(text, sizeof text, "learned: one block below the lowest echo delay, %.1f ms",
                    change.level_ms);
      break;
    case AutoDelay::Reason::Down:
      std::snprintf(text, sizeof text, "down: echo delay %.1f ms within 1 ms of the stream delay",
                    change.level_ms);
      break;
    case AutoDelay::Reason::Up:
      std::snprintf(text, sizeof text,
                    "up: lowest echo delay over the last hour %.1f ms, three blocks above",
                    change.level_ms);
      break;
  }
  return text;
}

const char* command_kind(int32_t command) {
  return command == VBVMR_CBCOMMAND_STARTING || command == VBVMR_CBCOMMAND_ENDING ||
                 command == VBVMR_CBCOMMAND_CHANGE
             ? "voicemeeter"
             : "callback";
}

}  // namespace

bool load_settings(RuntimeOptions& options, std::string& error) {
  if (options.config_file.empty()) options.config_file = roaming_folder() / "vm_aec.ini";
  return load_config(options.config_file, options.settings, options.config_created, error);
}

void apply_settings(RuntimeOptions& options) {
  if (options.state_file.empty()) options.state_file = local_folder() / "state.ini";
}

// What the hourly summary line counts since the previous one.
struct Runtime::Hour {
  double start = 0.0;
  double seconds[4] = {};  // AEC, bypass, watchdog, no callbacks
  Timing in;
  std::vector<double> erle;  // once a second while the reference was active
  std::optional<double> echo_min, echo_max;
  LiveCounters counters{};
  uint64_t pauses = 0, resyncs = 0, warnings = 0, delay_changes = 0, watchdog_trips = 0;
  uint64_t event_drops = 0, audio_drops = 0;
  int registrations = 0;
};

Runtime::Runtime(RuntimeOptions options, Console console)
    : options_(std::move(options)), console_(std::move(console)) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  qpc_frequency_ = static_cast<double>(f.QuadPart);
  t0_ = qpc_now();
}

Runtime::~Runtime() { stop(); }

double Runtime::seconds() const { return (qpc_now() - t0_) / qpc_frequency_; }

double Runtime::last_callback_seconds() const {
  return last_buffer_qpc_ == 0 ? -1.0 : (last_buffer_qpc_ - t0_) / qpc_frequency_;
}

void Runtime::say(const char* format, ...) {
  va_list args;
  va_start(args, format);
  const std::string text = vformat(format, args);
  va_end(args);
  char head[24];
  std::snprintf(head, sizeof head, "[%8.3f] ", seconds());
  console_(head + text + "\n");
}

void Runtime::event(const char* kind, const char* format, ...) {
  va_list args;
  va_start(args, format);
  const std::string text = vformat(format, args);
  va_end(args);
  log_.write(kind, text);
  char head[24];
  std::snprintf(head, sizeof head, "[%8.3f] ", seconds());
  console_(head + text + "\n");
}

bool Runtime::start(std::string& error) {
  const Config& s = options_.settings;
  auto_delay_ = !s.stream_delay_ms.has_value();
  const std::filesystem::path log_folder =
      s.log_folder.empty() ? local_folder() / "logs" : s.log_folder;
  if (!log_.open(log_folder / "vm_aec.log", static_cast<uint64_t>(s.log_max_size_kb) * 1024,
                 s.log_files, error))
    return false;
  event("start", "vm_aec %s started; settings %s%s; strip %d, reference %s, stream delay %s; "
        "event log %s",
        VMEC_VERSION, options_.config_file.u8string().c_str(),
        options_.config_created ? " (written with the defaults)" : "", s.strip,
        s.reference.c_str(),
        auto_delay_ ? "auto" : (std::to_string(*s.stream_delay_ms) + " ms").c_str(),
        log_.path().u8string().c_str());
  if (options_.strip) strip_ = *options_.strip;
  else strip_channels(*layout_, s.strip, strip_);
  if (options_.ref) ref_ = *options_.ref;
  else bus_channels(*layout_, s.reference, ref_);

  const auto dir = vmremote::find_install_dir();
  if (!dir) {
    error = "VoiceMeeter is not installed (uninstall registry key not found)";
    event("error", "%s", error.c_str());
    return false;
  }
  if (!library_.load(*dir, error)) {
    event("error", "%s", error.c_str());
    return false;
  }
  api_ = &library_.api();
  dll_version_ = vmremote::file_version(library_.dll_path()).value_or("unknown");
  event("config", "remote DLL: %s, file version %s", library_.dll_path().u8string().c_str(),
        dll_version_.c_str());

  // The stream delay and filter length: fixed, or the seed until VoiceMeeter names the devices.
  const vmec::AecSettings recommended = vmec::recommended_aec_settings();
  seed_ = seed_delay_state();
  if (auto_delay_ && !state_file_.load(options_.state_file, error)) {
    std::filesystem::path bad = options_.state_file;
    bad += ".bad";
    std::error_code ec;
    std::filesystem::rename(options_.state_file, bad, ec);
    event("error", "state: %s; kept as %s, learning from scratch", error.c_str(),
          bad.u8string().c_str());
  }

  // Everything the callback touches is built before registration.
  LiveConfig config;
  config.aec = recommended;
  if (!auto_delay_) {
    // A fixed delay keeps the seed's window end, as the auto delay does.
    config.aec.stream_delay_ms = *s.stream_delay_ms;
    vmec::set_filter_blocks(config.aec, reach_blocks(seed_.far_end_ms, *s.stream_delay_ms));
  }
  vmec::set_nearend_threshold(config.aec, static_cast<float>(s.nearend_threshold));
  config.aec.ns = s.ns;
  config.strip = strip_;
  config.ref = ref_;
  config.bypass = options_.bypass;
  live_ = std::make_unique<LiveAec>(config, 48000, 192);
  const int ns_delay = std::max(0, live_->ns_delay_samples());
  event("config", "AEC: recommended settings, %s, near-end threshold %g; output delay %d samples "
        "(FIFO %d + APM %d + noise suppression %d) at 48 kHz / 192",
        blocks_text(live_->stream_delay_ms(), live_->filter_blocks()).c_str(), s.nearend_threshold,
        live_->latency_samples() + live_->engine_delay_samples(), live_->latency_samples(),
        live_->engine_delay_samples() - ns_delay, ns_delay);
  if (s.ns.engine == vmec::NsEngine::kOff)
    event("config", "noise suppression: off in the settings");
  else
    event("config", "noise suppression: %s%s%s, on", vmec::ns_engine_name(s.ns.engine),
          s.ns.engine == vmec::NsEngine::kWebRtc ? " " : "",
          s.ns.engine == vmec::NsEngine::kWebRtc ? vmec::ns_level_name(s.ns.level) : "");
  replay_ = std::make_unique<probe::ReplayBuffer>(s.replay_seconds, 48000, 192);
  replay_folder_ = s.replay_folder.empty() ? local_folder() / "replays" : s.replay_folder;
  event("config", "replay buffer: the last %d s in memory (%.0f MB); s saves it to %s",
        s.replay_seconds,
        (s.replay_seconds + probe::ReplayBuffer::kSlackSeconds) * 48000.0 * probe::kStreams *
            probe::kCaptureChannels * sizeof(float) / 1e6,
        replay_folder_.u8string().c_str());
  probe_ = std::make_unique<probe::Probe>(options_.record, strip_, ref_, live_.get(), kAudioSlots);
  probe_->set_replay(replay_.get());
  worker_ = std::make_unique<Worker>(*live_, options_.calibrate);
  worker_->start();

  connection_ = std::make_unique<Connection>(*api_, &probe::Probe::callback, probe_.get());
  connection_->set_before_register([this] { return before_register(); });
  hour_ = std::make_unique<Hour>();
  next_status_ = kStatusSeconds;
  next_state_save_ = kStateSaveSeconds;
  started_ = true;
  return true;
}

bool Runtime::before_register() {
  long type = 0;
  if (refused_type_ && api_->VBVMR_GetVoicemeeterType(&type) == 0 && type == *refused_type_)
    return false;
  probe::read_info(*api_, vm_);
  event("config", "VoiceMeeter: %s %s%s; Patch Insert strip 1 L, R: %s", vm_.type_name.c_str(),
        vm_.version.c_str(),
        vm_.parameters_ready ? "" : " (parameters not updated after login; may be stale)",
        vm_.patch_insert.c_str());
  const Layout* layout = layout_for(vm_.type);
  const std::string refused =
      refusal(vm_.type, options_.settings, options_.strip.has_value(), options_.ref.has_value());
  status_.refused = refused;
  if (!refused.empty()) {
    refused_type_ = vm_.type;
    event("error", "%s; not registering", refused.c_str());
    return false;
  }
  refused_type_.reset();
  layout_ = layout;
  const Config& s = options_.settings;
  if (!options_.strip) strip_channels(*layout_, s.strip, strip_);
  if (!options_.ref) bus_channels(*layout_, s.reference, ref_);
  probe_->set_channels(strip_, ref_);
  live_->set_channels(strip_, ref_);
  event("config", "%s channel map%s: strip %d = input insert %d,%d, reference %s = output insert "
        "%d,%d%s",
        layout_->name, layout_->verified ? "" : " from the SDK header, not verified", s.strip,
        strip_[0], strip_[1], s.reference.c_str(), ref_[0], ref_[1],
        options_.strip || options_.ref ? " (channels given on the command line)" : "");
  if (auto_delay_) {
    const DevicePair pair = device_pair(*api_, *layout_, options_.settings);
    if (!pair_known_ || !(pair == pair_)) apply_pair(pair, !pair_known_);
  }
  if (options_.record && writer_ == nullptr) {
    ULARGE_INTEGER free_bytes{};
    const double bytes_per_hour =
        48000.0 * probe::kCaptureChannels * sizeof(float) * kRecordedStreams * 3600.0;
    if (GetDiskFreeSpaceExW(options_.record_dir.c_str(), &free_bytes, nullptr, nullptr))
      event("config", "disk: %.1f GB free in %s; recording takes %.2f GB per hour at 48 kHz",
            free_bytes.QuadPart / 1e9, options_.record_dir.u8string().c_str(),
            bytes_per_hour / 1e9);
    probe::CaptureInfo info;
    info.out_dir = options_.record_dir;
    info.base_name = options_.record_base_name;
    info.in_channels = strip_;
    info.out_channels = ref_;
    info.voicemeeter_type = vm_.type_name;
    info.voicemeeter_version = vm_.version;
    info.remote_dll = library_.dll_path().u8string();
    info.remote_dll_version = dll_version_;
    info.patch_insert = vm_.patch_insert;
    writer_ = std::make_unique<probe::CaptureWriter>(*probe_, std::move(info));
    writer_->start();
  }
  return true;
}

std::string Runtime::describe_pair(const DelayState& state) const {
  const AutoDelay controller(state);
  return "strip device " + device_text(pair_.strip_device) + ", reference device " +
         device_text(pair_.reference_device) + ": " +
         blocks_text(controller.stream_delay_ms(), controller.filter_blocks()) + ", " +
         (pair_.complete() ? stage_name(state.stage) : "not learned without both devices");
}

// A pair without both device names runs on the seed and learns nothing.
void Runtime::apply_pair(const DevicePair& pair, bool first) {
  if (!first) save_state();
  pair_ = pair;
  pair_known_ = true;
  const DelayState state = state_file_.find(pair_).value_or(seed_);
  if (pair_.complete()) {
    worker_->use_state(state);
  } else {
    worker_->use_state(std::nullopt);
    const AutoDelay controller(state);
    live_->set_aec_config(controller.stream_delay_ms(), controller.filter_blocks());
  }
  event("devices", "%s %s (%s)", first ? "auto delay for" : "devices changed:",
        describe_pair(state).c_str(), options_.state_file.u8string().c_str());
}

void Runtime::save_state() {
  if (!auto_delay_ || !pair_.complete()) return;
  const auto s = worker_->auto_state();
  std::string error;
  if (s && !state_file_.store(options_.state_file, pair_, *s, local_time_text(), error))
    event("error", "state: %s", error.c_str());
}

std::string Runtime::delay_mode() {
  if (!auto_delay_) return "fixed";
  if (!pair_known_) return "auto, waiting for the devices";
  if (!pair_.complete()) return "auto, not learning";
  const auto s = worker_->auto_state();
  return s && s->stage != DelayState::Stage::Learned
             ? std::string("auto, ") + stage_name(s->stage)
             : "auto";
}

bool Runtime::drain_events() {
  bool change = false;
  while (const probe::Event* e = probe_->events().front()) {
    if (e->command == VBVMR_CBCOMMAND_BUFFER_IN || e->command == VBVMR_CBCOMMAND_BUFFER_OUT) {
      const int k = e->command == VBVMR_CBCOMMAND_BUFFER_IN ? 0 : 1;
      const double us = e->duration * 1e6 / qpc_frequency_;
      const double budget_us = e->sample_rate > 0 ? e->frames * 1e6 / e->sample_rate : 4000.0;
      window_[k].add(us, budget_us);
      total_[k].add(us, budget_us);
      if (k == 0) hour_->in.add(us, budget_us);
      if (last_buffer_qpc_ != 0) {
        const double gap_ms = (e->qpc - last_buffer_qpc_) * 1000.0 / qpc_frequency_;
        if (gap_ms >= kPauseMs) {
          ++pauses_;
          longest_pause_ms_ = std::max(longest_pause_ms_, gap_ms);
          event("pause", "no callbacks for %.0f ms", gap_ms);
        }
      }
      last_buffer_qpc_ = e->qpc;
      if (e->thread_id != thread_ids_[k]) {
        thread_ids_[k] = e->thread_id;
        int priority = THREAD_PRIORITY_ERROR_RETURN;
        if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e->thread_id)) {
          priority = GetThreadPriority(h);
          CloseHandle(h);
        }
        say("%s callbacks on thread %lu (priority %d)", k == 0 ? "IN" : "OUT", e->thread_id,
            priority);
      }
    } else if (e->command == VBVMR_CBCOMMAND_STARTING) {
      event("voicemeeter", "STARTING: %d Hz, %d samples per call", e->sample_rate, e->frames);
      last_buffer_qpc_ = 0;
    } else {
      event(command_kind(e->command), "%s (%d)", probe::command_name(e->command), e->command);
      if (e->command == VBVMR_CBCOMMAND_CHANGE) change = true;
    }
    probe_->events().pop();
  }
  return change;
}

void Runtime::check_counters() {
  const LiveCounters c = live_->counters();
  auto delta = [&](const char* kind, const char* what, uint64_t now, uint64_t& was) {
    if (now != was)
      event(kind, "%s: %llu (+%llu)", what, static_cast<unsigned long long>(now),
            static_cast<unsigned long long>(now - was));
    was = now;
  };
  delta("anomaly", "reference missing (IN without OUT) after start-up", c.ref_missing,
        reported_.ref_missing);
  delta("anomaly", "reference unused (OUT without IN) after start-up", c.ref_unused,
        reported_.ref_unused);
  delta("anomaly", "pass-through blocks (no pipeline for the format)", c.passthrough_blocks,
        reported_.passthrough_blocks);
  delta("drop", "tracker blocks dropped", c.tracker_drops, reported_.tracker_drops);
  delta("drop", "callback events dropped", probe_->event_drops.load(), reported_event_drops_);
  delta("drop", "recorded blocks dropped", probe_->audio_drops.load(), reported_audio_drops_);
  delta("drop", "blocks over the size limit", probe_->oversize_blocks.load(), reported_oversize_);
  if (c.pipelines != reported_.pipelines && reported_.pipelines != 0)
    event("voicemeeter", "pipeline %u swapped in: output delay %d samples", c.pipelines,
          live_->latency_samples() + live_->engine_delay_samples());
  reported_.pipelines = c.pipelines;
}

void Runtime::check_watchdog(double now) {
  const LiveCounters c = live_->counters();
  for (; reported_.watchdog_trips < c.watchdog_trips; ++reported_.watchdog_trips) {
    ++hour_->watchdog_trips;
    if (watchdog_.on_trip(now))
      event("watchdog", "tripped: the output is the unprocessed mic; latched after 3 trips within "
            "an hour, re-arm by hand (w)");
    else
      event("watchdog", "tripped: the output is the unprocessed mic; re-arming in 60 s");
  }
  if (watchdog_.poll(now)) {
    live_->rearm_watchdog();
    event("watchdog", "re-armed automatically");
  }
}

void Runtime::check_tracker() {
  const TrackerView view = worker_->view();
  if (view.calibrated && !calibration_reported_) {
    calibration_reported_ = true;
    event("delay", "calibration: echo delay %.1f ms as AEC3 sees it (%d windows); stream delay %d "
          "ms, suggested %d ms.%s",
          *view.calibrated, view.accepted, live_->stream_delay_ms(), view.suggested.value_or(-1),
          auto_delay_ ? "" : " Press a to adopt.");
    suggestion_reported_ = view.suggested;
  } else if (calibration_reported_ && view.suggested != suggestion_reported_) {
    if (!auto_delay_)
      event("delay", "suggested stream delay %d ms (lowest echo delay %.1f ms); configured %d ms",
            view.suggested.value_or(-1), view.min.value_or(NAN), live_->stream_delay_ms());
    suggestion_reported_ = view.suggested;
  }
  for (; jumps_reported_ < view.jumps.size(); ++jumps_reported_) {
    const auto& j = view.jumps[jumps_reported_];
    say("echo delay jump %+.1f ms: %.1f -> %.1f ms, at audio time %.1f s", j.to_ms - j.from_ms,
        j.from_ms, j.to_ms, j.time_seconds);
  }
  const bool low = view.level && *view.level < live_->stream_delay_ms() + kLowDelayMarginMs;
  if (low != low_delay_) {
    low_delay_ = low;
    if (low) {
      ++low_delay_warnings_;
      ++hour_->warnings;
      event("warning", "echo delay %.1f ms is less than %.0f ms above the stream delay %d ms; echo "
            "arriving before the stream delay is not cancelled",
            *view.level, kLowDelayMarginMs, live_->stream_delay_ms());
    } else {
      event("warning", "echo delay %s ms is back above the stream delay %d ms + %.0f ms",
            ms_or_dash(view.level).c_str(), live_->stream_delay_ms(), kLowDelayMarginMs);
    }
  }
}

void Runtime::status_tick(double now) {
  using Mode = RuntimeStatus::Mode;
  const LiveCounters c = live_->counters();
  const vmec::AecStats s = live_->aec_stats();
  const TrackerView view = worker_->view();
  const bool quiet = last_buffer_qpc_ == 0 || now - last_callback_seconds() > kQuietSeconds;
  status_.mode = quiet                ? Mode::NoCallbacks
                 : c.watchdog_tripped ? Mode::Watchdog
                 : live_->bypass()    ? Mode::Bypass
                                      : Mode::Aec;
  status_.watchdog_latched = watchdog_.latched();
  status_.stream_delay_ms = live_->stream_delay_ms();
  status_.delay_mode = delay_mode();
  status_.echo_ms = view.level;
  status_.low_delay = low_delay_;
  status_.erle_db = s.erle_db;
  status_.ns = has_ns() ? std::optional<bool>(live_->ns_enabled()) : std::nullopt;
  hour_->seconds[static_cast<int>(status_.mode)] += kStatusSeconds;
  const uint64_t reference_seconds = worker_->reference_seconds();
  if (reference_seconds != reference_seconds_seen_ && status_.mode == Mode::Aec &&
      !std::isnan(s.erle_db))
    hour_->erle.push_back(s.erle_db);
  reference_seconds_seen_ = reference_seconds;
  if (view.level) {
    hour_->echo_min = std::min(hour_->echo_min.value_or(*view.level), *view.level);
    hour_->echo_max = std::max(hour_->echo_max.value_or(*view.level), *view.level);
  }

  if (options_.status) {
    const char* const modes[] = {"AEC", "BYPASS",
                                 status_.watchdog_latched ? "WATCHDOG!" : "WATCHDOG", "NO CALLS"};
    const char* mode = modes[static_cast<int>(status_.mode)];
    std::string echo;
    if (view.enabled) {
      echo = " | echo " + ms_or_dash(view.level) + " ms";
      if (view.calibrated)
        echo += ", range " + ms_or_dash(view.min) + "-" + ms_or_dash(view.max) + ", suggest " +
                std::to_string(view.suggested.value_or(-1));
      else
        echo += " (calibrating " + std::to_string(view.accepted) + "/10)";
      if (low_delay_) echo += " WARNING: echo delay near the stream delay";
    }
    char rec[32] = "";
    if (writer_) std::snprintf(rec, sizeof rec, " | rec %.0f s", writer_->seconds_recorded());
    char line[1024];
    std::snprintf(line, sizeof line,
                  "[%8.1f] %-9s %s | delay %d ms, %d blocks, %s%s | ERL %.1f ERLE %.1f dB | IN %s | "
                  "OUT %s | ref miss %llu unused %llu | drops ev %llu rec %llu trk %llu | pauses "
                  "%llu%s",
                  now, mode, !status_.ns ? "NS -  " : *status_.ns ? "NS on " : "NS off",
                  live_->stream_delay_ms(), s.filter_blocks, status_.delay_mode.c_str(),
                  echo.c_str(), s.erl_db, s.erle_db, window_[0].text().c_str(),
                  window_[1].text().c_str(), static_cast<unsigned long long>(c.ref_missing),
                  static_cast<unsigned long long>(c.ref_unused),
                  static_cast<unsigned long long>(probe_->event_drops.load()),
                  static_cast<unsigned long long>(probe_->audio_drops.load()),
                  static_cast<unsigned long long>(c.tracker_drops),
                  static_cast<unsigned long long>(pauses_), rec);
    options_.status(line);
  }
  window_[0].reset();
  window_[1].reset();

  if (now - hour_->start >= kSummarySeconds) log_summary(now);
}

void Runtime::log_summary(double now) {
  Hour& h = *hour_;
  const LiveCounters c = live_->counters();
  std::string erle = "--";
  if (!h.erle.empty()) {
    std::vector<double> sorted = h.erle;
    std::sort(sorted.begin(), sorted.end());
    char text[32];
    std::snprintf(text, sizeof text, "%.1f dB", sorted[sorted.size() / 2]);
    erle = text;
  }
  const auto count = [](uint64_t now_value, uint64_t was) {
    return static_cast<unsigned long long>(now_value - was);
  };
  event("summary",
        "%.0f min: AEC %.1f min, bypass %.1f, watchdog %.1f, no callbacks %.1f | IN mean %.0f us, "
        "p99.9 %.0f, max %.0f, >50%% %llu, >100%% %llu | ERLE median %s over %zu s with reference | "
        "echo %s-%s ms; stream delay %d ms, %d blocks, %s | resyncs %llu, pauses %llu, "
        "registrations %d, ref missing %llu, unused %llu, drops %llu, warnings %llu, delay changes "
        "%llu, watchdog trips %llu",
        (now - h.start) / 60.0, h.seconds[0] / 60.0, h.seconds[1] / 60.0, h.seconds[2] / 60.0,
        h.seconds[3] / 60.0, h.in.mean(), h.in.calls() ? h.in.quantile(0.999) : 0.0, h.in.max(),
        static_cast<unsigned long long>(h.in.over_half()),
        static_cast<unsigned long long>(h.in.over_budget()), erle.c_str(), h.erle.size(),
        ms_or_dash(h.echo_min).c_str(), ms_or_dash(h.echo_max).c_str(), live_->stream_delay_ms(),
        live_->filter_blocks(), delay_mode().c_str(), count(resyncs_, h.resyncs),
        count(pauses_, h.pauses), connection_->registrations() - h.registrations,
        count(c.ref_missing, h.counters.ref_missing), count(c.ref_unused, h.counters.ref_unused),
        count(probe_->event_drops.load() + probe_->audio_drops.load() + c.tracker_drops,
              h.event_drops + h.audio_drops + h.counters.tracker_drops),
        static_cast<unsigned long long>(h.warnings), count(delay_changes_, h.delay_changes),
        static_cast<unsigned long long>(h.watchdog_trips));

  Hour next;
  next.start = now;
  next.counters = c;
  next.pauses = pauses_;
  next.resyncs = resyncs_;
  next.delay_changes = delay_changes_;
  next.event_drops = probe_->event_drops.load();
  next.audio_drops = probe_->audio_drops.load();
  next.registrations = connection_->registrations();
  *hour_ = std::move(next);
}

void Runtime::poll() {
  if (!started_ || stopped_) return;
  double now = seconds();
  std::vector<Connection::Event> connection_events;
  connection_->poll(now, last_callback_seconds(), connection_events);
  for (const Connection::Event& e : connection_events) event(e.kind.c_str(), "%s", e.text.c_str());

  if (drain_events() && connection_->registered()) {
    const long stopped = api_->VBVMR_AudioCallbackStop();
    const long started = api_->VBVMR_AudioCallbackStart();
    event("voicemeeter", "restart after CHANGE: stop -> %ld, start -> %ld", stopped, started);
    if (started != 0) event("error", "VBVMR_AudioCallbackStart failed (%ld)", started);
  }
  now = seconds();

  if (auto_delay_ && pair_known_ && connection_->voicemeeter_running() &&
      api_->VBVMR_IsParametersDirty() == 1) {
    const DevicePair pair = device_pair(*api_, *layout_, options_.settings);
    if (!(pair == pair_)) apply_pair(pair, false);
  }

  bool delay_changed = false;
  for (const AutoDelay::Change& change : worker_->take_changes()) {
    event("delay", "stream delay %s -> %s: %s", blocks_text(change.from_ms, change.from_blocks).c_str(),
          blocks_text(change.to_ms, change.to_blocks).c_str(), change_reason(change).c_str());
    ++delay_changes_;
    delay_changed = true;
  }
  if (delay_changed || now >= next_state_save_) {
    save_state();
    next_state_save_ = now + kStateSaveSeconds;
  }
  for (const Resync& r : worker_->take_resyncs()) {
    ++resyncs_;
    event("resync", "VoiceMeeter inserted %d zero samples (%.0f ms) into the mic at audio time "
          "%.1f s",
          r.samples, r.samples * 1000.0 / 48000.0, r.audio_seconds);
  }

  check_counters();
  check_watchdog(now);
  check_tracker();
  if (now >= next_status_) {
    next_status_ += kStatusSeconds;
    if (next_status_ < now) next_status_ = now + kStatusSeconds;
    status_tick(now);
  }
  if (replay_save_.valid() &&
      replay_save_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    report_replay(replay_save_.get());
  const bool replay_unavailable = replay_->skipping();
  if (replay_unavailable && !replay_unavailable_)
    event("replay", "%s", replay_->unavailable_reason().c_str());
  replay_unavailable_ = replay_unavailable;
  if (recording_failed() && !recording_failure_reported_) {
    recording_failure_reported_ = true;
    event("error", "recording failed; see the messages above");
  }
}

void Runtime::toggle_bypass() {
  live_->set_bypass(!live_->bypass());
  event("user", "bypass %s", live_->bypass() ? "on" : "off");
}

void Runtime::toggle_ns() {
  if (!has_ns()) {
    say("noise suppression is off in the settings ([ns] engine)");
    return;
  }
  live_->set_ns_enabled(!live_->ns_enabled());
  event("user", "noise suppression %s", live_->ns_enabled() ? "on" : "off");
}

void Runtime::adopt_suggestion() {
  const TrackerView view = worker_->view();
  if (auto_delay_) {
    say("the stream delay is auto; a adopts the suggestion only with a fixed delay");
  } else if (view.suggested) {
    live_->set_aec_config(*view.suggested, reach_blocks(seed_.far_end_ms, *view.suggested));
    event("user", "stream delay set to %s (suggested; lowest echo delay %.1f ms)",
          blocks_text(live_->stream_delay_ms(), live_->filter_blocks()).c_str(), *view.min);
  } else {
    say("no suggested stream delay yet");
  }
}

void Runtime::reset_aec() {
  live_->request_reset();
  event("user", "AEC3 reset requested");
}

void Runtime::add_marker() {
  live_->add_marker();
  event("user", "marker %u", live_->markers());
}

void Runtime::rearm_watchdog() {
  watchdog_.manual_rearm();
  live_->rearm_watchdog();
  event("watchdog", "re-armed by hand");
}

void Runtime::save_replay() {
  if (replay_save_.valid()) {
    say("a replay save is already running");
    return;
  }
  ReplayContext context;
  context.folder = replay_folder_;
  context.base_name = probe::local_timestamp() + "_replay";
  context.in_channels = strip_;
  context.out_channels = ref_;
  context.voicemeeter_type = vm_.type_name;
  context.voicemeeter_version = vm_.version;
  context.remote_dll = library_.dll_path().u8string();
  context.remote_dll_version = dll_version_;
  context.patch_insert = vm_.patch_insert;
  context.stream_delay_mode = delay_mode();
  context.stream_delay_ms = live_->stream_delay_ms();
  context.filter_blocks = live_->filter_blocks();
  context.aec_stats = live_->aec_stats();
  const TrackerView view = worker_->view();
  context.echo_level_ms = view.level;
  context.echo_min_ms = view.min;
  context.echo_max_ms = view.max;
  const double seconds = options_.settings.replay_seconds;
  event("replay", "saving the last %.0f s to %s", seconds,
        (replay_folder_ / context.base_name).u8string().c_str());
  status_.replay = RuntimeStatus::Replay::Saving;
  const probe::ReplayBuffer* buffer = replay_.get();
  replay_save_ = std::async(std::launch::async, [buffer, seconds, context] {
    return live::save_replay(*buffer, seconds, context);
  });
}

void Runtime::report_replay(ReplayResult r) {
  status_.replay = r.ok ? RuntimeStatus::Replay::Saved : RuntimeStatus::Replay::Failed;
  status_.replay_time = local_time_text().substr(11);
  if (!r.ok) {
    event("error", "replay not saved: %s", r.error.c_str());
    return;
  }
  event("replay", "saved %s: %.1f s%s, %d resyncs, %d anomalies, %d pauses; aec_harness "
        "--captures \"%s\" --manifest \"%s\" --live",
        r.sidecar.u8string().c_str(), r.seconds,
        r.intact ? "" : " (incomplete: overwritten while saving)", r.resyncs, r.anomalies,
        r.pauses, replay_folder_.u8string().c_str(), r.manifest.u8string().c_str());
}

void Runtime::stop() {
  if (!started_ || stopped_) return;
  stopped_ = true;
  if (replay_save_.valid()) report_replay(replay_save_.get());
  std::vector<Connection::Event> connection_events;
  connection_->close(&connection_events);
  for (const Connection::Event& e : connection_events) event(e.kind.c_str(), "%s", e.text.c_str());
  drain_events();
  worker_->stop();
  save_state();
  if (writer_) writer_->stop();
  const double elapsed = seconds();
  log_summary(elapsed);

  const LiveCounters c = live_->counters();
  const TrackerView view = worker_->view();
  char line[512];
  auto out = [&](const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    console_(line);
  };
  out("summary over %.1f s:\n", elapsed);
  out("  IN  %llu calls, %s\n", static_cast<unsigned long long>(total_[0].calls()),
      total_[0].text().c_str());
  out("  OUT %llu calls, %s\n", static_cast<unsigned long long>(total_[1].calls()),
      total_[1].text().c_str());
  out("  blocks: %llu processed, %llu watchdog, %llu pass-through; watchdog trips %llu; "
      "pipelines %u\n",
      static_cast<unsigned long long>(c.processed_blocks),
      static_cast<unsigned long long>(c.watchdog_blocks),
      static_cast<unsigned long long>(c.passthrough_blocks),
      static_cast<unsigned long long>(c.watchdog_trips), c.pipelines);
  out("  reference anomalies after start-up: %llu missing, %llu unused; during start-up: %llu "
      "missing, %llu unused\n",
      static_cast<unsigned long long>(c.ref_missing), static_cast<unsigned long long>(c.ref_unused),
      static_cast<unsigned long long>(c.ref_missing_startup),
      static_cast<unsigned long long>(c.ref_unused_startup));
  out("  pauses %llu (longest %.0f ms), resyncs %llu, registrations %d; drops: events %llu, "
      "recording %llu, tracker %llu, oversize %llu\n",
      static_cast<unsigned long long>(pauses_), longest_pause_ms_,
      static_cast<unsigned long long>(resyncs_), connection_->registrations(),
      static_cast<unsigned long long>(probe_->event_drops.load()),
      static_cast<unsigned long long>(probe_->audio_drops.load()),
      static_cast<unsigned long long>(c.tracker_drops),
      static_cast<unsigned long long>(probe_->oversize_blocks.load()));
  if (view.enabled)
    out("  echo delay: calibrated %s ms, range %s-%s ms, %zu jumps, %d/%d windows accepted; "
        "stream delay %s, %s, suggested %d; %llu low-delay warnings\n",
        ms_or_dash(view.calibrated).c_str(), ms_or_dash(view.min).c_str(),
        ms_or_dash(view.max).c_str(), view.jumps.size(), view.accepted,
        view.accepted + view.rejected,
        blocks_text(live_->stream_delay_ms(), live_->filter_blocks()).c_str(),
        delay_mode().c_str(), view.suggested.value_or(-1),
        static_cast<unsigned long long>(low_delay_warnings_));
  event("stop", "vm_aec stopped after %.0f s", elapsed);
  log_.close();
}

}  // namespace live
