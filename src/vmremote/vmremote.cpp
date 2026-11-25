#include "vmremote.h"

#include <vector>

namespace vmremote {
namespace {

constexpr wchar_t kUninstallKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\VB:Voicemeeter {17359A74-1236-5467}";
constexpr wchar_t kDllName[] = L"VoicemeeterRemote64.dll";

std::optional<std::wstring> read_uninstall_string(REGSAM view) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, KEY_READ | view, &key) != ERROR_SUCCESS)
    return std::nullopt;

  std::optional<std::wstring> result;
  DWORD size = 0;  // bytes, including the terminator
  if (RegGetValueW(key, nullptr, L"UninstallString", RRF_RT_REG_SZ, nullptr, nullptr, &size) ==
      ERROR_SUCCESS) {
    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1);
    if (RegGetValueW(key, nullptr, L"UninstallString", RRF_RT_REG_SZ, nullptr, buffer.data(),
                     &size) == ERROR_SUCCESS)
      result = buffer.data();
  }
  RegCloseKey(key);
  return result;
}

template <typename Fn>
void resolve_optional(HMODULE module, const char* name, Fn& slot) {
  slot = reinterpret_cast<Fn>(GetProcAddress(module, name));
}

template <typename Fn>
void resolve(HMODULE module, const char* name, Fn& slot, std::string& missing) {
  resolve_optional(module, name, slot);
  if (slot == nullptr) {
    if (!missing.empty()) missing += ", ";
    missing += name;
  }
}

}  // namespace

std::optional<std::filesystem::path> find_install_dir() {
  std::optional<std::wstring> uninstall = read_uninstall_string(0);
  if (!uninstall) uninstall = read_uninstall_string(KEY_WOW64_32KEY);
  if (!uninstall || uninstall->empty()) return std::nullopt;

  std::wstring exe = *uninstall;
  if (exe.size() >= 2 && exe.front() == L'"' && exe.back() == L'"') exe = exe.substr(1, exe.size() - 2);
  std::filesystem::path dir = std::filesystem::path(exe).parent_path();
  if (dir.empty()) return std::nullopt;
  return dir;
}

Library::~Library() { unload(); }

bool Library::load(const std::filesystem::path& install_dir, std::string& error) {
  unload();
  dll_path_ = install_dir / kDllName;
  module_ = LoadLibraryExW(dll_path_.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (module_ == nullptr) {
    error = "LoadLibrary failed for " + dll_path_.string() + " (error " +
            std::to_string(GetLastError()) + ")";
    return false;
  }

  std::string missing;
#define VMREMOTE_RESOLVE(fn) resolve(module_, #fn, api_.fn, missing)
  VMREMOTE_RESOLVE(VBVMR_Login);
  VMREMOTE_RESOLVE(VBVMR_Logout);
  VMREMOTE_RESOLVE(VBVMR_RunVoicemeeter);
  VMREMOTE_RESOLVE(VBVMR_GetVoicemeeterType);
  VMREMOTE_RESOLVE(VBVMR_GetVoicemeeterVersion);
  VMREMOTE_RESOLVE(VBVMR_IsParametersDirty);
  VMREMOTE_RESOLVE(VBVMR_GetParameterFloat);
  VMREMOTE_RESOLVE(VBVMR_GetParameterStringA);
  VMREMOTE_RESOLVE(VBVMR_GetParameterStringW);
  VMREMOTE_RESOLVE(VBVMR_GetLevel);
  VMREMOTE_RESOLVE(VBVMR_GetMidiMessage);
  VMREMOTE_RESOLVE(VBVMR_SendMidiMessage);
  VMREMOTE_RESOLVE(VBVMR_SetParameterFloat);
  VMREMOTE_RESOLVE(VBVMR_SetParameters);
  VMREMOTE_RESOLVE(VBVMR_SetParametersW);
  VMREMOTE_RESOLVE(VBVMR_SetParameterStringA);
  VMREMOTE_RESOLVE(VBVMR_SetParameterStringW);
  VMREMOTE_RESOLVE(VBVMR_Output_GetDeviceNumber);
  VMREMOTE_RESOLVE(VBVMR_Output_GetDeviceDescA);
  VMREMOTE_RESOLVE(VBVMR_Output_GetDeviceDescW);
  VMREMOTE_RESOLVE(VBVMR_Input_GetDeviceNumber);
  VMREMOTE_RESOLVE(VBVMR_Input_GetDeviceDescA);
  VMREMOTE_RESOLVE(VBVMR_Input_GetDeviceDescW);
  VMREMOTE_RESOLVE(VBVMR_AudioCallbackRegister);
  VMREMOTE_RESOLVE(VBVMR_AudioCallbackStart);
  VMREMOTE_RESOLVE(VBVMR_AudioCallbackStop);
  VMREMOTE_RESOLVE(VBVMR_AudioCallbackUnregister);
  VMREMOTE_RESOLVE(VBVMR_MacroButton_IsDirty);
  VMREMOTE_RESOLVE(VBVMR_MacroButton_GetStatus);
  VMREMOTE_RESOLVE(VBVMR_MacroButton_SetStatus);
#undef VMREMOTE_RESOLVE
  resolve_optional(module_, "VBVMR_SetCustomButton", api_.VBVMR_SetCustomButton);

  if (!missing.empty()) {
    error = dll_path_.string() + " lacks entry points: " + missing;
    unload();
    return false;
  }
  return true;
}

void Library::unload() {
  if (module_ != nullptr) FreeLibrary(module_);
  module_ = nullptr;
  api_ = {};
}

}  // namespace vmremote
