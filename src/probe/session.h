#pragma once

#include "probe.h"
#include "vmremote.h"

#include <cstdint>
#include <optional>
#include <string>

namespace probe {

struct VoicemeeterInfo {
  long type = 0;  // VBVMR_GetVoicemeeterType
  std::string type_name;
  std::string version;
  std::string patch_insert;  // strip 1 L, R
  // False if VoiceMeeter never flagged its parameters as updated after login: readings may be
  // stale defaults.
  bool parameters_ready = false;
};

// VBVMR_Login, then read_info(). On failure, VoiceMeeter not running included, logs out and sets
// `error`.
bool login(const T_VBVMR_INTERFACE& api, VoicemeeterInfo& info, std::string& error);

// Logged in with VoiceMeeter running: waits up to 2 s for the first VBVMR_IsParametersDirty() == 1
// (parameters read before it return defaults) and reads the type, version and strip 1's Patch
// Insert.
void read_info(const T_VBVMR_INTERFACE& api, VoicemeeterInfo& info);

// A string parameter such as "Strip[0].device.name", in UTF-8 without surrounding blanks; nullopt
// if VoiceMeeter does not return it.
std::optional<std::string> parameter_string(const T_VBVMR_INTERFACE& api, const std::string& name);

// Ctrl+C, Ctrl+Break and closing the console set stop_requested(). On console close, logoff or
// shutdown Windows ends the process when the handler returns, so the handler waits up to 4 s for
// signal_stopped() first.
void install_console_handler();
bool stop_requested();
void signal_stopped();

const char* command_name(int32_t command);  // VBVMR_CBCOMMAND_*
std::string local_timestamp();               // yyyymmdd-hhmmss
bool valid_label(const std::string& label);  // letters, digits, '-' and '_'
// "L,R" channel indices.
bool parse_channels(const char* text, Probe::Channels& channels);

}  // namespace probe
