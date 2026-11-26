// vm_probe: registers a VoiceMeeter input + output insert callback that passes all audio through,
// logs the callback's runtime behaviour and optionally records strip 1 (mic) and A1 (reference)
// as aligned WAV pairs.

#include "capture_writer.h"
#include "probe.h"
#include "vmremote.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

namespace {

constexpr DWORD kLoopMs = 50;
constexpr double kSummarySeconds = 1.0;
constexpr double kSilentWarningSeconds = 2.0;
constexpr double kInsertTestPhaseSeconds = 3.0;
constexpr DWORD kCloseWaitMs = 4000;
constexpr DWORD kParameterWaitMs = 20;
constexpr int kParameterWaitTries = 100;

const char* const kUsage =
    "usage: vm_probe [--record LABEL] [--seconds N] [--out DIR] [--insert-test]\n"
    "                [--in-channels L,R] [--out-channels L,R]\n"
    "  --record LABEL      record strip 1 and A1 to DIR/<yyyymmdd-hhmmss>_LABEL_{mic,ref}.wav + .json\n"
    "  --seconds N         stop after N seconds (default: run until Ctrl+C)\n"
    "  --out DIR           capture folder (default: captures)\n"
    "  --insert-test       silence strip 1 in the input insert for 3 s out of every 6 s\n"
    "  --in-channels L,R   input insert channels recorded as mic (default 0,1: strip 1)\n"
    "  --out-channels L,R  output insert channels recorded as ref (default 0,1: A1 L/R)\n";

struct Options {
  std::string label;
  double seconds = 0.0;
  std::filesystem::path out_dir = "captures";
  bool insert_test = false;
  probe::Probe::Channels in_channels{0, 1};
  probe::Probe::Channels out_channels{0, 1};
};

bool parse_channels(const char* text, probe::Probe::Channels& channels) {
  int left = 0, right = 0;
  char tail = 0;
  if (sscanf_s(text, "%d,%d%c", &left, &right, &tail, 1u) != 2 || left < 0 || right < 0) return false;
  channels = {left, right};
  return true;
}

bool parse_options(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--record" && has_value) {
      options.label = argv[++i];
      const bool valid = !options.label.empty() &&
                         std::all_of(options.label.begin(), options.label.end(), [](char c) {
                           return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
                         });
      if (!valid) {
        std::fprintf(stderr, "--record: use letters, digits, '-' and '_' only\n");
        return false;
      }
    } else if (arg == "--seconds" && has_value) {
      options.seconds = std::atof(argv[++i]);
      if (options.seconds <= 0.0) {
        std::fprintf(stderr, "--seconds: expected a positive number\n");
        return false;
      }
    } else if (arg == "--out" && has_value) {
      options.out_dir = argv[++i];
    } else if (arg == "--insert-test") {
      options.insert_test = true;
    } else if ((arg == "--in-channels" || arg == "--out-channels") && has_value) {
      if (!parse_channels(argv[++i],
                          arg == "--in-channels" ? options.in_channels : options.out_channels)) {
        std::fprintf(stderr, "%s: expected two channel indices, e.g. 0,1\n", arg.c_str());
        return false;
      }
    } else {
      std::fprintf(stderr, "%s", kUsage);
      return false;
    }
  }
  return true;
}

std::atomic<bool> g_stop{false};
HANDLE g_done = nullptr;

// Ctrl+C and Ctrl+Break return at once; on console close, logoff or shutdown Windows ends the
// process when this returns, so wait for main() to unregister first.
BOOL WINAPI on_console_event(DWORD type) {
  g_stop.store(true);
  if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT)
    WaitForSingleObject(g_done, kCloseWaitMs);
  return TRUE;
}

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

const char* command_name(int32_t command) {
  switch (command) {
    case VBVMR_CBCOMMAND_STARTING: return "STARTING";
    case VBVMR_CBCOMMAND_ENDING: return "ENDING";
    case VBVMR_CBCOMMAND_CHANGE: return "CHANGE";
    case VBVMR_CBCOMMAND_BUFFER_IN: return "BUFFER_IN";
    case VBVMR_CBCOMMAND_BUFFER_OUT: return "BUFFER_OUT";
    case VBVMR_CBCOMMAND_BUFFER_MAIN: return "BUFFER_MAIN";
    default: return "unknown";
  }
}

