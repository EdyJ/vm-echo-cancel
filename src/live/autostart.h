#pragma once

#include <filesystem>
#include <string>

namespace live {

// Starting vm_aec at login: the value "vm-echo-cancel" under
// HKCU\Software\Microsoft\Windows\CurrentVersion\Run, holding the tray executable's quoted path.

// The value's data for `exe`.
std::wstring autostart_command(const std::filesystem::path& exe);
// Whether `command` starts `exe`: its path, quoted or not, ignoring case and any arguments after a
// quoted path.
bool autostart_starts(const std::wstring& command, const std::filesystem::path& exe);

// Whether the value exists and starts `exe`.
bool autostart_enabled(const std::filesystem::path& exe);
// Writes the value for `exe`, or deletes it.
bool set_autostart(const std::filesystem::path& exe, bool enabled, std::string& error);

}  // namespace live
