#include "autostart.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vector>

namespace live {
namespace {

const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t kValueName[] = L"vm-echo-cancel";

bool same_path(const std::wstring& a, const std::wstring& b) {
  return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                              static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::string system_message(LSTATUS status) {
  char text[256] = "";
  FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                 static_cast<DWORD>(status), 0, text, sizeof text, nullptr);
  std::string message = text;
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r'))
    message.pop_back();
  return message + " (" + std::to_string(status) + ")";
}

}  // namespace

std::wstring autostart_command(const std::filesystem::path& exe) {
  return L"\"" + exe.wstring() + L"\"";
}

bool autostart_starts(const std::wstring& command, const std::filesystem::path& exe) {
  const size_t start = command.find_first_not_of(L" \t");
  if (start == std::wstring::npos) return false;
  std::wstring path;
  if (command[start] == L'"') {
    const size_t end = command.find(L'"', start + 1);
    if (end == std::wstring::npos) return false;
    path = command.substr(start + 1, end - start - 1);
  } else {
    path = command.substr(start, command.find_last_not_of(L" \t") + 1 - start);
  }
  return same_path(path, exe.wstring());
}

bool autostart_enabled(const std::filesystem::path& exe) {
  DWORD bytes = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr, nullptr,
                   &bytes) != ERROR_SUCCESS)
    return false;
  std::vector<wchar_t> data(bytes / sizeof(wchar_t) + 1, L'\0');
  bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
  if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr, data.data(),
                   &bytes) != ERROR_SUCCESS)
    return false;
  return autostart_starts(data.data(), exe);
}

bool set_autostart(const std::filesystem::path& exe, bool enabled, std::string& error) {
  LSTATUS status;
  if (enabled) {
    const std::wstring command = autostart_command(exe);
    status = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName, REG_SZ, command.c_str(),
                             static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  } else {
    status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName);
    if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
  }
  if (status != ERROR_SUCCESS) {
    error = std::string(enabled ? "cannot add" : "cannot remove") +
            " the autostart entry: " + system_message(status);
    return false;
  }
  return true;
}

}  // namespace live