std::string type_name(long type) {
  switch (type) {
    case 1: return "Voicemeeter";
    case 2: return "Voicemeeter Banana";
    case 3: return "Voicemeeter Potato";
    default: return "type " + std::to_string(type);
  }
}

std::string format_version(long v) {
  return std::to_string((v >> 24) & 0xFF) + "." + std::to_string((v >> 16) & 0xFF) + "." +
         std::to_string((v >> 8) & 0xFF) + "." + std::to_string(v & 0xFF);
}

std::string local_timestamp() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char text[32];
  std::snprintf(text, sizeof(text), "%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond);
  return text;
}

double to_db(float level) { return level > 0.0f ? 20.0 * std::log10(level) : -200.0; }

void log(const char* format, ...) {
  va_list args;
  va_start(args, format);
  std::vprintf(format, args);
  va_end(args);
  std::fflush(stdout);
}

// Callback statistics over one summary window, built from the event ring on the main thread.
class Stats {
 public:
  explicit Stats(int64_t qpc_frequency) : frequency_(static_cast<double>(qpc_frequency)) {}

  void add(const probe::Event& e, double t) {
    if (e.command == VBVMR_CBCOMMAND_STARTING) {
      for (auto& s : stream_) s.last_qpc = 0;
      cycle_valid_ = false;
    }
    if (e.thread_id != thread_id_) {
      log("[%8.3f] callback thread %lu (%s)\n", t, e.thread_id, command_name(e.command));
      thread_id_ = e.thread_id;
    }
    if (e.command != VBVMR_CBCOMMAND_BUFFER_IN && e.command != VBVMR_CBCOMMAND_BUFFER_OUT) return;

    const int k = e.command == VBVMR_CBCOMMAND_BUFFER_IN ? 0 : 1;
    StreamWindow& s = stream_[k];
    if (e.inputs != s.inputs || e.outputs != s.outputs || e.same_buffers != s.same_buffers) {
      log("[%8.3f] %s: %d inputs, %d outputs, %d channels with read == write buffer\n", t,
          k == 0 ? "IN" : "OUT", e.inputs, e.outputs, e.same_buffers);
      s.inputs = e.inputs;
      s.outputs = e.outputs;
      s.same_buffers = e.same_buffers;
    }
    ++s.calls;
    s.min_frames = std::min(s.min_frames, e.frames);
    s.max_frames = std::max(s.max_frames, e.frames);
    s.sample_rate = e.sample_rate;
    ++s.nnn[e.nnn];
    if (s.last_qpc != 0) {
      const double ms = (e.qpc - s.last_qpc) * 1000.0 / frequency_;
      s.min_ms = std::min(s.min_ms, ms);
      s.max_ms = std::max(s.max_ms, ms);
      s.sum_ms += ms;
      ++s.intervals;
    }
    s.last_qpc = e.qpc;
    last_buffer_qpc_ = e.qpc;

    if (!cycle_valid_ || e.segment != cycle_segment_ || e.cycle != cycle_) {
      end_cycle();
      cycle_valid_ = true;
      cycle_segment_ = e.segment;
      cycle_ = e.cycle;
    }
    cycle_seen_[k] = true;
    if (k == 0) {
      cycle_in_qpc_ = e.qpc;
    } else if (cycle_seen_[0]) {
      const double us = (e.qpc - cycle_in_qpc_) * 1e6 / frequency_;
      gap_sum_us_ += us;
      gap_max_us_ = std::max(gap_max_us_, us);
      ++gaps_;
    }
  }

