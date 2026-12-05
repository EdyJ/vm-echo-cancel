// vm_aec_console: live echo cancellation in VoiceMeeter's callback, from the console, for
// diagnostics and recordings; vm_aec is the same from the notification area. Runs live::Runtime
// with vm_aec.ini and the command-line overrides, passes keys to it and prints its console lines,
// with the status line kept at the bottom of the console and updated once a second.

#include "config.h"
#include "instance.h"
#include "runtime.h"
#include "session.h"

#include <conio.h>
#include <share.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr DWORD kLoopMs = 50;

const char* const kUsage =
    "usage: vm_aec_console [--config FILE] [--state FILE] [--stream-delay auto|N] [--strip N]\n"
    "                      [--reference BUS] [--no-calibrate] [--bypass] [--record LABEL]\n"
    "                      [--out DIR] [--seconds N] [--console-log FILE]\n"
    "                      [--strip-channels L,R] [--ref-channels L,R]\n"
    "                      [--priority normal|above|high]\n"
    "  --config FILE         settings (default %APPDATA%\\vm-echo-cancel\\vm_aec.ini, written with\n"
    "                        the defaults when missing); the options below override them\n"
    "  --state FILE          learned stream delays (default\n"
    "                        %LOCALAPPDATA%\\vm-echo-cancel\\state.ini)\n"
    "  --stream-delay V      auto, or a fixed echo delay in ms reported to AEC3\n"
    "  --strip N             hardware input strip processed, 1-3\n"
    "  --reference BUS       reference bus: A1, A2, A3, B1 or B2\n"
    "  --no-calibrate        do not measure the echo delay; needs a fixed stream delay\n"
    "  --bypass              start in bypass\n"
    "  --record LABEL        record DIR/<yyyymmdd-hhmmss>_LABEL_{mic,ref,out}.wav + .json\n"
    "  --out DIR             recording folder (default: captures\\m3)\n"
    "  --seconds N           stop after N seconds (default: run until q or Ctrl+C)\n"
    "  --console-log FILE    also write the console output, except the status line, to FILE\n"
    "                        (default with --record: DIR/<yyyymmdd-hhmmss>_LABEL.log); events\n"
    "                        also go to the event log\n"
    "  --strip-channels L,R  input insert channels processed, instead of the strip's\n"
    "  --ref-channels L,R    output insert channels used as the reference, instead of the bus's\n"
    "  --priority CLASS      process priority class (default normal)\n";

const char* const kKeys =
    "keys: b bypass on/off, n noise suppression on/off, a adopt the suggested echo delay (fixed\n"
    "      delay), r reset AEC3, m marker, w re-arm the watchdog, s save the replay buffer, q quit\n";

struct Options {
  std::filesystem::path config_file;
  std::filesystem::path state_file;
  // Command-line settings as (option, INI text), applied after the file.
  std::vector<std::pair<std::string, std::string>> config_lines;
  bool calibrate = true;
  bool bypass = false;
  std::string label;
  std::filesystem::path out_dir = std::filesystem::path("captures") / "m3";
  double seconds = 0.0;
  std::filesystem::path console_log;
  std::optional<probe::Probe::Channels> strip_channels;
  std::optional<probe::Probe::Channels> ref_channels;
  std::string priority = "normal";
};

bool parse_options(int argc, char** argv, Options& options) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--config" && has_value) {
      options.config_file = argv[++i];
    } else if (arg == "--state" && has_value) {
      options.state_file = argv[++i];
    } else if (arg == "--stream-delay" && has_value) {
      options.config_lines.emplace_back(arg, std::string("[aec]\nstream_delay = ") + argv[++i]);
    } else if (arg == "--strip" && has_value) {
      options.config_lines.emplace_back(arg, std::string("[routing]\nstrip = ") + argv[++i]);
    } else if (arg == "--reference" && has_value) {
      options.config_lines.emplace_back(arg, std::string("[routing]\nreference = ") + argv[++i]);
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
    } else if (arg == "--console-log" && has_value) {
      options.console_log = argv[++i];
    } else if ((arg == "--strip-channels" || arg == "--ref-channels") && has_value) {
      probe::Probe::Channels channels{};
      if (!probe::parse_channels(argv[++i], channels)) {
        std::fprintf(stderr, "%s: expected two channel indices, e.g. 0,1\n", arg.c_str());
        return false;
      }
      (arg == "--strip-channels" ? options.strip_channels : options.ref_channels) = channels;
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

FILE* g_console_log = nullptr;
std::string g_status;  // the status line at the bottom of the console; empty when none is shown

// One less than the console's buffer width, so the status line never wraps.
size_t status_columns() {
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info) || info.dwSize.X < 2)
    return 79;
  return static_cast<size_t>(info.dwSize.X - 1);
}

