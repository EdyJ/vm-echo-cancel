// vm_aec: live echo cancellation in VoiceMeeter's callback. Runs AecProcessor on the mic strip with
// the reference bus as the echo reference, tracks the echo delay, reports status once a second and
// optionally records mic, reference and output.

#include "capture_writer.h"
#include "delay_tracker.h"
#include "live_aec.h"
#include "probe.h"
#include "session.h"
#include "vmremote.h"

#include <conio.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr DWORD kLoopMs = 50;
constexpr DWORD kWorkerMs = 5;
constexpr double kStatusSeconds = 1.0;
constexpr double kPauseMs = 50.0;
// Warn while the echo delay is less than this above the stream delay: echo arriving before the
// stream delay is outside AEC3's filter.
constexpr double kLowDelayMarginMs = 1.0;
constexpr size_t kAudioSlots = 2048;
constexpr int kRecordedStreams = 3;

const char* const kUsage =
    "usage: vm_aec [--delay-ms N] [--no-calibrate] [--bypass] [--record LABEL] [--out DIR]\n"
    "              [--seconds N] [--log FILE] [--strip-channels L,R] [--ref-channels L,R]\n"
    "              [--priority normal|above|high]\n"
    "  --delay-ms N          echo delay reported to AEC3 (default 44, from recommended_aec_settings())\n"
    "  --no-calibrate        do not measure the echo delay\n"
    "  --bypass              start in bypass\n"
    "  --record LABEL        record DIR/<yyyymmdd-hhmmss>_LABEL_{mic,ref,out}.wav + .json\n"
    "  --out DIR             recording folder (default: captures\\m3)\n"
    "  --seconds N           stop after N seconds (default: run until q or Ctrl+C)\n"
    "  --log FILE            also write the console log to FILE (default with --record:\n"
    "                        DIR/<yyyymmdd-hhmmss>_LABEL.log)\n"
    "  --strip-channels L,R  input insert channels processed (default 0,1: strip 1)\n"
    "  --ref-channels L,R    output insert channels used as the reference (default 0,1: A1)\n"
    "  --priority CLASS      process priority class (default normal)\n";

const char* const kKeys =
    "keys: b bypass on/off, a adopt the suggested echo delay, r reset AEC3, m marker,\n"
    "      w re-arm the watchdog, q quit\n";

struct Options {
  int delay_ms = vmec::recommended_aec_settings().stream_delay_ms;
  bool calibrate = true;
  bool bypass = false;
  std::string label;
  std::filesystem::path out_dir = std::filesystem::path("captures") / "m3";
  double seconds = 0.0;
  std::filesystem::path log_file;
  probe::Probe::Channels strip{0, 1};
  probe::Probe::Channels ref{0, 1};
  std::string priority = "normal";
};

bool parse_options(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--delay-ms" && has_value) {
      options.delay_ms = std::atoi(argv[++i]);
      if (options.delay_ms < 0 || options.delay_ms > 500) {
        std::fprintf(stderr, "--delay-ms: expected 0-500\n");
        return false;
      }
    } else if (arg == "--no-calibrate") {
      options.calibrate = false;
    } else if (arg == "--bypass") {
      options.bypass = true;
    } else if (arg == "--record" && has_value) {
      options.label = argv[++i];
      if (!probe::valid_label(options.label)) {
        std::fprintf(stderr, "--record: use letters, digits, '-' and '_' only\n");
        return false;
      }
    } else if (arg == "--out" && has_value) {
      options.out_dir = argv[++i];
    } else if (arg == "--seconds" && has_value) {
      options.seconds = std::atof(argv[++i]);
      if (options.seconds <= 0.0) {
        std::fprintf(stderr, "--seconds: expected a positive number\n");
        return false;
      }
    } else if (arg == "--log" && has_value) {
      options.log_file = argv[++i];
    } else if ((arg == "--strip-channels" || arg == "--ref-channels") && has_value) {
      if (!probe::parse_channels(argv[++i],
                                 arg == "--strip-channels" ? options.strip : options.ref)) {
        std::fprintf(stderr, "%s: expected two channel indices, e.g. 0,1\n", arg.c_str());
        return false;
      }
    } else if (arg == "--priority" && has_value) {
      options.priority = argv[++i];
      if (options.priority != "normal" && options.priority != "above" &&
          options.priority != "high") {
        std::fprintf(stderr, "--priority: expected normal, above or high\n");
        return false;
      }
    } else {
      std::fprintf(stderr, "%s", kUsage);
      return false;
    }
  }
  return true;
}