  void print(double t, const probe::Probe& p, const probe::CaptureWriter* writer) {
    std::string line;
    char part[256];
    for (int k = 0; k < 2; ++k) {
      const StreamWindow& s = stream_[k];
      if (s.calls == 0) {
        std::snprintf(part, sizeof(part), "%s none | ", k == 0 ? "IN" : "OUT");
      } else {
        std::string nnn;
        for (const auto& [value, count] : s.nnn)
          nnn += (nnn.empty() ? "" : ",") + std::to_string(value) + ":" + std::to_string(count);
        const double mean = s.intervals ? s.sum_ms / s.intervals : 0.0;
        std::snprintf(part, sizeof(part),
                      "%s %llu calls, %d-%d smp, %d Hz, nnn{%s}, every %.2f/%.2f/%.2f ms | ",
                      k == 0 ? "IN" : "OUT", static_cast<unsigned long long>(s.calls), s.min_frames,
                      s.max_frames, s.sample_rate, nnn.c_str(), s.intervals ? s.min_ms : 0.0, mean,
                      s.intervals ? s.max_ms : 0.0);
      }
      line += part;
    }
    std::snprintf(part, sizeof(part),
                  "cycles IN+OUT %llu IN-only %llu OUT-only %llu, OUT after IN %.0f/%.0f us | "
                  "drops ev %llu audio %llu oversize %llu",
                  static_cast<unsigned long long>(complete_),
                  static_cast<unsigned long long>(in_only_),
                  static_cast<unsigned long long>(out_only_), gaps_ ? gap_sum_us_ / gaps_ : 0.0,
                  gap_max_us_, static_cast<unsigned long long>(p.event_drops.load()),
                  static_cast<unsigned long long>(p.audio_drops.load()),
                  static_cast<unsigned long long>(p.oversize_blocks.load()));
    line += part;
    if (writer != nullptr) {
      std::snprintf(part, sizeof(part), " | rec %.1f s", writer->seconds_recorded());
      line += part;
    }
    log("[%8.3f] %s\n", t, line.c_str());

    for (auto& s : stream_) {
      const int64_t last = s.last_qpc;
      const int inputs = s.inputs, outputs = s.outputs, same = s.same_buffers;
      s = StreamWindow{};
      s.last_qpc = last;
      s.inputs = inputs;
      s.outputs = outputs;
      s.same_buffers = same;
    }
    complete_ = in_only_ = out_only_ = gaps_ = 0;
    gap_sum_us_ = gap_max_us_ = 0.0;
  }

  int64_t last_buffer_qpc() const { return last_buffer_qpc_; }

 private:
  struct StreamWindow {
    uint64_t calls = 0;
    int32_t min_frames = INT32_MAX;
    int32_t max_frames = 0;
    int32_t sample_rate = 0;
    std::map<int32_t, uint64_t> nnn;
    double min_ms = 1e300, max_ms = 0.0, sum_ms = 0.0;
    uint64_t intervals = 0;
    int64_t last_qpc = 0;
    int inputs = -1, outputs = -1, same_buffers = -1;
  };

  double frequency_;
  StreamWindow stream_[2];
  DWORD thread_id_ = 0;
  int64_t last_buffer_qpc_ = 0;

  // A cycle is counted in the window where its next cycle starts.
  void end_cycle() {
    if (cycle_seen_[0] && cycle_seen_[1])
      ++complete_;
    else if (cycle_seen_[0])
      ++in_only_;
    else if (cycle_seen_[1])
      ++out_only_;
    cycle_seen_[0] = cycle_seen_[1] = false;
  }

  bool cycle_valid_ = false;
  uint32_t cycle_segment_ = 0;
  uint64_t cycle_ = 0;
  bool cycle_seen_[2] = {false, false};
  int64_t cycle_in_qpc_ = 0;
  uint64_t complete_ = 0, in_only_ = 0, out_only_ = 0, gaps_ = 0;
  double gap_sum_us_ = 0.0, gap_max_us_ = 0.0;
};

// Peak VBVMR_GetLevel readings over one summary window for the insert test: strip 1 pre-fader,
// post-fader and post-mute, plus bus B2 output on Banana.
class LevelMeter {
 public:
  LevelMeter(const T_VBVMR_INTERFACE& api, long type) : api_(api), banana_(type == 2) {}

  void sample() {
    for (int k = 0; k < kReadings; ++k) {
      if (k == 3 && !banana_) continue;
      for (int c = 0; c < 2; ++c) {
        float value = 0.0f;
        if (api_.VBVMR_GetLevel(kReading[k].type, kReading[k].channel + c, &value) == 0)
          peak_[k] = std::max(peak_[k], value);
      }
    }
  }