// Overwrites the cursor's row with text, cut or padded to the status width.
void overwrite_row(const std::string& text) {
  std::string row = text.substr(0, status_columns());
  row.resize(status_columns(), ' ');
  std::fputs(("\r" + row).c_str(), stdout);
}

void show_status(const std::string& line) {
  g_status = line;
  overwrite_row(g_status);
  std::fflush(stdout);
}

void clear_status() {
  if (g_status.empty()) return;
  g_status.clear();
  overwrite_row("");
  std::fputs("\r", stdout);
  std::fflush(stdout);
}

void print(const std::string& line) {
  if (!g_status.empty()) {
    overwrite_row("");
    std::fputs("\r", stdout);
  }
  std::fputs(line.c_str(), stdout);
  if (!g_status.empty()) overwrite_row(g_status);
  std::fflush(stdout);
  if (g_console_log != nullptr) {
    std::fputs(line.c_str(), g_console_log);
    std::fflush(g_console_log);
  }
}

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
  if (!live::claim_instance()) {
    std::fprintf(stderr, "vm_aec is already running, in the tray or a console; quit it first\n");
    return 1;
  }

  std::string error;
  live::RuntimeOptions run;
  run.config_file = options.config_file;
  run.state_file = options.state_file;
  if (!live::load_settings(run, error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }
  for (const auto& [option, text] : options.config_lines) {
    if (!live::parse_config(text, run.settings, error)) {
      std::fprintf(stderr, "%s: %s\n", option.c_str(), error.substr(error.find(':') + 2).c_str());
      return 2;
    }
  }
  if (!run.settings.stream_delay_ms && !options.calibrate) {
    std::fprintf(stderr, "--no-calibrate needs a fixed stream delay\n");
    return 2;
  }
  live::apply_settings(run);
  if (options.strip_channels) run.strip = *options.strip_channels;
  if (options.ref_channels) run.ref = *options.ref_channels;
  run.calibrate = options.calibrate;
  run.bypass = options.bypass;
  DWORD console_mode = 0;
  if (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &console_mode)) run.status = show_status;

  run.record = !options.label.empty();
  if (run.record) {
    run.record_dir = options.out_dir;
    run.record_base_name = probe::local_timestamp() + "_" + options.label;
    std::error_code ec;
    std::filesystem::create_directories(options.out_dir, ec);
    if (ec) {
      std::fprintf(stderr, "cannot create %s: %s\n", options.out_dir.u8string().c_str(),
                   ec.message().c_str());
      return 1;
    }
    if (options.console_log.empty())
      options.console_log = options.out_dir / (run.record_base_name + ".log");
  }
  if (!options.console_log.empty()) {
    g_console_log = _wfsopen(options.console_log.c_str(), L"a", _SH_DENYWR);
    if (g_console_log == nullptr) {
      std::fprintf(stderr, "cannot open %s\n", options.console_log.u8string().c_str());
      return 1;
    }
  }

  if (options.priority != "normal") {
    const DWORD wanted = options.priority == "high" ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
    if (!SetPriorityClass(GetCurrentProcess(), wanted))
      print("SetPriorityClass failed (" + std::to_string(GetLastError()) + ")\n");
  }
  print(std::string("process priority class: ") +
        priority_name(GetPriorityClass(GetCurrentProcess())) + "\n");

  live::Runtime runtime(std::move(run), print);
  if (!runtime.start(error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    if (g_console_log != nullptr) std::fclose(g_console_log);
    return 1;
  }
  probe::install_console_handler();
  print(kKeys);

  int exit_code = 0;
  while (!probe::stop_requested()) {
    bool quit = false;
    while (_kbhit()) {
      const int key = std::tolower(_getch());
      if (key == 'b') runtime.toggle_bypass();
      else if (key == 'n') runtime.toggle_ns();
      else if (key == 'a') runtime.adopt_suggestion();
      else if (key == 'r') runtime.reset_aec();
      else if (key == 'm') runtime.add_marker();
      else if (key == 'w') runtime.rearm_watchdog();
      else if (key == 's') runtime.save_replay();
      else if (key == 'q') quit = true;
      else if (key == 'h' || key == '?') print(kKeys);
    }
    if (quit) break;
    runtime.poll();
    if (options.seconds > 0.0 && runtime.seconds() >= options.seconds) break;
    if (runtime.recording_failed()) {
      exit_code = 1;
      break;
    }
    Sleep(kLoopMs);
  }
  clear_status();
  runtime.stop();
  if (runtime.recording_failed()) exit_code = 1;
  probe::signal_stopped();
  if (g_console_log != nullptr) std::fclose(g_console_log);
  return exit_code;
}
