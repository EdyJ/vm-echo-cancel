#include "session.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>

namespace probe {
namespace {

constexpr DWORD kCloseWaitMs = 4000;
constexpr DWORD kParameterWaitMs = 20;
constexpr int kParameterWaitTries = 100;

std::atomic<bool> g_stop{false};
HANDLE g_done = nullptr;

BOOL WINAPI on_console_event(DWORD type) {
  g_stop.store(true);
  if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT)
    WaitForSingleObject(g_done, kCloseWaitMs);
  return TRUE;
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

}  // namespace

bool login(const T_VBVMR_INTERFACE& api, VoicemeeterInfo& info, std::string& error) {
  const long result = api.VBVMR_Login();
  if (result != 0) {
    error = result == 1 ? "VoiceMeeter is not running"
                        : "VBVMR_Login failed (" + std::to_string(result) + ")";
    api.VBVMR_Logout();
    return false;
  }

  info.parameters_ready = false;
  for (int attempt = 0; attempt < kParameterWaitTries && !info.parameters_ready; ++attempt) {
    info.parameters_ready = api.VBVMR_IsParametersDirty() == 1;
    if (!info.parameters_ready) Sleep(kParameterWaitMs);
  }

  long version = 0;
  api.VBVMR_GetVoicemeeterType(&info.type);
  api.VBVMR_GetVoicemeeterVersion(&version);
  info.type_name = type_name(info.type);
  info.version = format_version(version);

  info.patch_insert.clear();
  for (int c = 0; c < kCaptureChannels; ++c) {
    char name[32];
    std::snprintf(name, sizeof(name), "Patch.insert[%d]", c);
    float value = 0.0f;
    const long read = api.VBVMR_GetParameterFloat(name, &value);
    info.patch_insert += (c == 0 ? "" : ", ") +
                         (read == 0 ? std::string(value != 0.0f ? "on" : "off") : "unknown");
  }
  return true;
}

void install_console_handler() {
  g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetConsoleCtrlHandler(on_console_event, TRUE);
}

bool stop_requested() { return g_stop.load(); }

void signal_stopped() {
  if (g_done != nullptr) SetEvent(g_done);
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

std::string local_timestamp() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char text[32];
  std::snprintf(text, sizeof(text), "%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond);
  return text;
}

bool valid_label(const std::string& label) {
  return !label.empty() && std::all_of(label.begin(), label.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
  });
}

bool parse_channels(const char* text, Probe::Channels& channels) {
  int left = 0, right = 0;
  char tail = 0;
  if (sscanf_s(text, "%d,%d%c", &left, &right, &tail, 1u) != 2 || left < 0 || right < 0) return false;
  channels = {left, right};
  return true;
}

}  // namespace probe