FILE* g_log = nullptr;

void log(const char* format, ...) {
  va_list args;
  va_start(args, format);
  std::vprintf(format, args);
  va_end(args);
  std::fflush(stdout);
  if (g_log != nullptr) {
    va_start(args, format);
    std::vfprintf(g_log, format, args);
    va_end(args);
    std::fflush(g_log);
  }
}

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

std::string ms_or_dash(const std::optional<double>& v) {
  if (!v) return "--";
  char text[32];
  std::snprintf(text, sizeof text, "%.1f", *v);
  return text;
}

// Durations of callback calls in 1 us bins up to 8 ms, against the block's duration.
class Timing {
 public:
  void add(double us, double budget_us) {
    ++calls_;
    sum_ += us;
    min_ = std::min(min_, us);
    max_ = std::max(max_, us);
    if (us > 0.5 * budget_us) ++over_half_;
    if (us > budget_us) ++over_budget_;
    const size_t bin = us < 0.0 ? 0 : std::min(static_cast<size_t>(us), kBins);
    ++bins_[bin];
  }

  uint64_t calls() const { return calls_; }
  uint64_t over_half() const { return over_half_; }
  uint64_t over_budget() const { return over_budget_; }

  // Upper edge of the bin holding the q quantile; the maximum when it is in the overflow bin.
  double quantile(double q) const {
    const double target = q * static_cast<double>(calls_);
    uint64_t seen = 0;
    for (size_t b = 0; b < kBins; ++b) {
      seen += bins_[b];
      if (static_cast<double>(seen) >= target) return static_cast<double>(b + 1);
    }
    return max_;
  }

  // "min/mean/max/p99.9 us, >half n, >budget n"
  std::string text() const {
    if (calls_ == 0) return "no calls";
    char text[160];
    std::snprintf(text, sizeof text, "%.0f/%.0f/%.0f/%.0f us, >50%% %llu, >100%% %llu", min_,
                  sum_ / calls_, max_, quantile(0.999),
                  static_cast<unsigned long long>(over_half_),
                  static_cast<unsigned long long>(over_budget_));
    return text;
  }

  void reset() { *this = Timing(); }

 private:
  static constexpr size_t kBins = 8000;
  uint64_t calls_ = 0, over_half_ = 0, over_budget_ = 0;
  double sum_ = 0.0, min_ = 1e300, max_ = 0.0;
  std::array<uint32_t, kBins + 1> bins_{};
};

struct TrackerView {
  bool enabled = false;
  double seconds = 0.0;
  int accepted = 0, rejected = 0;
  std::optional<double> last, level, calibrated, min, max;
  std::optional<int> suggested;
  std::vector<live::DelayTracker::Jump> jumps;
};

// The worker thread: LiveAec::service() and the delay tracker.
class Worker {
 public:
  Worker(live::LiveAec& live, bool track) : live_(live), track_(track) { view_.enabled = track; }
  ~Worker() { stop(); }

  void start() { thread_ = std::thread([this] { run(); }); }
  void stop() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
  }

  TrackerView view() {
    std::lock_guard<std::mutex> lock(mutex_);
    return view_;
  }

 private:
  void run() {
    while (!stop_.load()) {
      live_.service();
      bool analysed = false;
      while (const live::TrackerBlock* block = live_.tracker_ring().front()) {
        if (track_) analysed = add(*block) || analysed;
        live_.tracker_ring().pop();
      }
      if (analysed) publish();
      Sleep(kWorkerMs);
    }
  }

  // Returns whether the tracker's window counts changed.
  bool add(const live::TrackerBlock& block) {
    if (tracker_ == nullptr || block.sample_rate != tracker_rate_) {
      tracker_ = std::make_unique<live::DelayTracker>(block.sample_rate);
      tracker_rate_ = block.sample_rate;
    } else if (block.pipeline != pipeline_ || block.position != next_position_) {
      tracker_->restart();
    }
    pipeline_ = block.pipeline;
    next_position_ = block.position + block.frames;
    const int windows = tracker_->accepted_windows() + tracker_->rejected_windows();
    tracker_->add(block.mic, block.ref, block.frames);
    return tracker_->accepted_windows() + tracker_->rejected_windows() != windows;
  }

  void publish() {
    std::lock_guard<std::mutex> lock(mutex_);
    view_.seconds = tracker_->seconds();
    view_.accepted = tracker_->accepted_windows();
    view_.rejected = tracker_->rejected_windows();
    view_.last = tracker_->last_ms();
    view_.level = tracker_->level_ms();
    view_.calibrated = tracker_->calibrated_ms();
    view_.min = tracker_->min_level_ms();
    view_.max = tracker_->max_level_ms();
    view_.suggested = tracker_->suggested_stream_delay_ms();
    view_.jumps = tracker_->jumps();
  }

  live::LiveAec& live_;
  const bool track_;
  std::thread thread_;
  std::atomic<bool> stop_{false};

  std::unique_ptr<live::DelayTracker> tracker_;
  int tracker_rate_ = 0;
  uint32_t pipeline_ = 0;
  uint64_t next_position_ = 0;

  std::mutex mutex_;
  TrackerView view_;
};

