#include "vmremote.h"

#include <vector>

namespace vmremote {
namespace {

constexpr wchar_t kUninstallKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\VB:Voicemeeter {17359A74-1236-5467}";
constexpr wchar_t kDllName[] = L"VoicemeeterRemote64.dll";

#define VMREMOTE_OPTIONAL_ENTRY_POINTS(X) \
  X(VBVMR_RunVoicemeeter)                 \
  X(VBVMR_GetLevel)                       \
  X(VBVMR_GetMidiMessage)                 \
  X(VBVMR_SendMidiMessage)                \
  X(VBVMR_Output_GetDeviceNumber)         \
  X(VBVMR_Output_GetDeviceDescA)          \
  X(VBVMR_Output_GetDeviceDescW)          \
  X(VBVMR_Input_GetDeviceNumber)          \
  X(VBVMR_Input_GetDeviceDescA)           \
  X(VBVMR_Input_GetDeviceDescW)           \
  X(VBVMR_MacroButton_IsDirty)            \
  X(VBVMR_MacroButton_GetStatus)          \
  X(VBVMR_MacroButton_SetStatus)          \
  X(VBVMR_SetCustomButton)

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
#define VMREMOTE_REQUIRE(fn) resolve(module_, #fn, api_.fn, missing)
  VMREMOTE_REQUIRE(VBVMR_Login);
  VMREMOTE_REQUIRE(VBVMR_Logout);
  VMREMOTE_REQUIRE(VBVMR_GetVoicemeeterType);
  VMREMOTE_REQUIRE(VBVMR_GetVoicemeeterVersion);
  VMREMOTE_REQUIRE(VBVMR_IsParametersDirty);
  VMREMOTE_REQUIRE(VBVMR_GetParameterFloat);
  VMREMOTE_REQUIRE(VBVMR_GetParameterStringA);
  VMREMOTE_REQUIRE(VBVMR_GetParameterStringW);
  VMREMOTE_REQUIRE(VBVMR_SetParameterFloat);
  VMREMOTE_REQUIRE(VBVMR_SetParameters);
  VMREMOTE_REQUIRE(VBVMR_SetParametersW);
  VMREMOTE_REQUIRE(VBVMR_SetParameterStringA);
  VMREMOTE_REQUIRE(VBVMR_SetParameterStringW);
  VMREMOTE_REQUIRE(VBVMR_AudioCallbackRegister);
  VMREMOTE_REQUIRE(VBVMR_AudioCallbackStart);
  VMREMOTE_REQUIRE(VBVMR_AudioCallbackStop);
  VMREMOTE_REQUIRE(VBVMR_AudioCallbackUnregister);
#undef VMREMOTE_REQUIRE

#define VMREMOTE_OPTIONAL(fn) resolve_optional(module_, #fn, api_.fn);
  VMREMOTE_OPTIONAL_ENTRY_POINTS(VMREMOTE_OPTIONAL)
#undef VMREMOTE_OPTIONAL

  if (!missing.empty()) {
    error = dll_path_.string() + " lacks entry points: " + missing;
    unload();
    return false;
  }
  return true;
}

std::vector<std::string> Library::missing_optional() const {
  std::vector<std::string> names;
#define VMREMOTE_CHECK(fn) \
  if (api_.fn == nullptr) names.push_back(#fn);
  VMREMOTE_OPTIONAL_ENTRY_POINTS(VMREMOTE_CHECK)
#undef VMREMOTE_CHECK
  return names;
}

std::optional<std::string> file_version(const std::filesystem::path& file) {
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &handle);
  if (size == 0) return std::nullopt;
  std::vector<unsigned char> data(size);
  if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data())) return std::nullopt;
  VS_FIXEDFILEINFO* info = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) ||
      length < sizeof(VS_FIXEDFILEINFO))
    return std::nullopt;
  return std::to_string(HIWORD(info->dwFileVersionMS)) + "." +
         std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
         std::to_string(HIWORD(info->dwFileVersionLS)) + "." +
         std::to_string(LOWORD(info->dwFileVersionLS));
}

void Library::unload() {
  if (module_ != nullptr) FreeLibrary(module_);
  module_ = nullptr;
  api_ = {};
}

}  // namespace vmremote
