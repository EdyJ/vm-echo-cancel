#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <VoicemeeterRemote.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vmremote {

// VoiceMeeter install folder, read from its uninstall registry key (native view first, then the
// 32-bit view), as the SDK examples do.
std::optional<std::filesystem::path> find_install_dir();

// "a.b.c.d" from the file's VS_FIXEDFILEINFO, or nullopt if it has no version resource.
std::optional<std::string> file_version(const std::filesystem::path& file);

// Owns VoicemeeterRemote64.dll and the resolved VBVMR_* entry points. Loading does not call
// VBVMR_Login.
class Library {
 public:
  Library() = default;
  ~Library();
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;

  // Loads the DLL from `install_dir` and resolves the entry points in T_VBVMR_INTERFACE.
  // Required: login/logout, type/version, parameters and the four audio callback functions.
  // Everything else (levels, MIDI, devices, macro buttons) is optional and stays null when absent.
  // On failure returns false, leaves the library unloaded and sets `error`.
  bool load(const std::filesystem::path& install_dir, std::string& error);
  void unload();

  // Names of the optional entry points the loaded DLL lacks.
  std::vector<std::string> missing_optional() const;

  bool loaded() const { return module_ != nullptr; }
  const std::filesystem::path& dll_path() const { return dll_path_; }
  const T_VBVMR_INTERFACE& api() const { return api_; }

 private:
  HMODULE module_ = nullptr;
  std::filesystem::path dll_path_;
  T_VBVMR_INTERFACE api_{};
};

}  // namespace vmremote