const char* priority_name(DWORD priority_class) {
  switch (priority_class) {
    case NORMAL_PRIORITY_CLASS: return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS: return "above normal";
    case HIGH_PRIORITY_CLASS: return "high";
    case REALTIME_PRIORITY_CLASS: return "realtime";
    default: return "other";
  }
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parse_options(argc, argv, options)) return 2;
  const bool record = !options.label.empty();
  const std::string base_name = probe::local_timestamp() + "_" + (record ? options.label : "");

  if (record) {
    std::error_code ec;
    std::filesystem::create_directories(options.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", options.out_dir.string().c_str(),
                   ec.message().c_str());
      return 1;
    }
    if (options.log_file.empty()) options.log_file = options.out_dir / (base_name + ".log");
  }
  if (!options.log_file.empty()) {
    g_log = _wfsopen(options.log_file.c_str(), L"a", _SH_DENYWR);
    if (g_log == nullptr) {
      std::fprintf(stderr, "cannot open %s\n", options.log_file.string().c_str());
      return 1;
    }
  }

  const auto dir = vmremote::find_install_dir();
  if (!dir) {
    std::fprintf(stderr, "VoiceMeeter is not installed (uninstall registry key not found)\n");
    return 1;
  }
  vmremote::Library library;
  std::string error;
  if (!library.load(*dir, error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  const T_VBVMR_INTERFACE& api = library.api();
  const std::string dll_version = vmremote::file_version(library.dll_path()).value_or("unknown");
  log("remote DLL: %s, file version %s\n", library.dll_path().string().c_str(), dll_version.c_str());

  if (options.priority != "normal") {
    const DWORD wanted = options.priority == "high" ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
    if (!SetPriorityClass(GetCurrentProcess(), wanted))
      log("SetPriorityClass failed (%lu)\n", GetLastError());
  }
  log("process priority class: %s\n", priority_name(GetPriorityClass(GetCurrentProcess())));

  // Everything the callback touches is built before registration.
  live::LiveConfig config;
  config.aec.stream_delay_ms = options.delay_ms;
  config.strip = options.strip;
  config.ref = options.ref;
  config.bypass = options.bypass;
  live::LiveAec live(config, 48000, 192);
  log("AEC: recommended settings, stream delay %d ms; output delay %d samples (FIFO %d + APM %d) "
      "at 48 kHz / 192\n",
      options.delay_ms, live.latency_samples() + live.engine_delay_samples(),
      live.latency_samples(), live.engine_delay_samples());
  probe::Probe probe(record, options.strip, options.ref, &live, kAudioSlots);

  probe::VoicemeeterInfo vm;
  if (!probe::login(api, vm, error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  if (!vm.parameters_ready) log("VoiceMeeter parameters not updated after login; readings may be stale\n");
  log("VoiceMeeter: %s %s; Patch Insert strip 1 L, R: %s\n", vm.type_name.c_str(),
      vm.version.c_str(), vm.patch_insert.c_str());

  std::unique_ptr<probe::CaptureWriter> writer;
  if (record) {
    ULARGE_INTEGER free_bytes{};
    const double bytes_per_hour = 48000.0 * probe::kCaptureChannels * sizeof(float) *
                                  kRecordedStreams * 3600.0;
    if (GetDiskFreeSpaceExW(options.out_dir.c_str(), &free_bytes, nullptr, nullptr))
      log("disk: %.1f GB free in %s; recording takes %.2f GB per hour at 48 kHz\n",
          free_bytes.QuadPart / 1e9, options.out_dir.string().c_str(), bytes_per_hour / 1e9);
    probe::CaptureInfo info;
    info.out_dir = options.out_dir;
    info.base_name = base_name;
    info.in_channels = options.strip;
    info.out_channels = options.ref;
    info.voicemeeter_type = vm.type_name;
    info.voicemeeter_version = vm.version;
    info.remote_dll = library.dll_path().string();
    info.remote_dll_version = dll_version;
    info.patch_insert = vm.patch_insert;
    writer = std::make_unique<probe::CaptureWriter>(probe, std::move(info));
    writer->start();
  }

  Worker worker(live, options.calibrate);
  worker.start();
  probe::install_console_handler();

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  const double qpc_frequency = static_cast<double>(frequency.QuadPart);
  const int64_t t0 = qpc_now();
  auto seconds_since = [&](int64_t qpc) { return (qpc - t0) / qpc_frequency; };

  char client_name[64] = "vm-echo-cancel";
  const long registered = api.VBVMR_AudioCallbackRegister(
      VBVMR_AUDIOCALLBACK_IN | VBVMR_AUDIOCALLBACK_OUT, &probe::Probe::callback, &probe, client_name);
  int exit_code = 0;
  if (registered != 0) {
    if (registered == 1)
      std::fprintf(stderr, "audio callback already registered by \"%.64s\"\n", client_name);
    else
      std::fprintf(stderr, "VBVMR_AudioCallbackRegister failed (%ld)\n", registered);
    exit_code = 1;
  } else {
    const long started = api.VBVMR_AudioCallbackStart();
    log("[%8.3f] registered IN | OUT, start -> %ld\n", seconds_since(qpc_now()), started);
    if (started != 0) exit_code = 1;
  }
  log("%s", kKeys);

  Timing window[2], total[2];  // IN, OUT
  int64_t last_buffer_qpc = 0;
  uint64_t pauses = 0;
  double longest_pause_ms = 0.0;
  DWORD thread_ids[2] = {0, 0};
  live::LiveCounters reported{};
  bool calibration_reported = false;
  std::optional<int> suggestion_reported;
  size_t jumps_reported = 0;
  bool low_delay = false;
  uint64_t low_delay_warnings = 0;
  double next_status = kStatusSeconds;

  auto drain_events = [&]() {
    bool change = false;
    while (const probe::Event* e = probe.events().front()) {
      const double t = seconds_since(e->qpc);
      if (e->command == VBVMR_CBCOMMAND_BUFFER_IN || e->command == VBVMR_CBCOMMAND_BUFFER_OUT) {
        const int k = e->command == VBVMR_CBCOMMAND_BUFFER_IN ? 0 : 1;
        const double us = e->duration * 1e6 / qpc_frequency;
        const double budget_us = e->sample_rate > 0 ? e->frames * 1e6 / e->sample_rate : 4000.0;
        window[k].add(us, budget_us);
        total[k].add(us, budget_us);
        if (last_buffer_qpc != 0) {
          const double gap_ms = (e->qpc - last_buffer_qpc) * 1000.0 / qpc_frequency;
          if (gap_ms >= kPauseMs) {
            ++pauses;
            longest_pause_ms = std::max(longest_pause_ms, gap_ms);
            log("[%8.3f] pause: no callbacks for %.0f ms\n", t, gap_ms);
          }
        }
        last_buffer_qpc = e->qpc;
        if (e->thread_id != thread_ids[k]) {
          thread_ids[k] = e->thread_id;
          int priority = THREAD_PRIORITY_ERROR_RETURN;
          if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, e->thread_id)) {
            priority = GetThreadPriority(h);
            CloseHandle(h);
          }
          log("[%8.3f] %s callbacks on thread %lu (priority %d)\n", t, k == 0 ? "IN" : "OUT",
              e->thread_id, priority);
        }
      } else if (e->command == VBVMR_CBCOMMAND_STARTING) {
        log("[%8.3f] STARTING: %d Hz, %d samples per call\n", t, e->sample_rate, e->frames);
        last_buffer_qpc = 0;
      } else {
        log("[%8.3f] %s (%d)\n", t, probe::command_name(e->command), e->command);
        if (e->command == VBVMR_CBCOMMAND_CHANGE) change = true;
      }
      probe.events().pop();
    }
    return change;
  };

  auto counter_delta = [&](const char* what, uint64_t now, uint64_t& was, double t) {
    if (now != was) log("[%8.3f] %s: %llu (+%llu)\n", t, what, static_cast<unsigned long long>(now),
                        static_cast<unsigned long long>(now - was));
    was = now;
  };

  while (exit_code == 0 && !probe::stop_requested()) {
    if (drain_events()) {
      const long stopped = api.VBVMR_AudioCallbackStop();
      const long started = api.VBVMR_AudioCallbackStart();
      log("[%8.3f] restart after CHANGE: stop -> %ld, start -> %ld\n", seconds_since(qpc_now()),
          stopped, started);
    }
    api.VBVMR_IsParametersDirty();
    const double now = seconds_since(qpc_now());

    bool quit = false;
    while (_kbhit()) {
      const int key = std::tolower(_getch());
      if (key == 'b') {
        live.set_bypass(!live.bypass());
        log("[%8.3f] bypass %s\n", now, live.bypass() ? "on" : "off");
      } else if (key == 'a') {
        const TrackerView view = worker.view();
        if (view.suggested) {
          live.set_stream_delay_ms(*view.suggested);
          log("[%8.3f] stream delay set to %d ms (suggested; lowest echo delay %.1f ms)\n", now,
              *view.suggested, *view.min);
        } else {
          log("[%8.3f] no suggested stream delay yet\n", now);
        }
      } else if (key == 'r') {
        live.request_reset();
        log("[%8.3f] AEC3 reset requested\n", now);
      } else if (key == 'm') {
        live.add_marker();
        log("[%8.3f] marker %u\n", now, live.markers());
      } else if (key == 'w') {
        live.rearm_watchdog();
        log("[%8.3f] watchdog re-armed\n", now);
      } else if (key == 'q') {
        quit = true;
      } else if (key == 'h' || key == '?') {
        log("%s", kKeys);
      }
    }
    if (quit) break;

    const live::LiveCounters c = live.counters();
    counter_delta("reference missing (IN without OUT) after start-up", c.ref_missing,
                  reported.ref_missing, now);
    counter_delta("reference unused (OUT without IN) after start-up", c.ref_unused,
                  reported.ref_unused, now);
    counter_delta("watchdog trips", c.watchdog_trips, reported.watchdog_trips, now);
    counter_delta("pass-through blocks (no pipeline for the format)", c.passthrough_blocks,
                  reported.passthrough_blocks, now);
    if (c.pipelines != reported.pipelines && reported.pipelines != 0)
      log("[%8.3f] pipeline %u swapped in: output delay %d samples\n", now, c.pipelines,
          live.latency_samples() + live.engine_delay_samples());
    reported.pipelines = c.pipelines;

    const TrackerView view = worker.view();
    if (view.calibrated && !calibration_reported) {
      calibration_reported = true;
      log("[%8.3f] calibration: echo delay %.1f ms as AEC3 sees it (%d windows); configured "
          "stream delay %d ms, suggested %d ms. Press a to adopt.\n",
          now, *view.calibrated, view.accepted, live.stream_delay_ms(), view.suggested.value_or(-1));
      suggestion_reported = view.suggested;
    } else if (calibration_reported && view.suggested != suggestion_reported) {
      log("[%8.3f] suggested stream delay %d ms (lowest echo delay %.1f ms); configured %d ms\n",
          now, view.suggested.value_or(-1), view.min.value_or(NAN), live.stream_delay_ms());
      suggestion_reported = view.suggested;
    }
    for (; jumps_reported < view.jumps.size(); ++jumps_reported) {
      const auto& j = view.jumps[jumps_reported];
      log("[%8.3f] echo delay jump %+.1f ms: %.1f -> %.1f ms, at audio time %.1f s\n", now,
          j.to_ms - j.from_ms, j.from_ms, j.to_ms, j.time_seconds);
    }
    const bool low = view.level && *view.level < live.stream_delay_ms() + kLowDelayMarginMs;
    if (low != low_delay) {
      low_delay = low;
      if (low) {
        ++low_delay_warnings;
        log("[%8.3f] WARNING: echo delay %.1f ms is less than %.0f ms above the stream delay %d ms; "
            "echo arriving before the stream delay is not cancelled\n",
            now, *view.level, kLowDelayMarginMs, live.stream_delay_ms());
      } else {
        log("[%8.3f] echo delay %s ms is back above the stream delay %d ms + %.0f ms\n", now,
            ms_or_dash(view.level).c_str(), live.stream_delay_ms(), kLowDelayMarginMs);
      }
    }

    if (now >= next_status) {
      next_status += kStatusSeconds;
      const vmec::AecStats s = live.aec_stats();
      const char* mode = c.watchdog_tripped ? "WATCHDOG" : live.bypass() ? "BYPASS" : "AEC";
      std::string echo;
      if (view.enabled) {
        echo = " | echo " + ms_or_dash(view.level) + " ms";
        if (view.calibrated)
          echo += ", range " + ms_or_dash(view.min) + "-" + ms_or_dash(view.max) + ", suggest " +
                  std::to_string(view.suggested.value_or(-1));
        else
          echo += " (calibrating " + std::to_string(view.accepted) + "/10)";
        if (low_delay) echo += " WARNING: echo delay near the stream delay";
      }
      char rec[32] = "";
      if (writer) std::snprintf(rec, sizeof rec, " | rec %.0f s", writer->seconds_recorded());
      log("[%8.1f] %-8s delay %d ms%s | ERL %.1f ERLE %.1f dB | IN %s | OUT %s | ref miss %llu "
          "unused %llu | drops ev %llu rec %llu trk %llu | pauses %llu%s\n",
          now, mode, live.stream_delay_ms(), echo.c_str(), s.erl_db, s.erle_db,
          window[0].text().c_str(), window[1].text().c_str(),
          static_cast<unsigned long long>(c.ref_missing),
          static_cast<unsigned long long>(c.ref_unused),
          static_cast<unsigned long long>(probe.event_drops.load()),
          static_cast<unsigned long long>(probe.audio_drops.load()),
          static_cast<unsigned long long>(c.tracker_drops), static_cast<unsigned long long>(pauses),
          rec);
      window[0].reset();
      window[1].reset();
    }

    if (options.seconds > 0.0 && now >= options.seconds) break;
    if (writer && writer->failed()) {
      exit_code = 1;
      break;
    }
    Sleep(kLoopMs);
  }

  const double elapsed = seconds_since(qpc_now());
  if (registered == 0) {
    const long unregistered = api.VBVMR_AudioCallbackUnregister();
    log("[%8.3f] unregistered -> %ld\n", elapsed, unregistered);
    drain_events();
  }
  worker.stop();
  if (writer) {
    writer->stop();
    if (writer->failed()) exit_code = 1;
  }
  api.VBVMR_Logout();

  const live::LiveCounters c = live.counters();
  const TrackerView view = worker.view();
  log("summary over %.1f s:\n", elapsed);
  log("  IN  %llu calls, %s\n", static_cast<unsigned long long>(total[0].calls()),
      total[0].text().c_str());
  log("  OUT %llu calls, %s\n", static_cast<unsigned long long>(total[1].calls()),
      total[1].text().c_str());
  log("  blocks: %llu processed, %llu watchdog, %llu pass-through; watchdog trips %llu; "
      "pipelines %u\n",
      static_cast<unsigned long long>(c.processed_blocks),
      static_cast<unsigned long long>(c.watchdog_blocks),
      static_cast<unsigned long long>(c.passthrough_blocks),
      static_cast<unsigned long long>(c.watchdog_trips), c.pipelines);
  log("  reference anomalies after start-up: %llu missing, %llu unused; during start-up: %llu "
      "missing, %llu unused\n",
      static_cast<unsigned long long>(c.ref_missing), static_cast<unsigned long long>(c.ref_unused),
      static_cast<unsigned long long>(c.ref_missing_startup),
      static_cast<unsigned long long>(c.ref_unused_startup));
  log("  pauses %llu (longest %.0f ms); drops: events %llu, recording %llu, tracker %llu, "
      "oversize %llu\n",
      static_cast<unsigned long long>(pauses), longest_pause_ms,
      static_cast<unsigned long long>(probe.event_drops.load()),
      static_cast<unsigned long long>(probe.audio_drops.load()),
      static_cast<unsigned long long>(c.tracker_drops),
      static_cast<unsigned long long>(probe.oversize_blocks.load()));
  if (view.enabled)
    log("  echo delay: calibrated %s ms, range %s-%s ms, %zu jumps, %d/%d windows accepted; "
        "stream delay %d ms (configured %d), suggested %d; %llu low-delay warnings\n",
        ms_or_dash(view.calibrated).c_str(), ms_or_dash(view.min).c_str(),
        ms_or_dash(view.max).c_str(), view.jumps.size(), view.accepted,
        view.accepted + view.rejected, live.stream_delay_ms(), options.delay_ms,
        view.suggested.value_or(-1), static_cast<unsigned long long>(low_delay_warnings));
  probe::signal_stopped();
  if (g_log != nullptr) std::fclose(g_log);
  return exit_code;
}