  void print(double t, bool silenced) {
    char text[256];
    int n = std::snprintf(text, sizeof(text), "[%8.3f] insert test, strip 1 %s: peak dBFS", t,
                          silenced ? "SILENCED" : "passed  ");
    for (int k = 0; k < kReadings; ++k) {
      if (k == 3 && !banana_) continue;
      n += std::snprintf(text + n, sizeof(text) - n, " %s %.1f", kReading[k].name, to_db(peak_[k]));
      peak_[k] = 0.0f;
    }
    log("%s\n", text);
  }

 private:
  struct Reading {
    long type;
    long channel;
    const char* name;
  };
  static constexpr int kReadings = 4;
  static constexpr Reading kReading[kReadings] = {
      {0, 0, "pre-fader"}, {1, 0, "post-fader"}, {2, 0, "post-mute"}, {3, 32, "B2-out"}};

  const T_VBVMR_INTERFACE& api_;
  bool banana_;
  float peak_[kReadings] = {};
};

}  // namespace

int main(int argc, char** argv) {
  Options options;
  if (!parse_options(argc, argv, options)) return 2;
  const bool record = !options.label.empty();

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
  log("remote DLL: %s, file version %s\n", library.dll_path().string().c_str(),
      dll_version.c_str());
  for (const auto& name : library.missing_optional()) log("remote DLL lacks optional %s\n", name.c_str());
  if (options.insert_test && api.VBVMR_GetLevel == nullptr)
    log("insert test: VBVMR_GetLevel missing, watch strip 1's meter instead of level logging\n");

  // Allocated before login so the callback never touches fresh pages.
  probe::Probe probe(record, options.in_channels, options.out_channels);

  const long login = api.VBVMR_Login();
  if (login != 0) {
    std::fprintf(stderr, login == 1 ? "VoiceMeeter is not running\n" : "VBVMR_Login failed (%ld)\n",
                 login);
    api.VBVMR_Logout();
    return 1;
  }

  // Parameters read before the first IsParametersDirty() == 1 after login return defaults.
  bool parameters_ready = false;
  for (int attempt = 0; attempt < kParameterWaitTries && !parameters_ready; ++attempt) {
    parameters_ready = api.VBVMR_IsParametersDirty() == 1;
    if (!parameters_ready) Sleep(kParameterWaitMs);
  }
  if (!parameters_ready) log("VoiceMeeter parameters not updated after login; readings may be stale\n");

  long type = 0, version = 0;
  api.VBVMR_GetVoicemeeterType(&type);
  api.VBVMR_GetVoicemeeterVersion(&version);
  const std::string vm_type = type_name(type);
  const std::string vm_version = format_version(version);
  log("VoiceMeeter: %s %s\n", vm_type.c_str(), vm_version.c_str());

  std::string patch_insert;
  for (int c = 0; c < probe::kCaptureChannels; ++c) {
    char name[32];
    std::snprintf(name, sizeof(name), "Patch.insert[%d]", c);
    float value = 0.0f;
    const long result = api.VBVMR_GetParameterFloat(name, &value);
    patch_insert += (c == 0 ? "" : ", ") +
                    (result == 0 ? std::string(value != 0.0f ? "on" : "off") : "unknown");
  }
  log("Patch Insert strip 1 L, R: %s\n", patch_insert.c_str());

  std::unique_ptr<probe::CaptureWriter> writer;
  if (record) {
    std::error_code ec;
    std::filesystem::create_directories(options.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", options.out_dir.string().c_str(),
                   ec.message().c_str());
      api.VBVMR_Logout();
      return 1;
    }
    probe::CaptureInfo info;
    info.out_dir = options.out_dir;
    info.base_name = local_timestamp() + "_" + options.label;
    info.voicemeeter_type = vm_type;
    info.voicemeeter_version = vm_version;
    info.remote_dll = library.dll_path().string();
    info.remote_dll_version = dll_version;
    info.insert_test = options.insert_test;
    info.in_channels = options.in_channels;
    info.out_channels = options.out_channels;
    info.patch_insert = patch_insert;
    writer = std::make_unique<probe::CaptureWriter>(probe, std::move(info));
    writer->start();
  }

  g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetConsoleCtrlHandler(on_console_event, TRUE);

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  const int64_t t0 = qpc_now();
  auto seconds_since = [&](int64_t qpc) { return (qpc - t0) / static_cast<double>(frequency.QuadPart); };

  char client_name[64] = "vm-echo-cancel probe";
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
    log("[%8.3f] registered IN | OUT\n", seconds_since(qpc_now()));
    const long started = api.VBVMR_AudioCallbackStart();
    log("[%8.3f] VBVMR_AudioCallbackStart -> %ld\n", seconds_since(qpc_now()), started);
    if (started != 0) exit_code = 1;
  }

  Stats stats(frequency.QuadPart);
  std::unique_ptr<LevelMeter> meter;
  if (options.insert_test && api.VBVMR_GetLevel != nullptr) meter = std::make_unique<LevelMeter>(api, type);
  double next_summary = kSummarySeconds;
  bool silent_reported = false;

  auto drain_events = [&]() {
    bool change = false;
    while (const probe::Event* e = probe.events().front()) {
      const double t = seconds_since(e->qpc);
      stats.add(*e, t);
      if (e->command == VBVMR_CBCOMMAND_STARTING)
        log("[%8.3f] STARTING segment %u: %d Hz, %d samples per frame, nnn %d\n", t, e->segment,
            e->sample_rate, e->frames, e->nnn);
      else if (e->command != VBVMR_CBCOMMAND_BUFFER_IN && e->command != VBVMR_CBCOMMAND_BUFFER_OUT)
        log("[%8.3f] %s (%d) segment %u, nnn %d\n", t, command_name(e->command), e->command,
            e->segment, e->nnn);
      if (e->command == VBVMR_CBCOMMAND_CHANGE) change = true;
      probe.events().pop();
    }
    return change;
  };

  while (exit_code == 0 && !g_stop.load()) {
    if (drain_events()) {
      const long stopped = api.VBVMR_AudioCallbackStop();
      const long started = api.VBVMR_AudioCallbackStart();
      log("[%8.3f] restart after CHANGE: stop -> %ld, start -> %ld\n", seconds_since(qpc_now()),
          stopped, started);
    }
    api.VBVMR_IsParametersDirty();

    const double now = seconds_since(qpc_now());
    const bool silenced =
        options.insert_test && static_cast<int>(now / kInsertTestPhaseSeconds) % 2 == 1;
    if (options.insert_test && silenced != probe.silence_strip1.load()) {
      probe.silence_strip1.store(silenced);
      log("[%8.3f] insert test: strip 1 %s\n", now, silenced ? "silenced" : "passed through");
    }
    if (meter) meter->sample();

    if (now >= next_summary) {
      next_summary += kSummarySeconds;
      stats.print(now, probe, writer.get());
      if (meter) meter->print(now, silenced);
    }

    const double since_buffer =
        stats.last_buffer_qpc() ? now - seconds_since(stats.last_buffer_qpc()) : now;
    if (since_buffer >= kSilentWarningSeconds && !silent_reported) {
      log("[%8.3f] no buffer callbacks for %.1f s\n", now, since_buffer);
      silent_reported = true;
    } else if (since_buffer < kSilentWarningSeconds) {
      silent_reported = false;
    }

    if (options.seconds > 0.0 && now >= options.seconds) break;
    if (writer && writer->failed()) {
      exit_code = 1;
      break;
    }
    Sleep(kLoopMs);
  }

  probe.silence_strip1.store(false);
  if (registered == 0) {
    const long unregistered = api.VBVMR_AudioCallbackUnregister();
    log("[%8.3f] VBVMR_AudioCallbackUnregister -> %ld\n", seconds_since(qpc_now()), unregistered);
    drain_events();
    stats.print(seconds_since(qpc_now()), probe, writer.get());
  }
  if (writer) {
    writer->stop();
    if (writer->failed()) exit_code = 1;
  }
  api.VBVMR_Logout();
  log("logged out\n");
  SetEvent(g_done);
  return exit_code;
}
