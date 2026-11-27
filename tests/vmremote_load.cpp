// Resolves VoicemeeterRemote64.dll and its entry points without logging in.
// Exit codes: 0 pass, 1 fail, 77 skip (VoiceMeeter not installed).

#include "vmremote.h"

#include <cstdio>

int main() {
  const auto dir = vmremote::find_install_dir();
  if (!dir) {
    std::printf("SKIP: VoiceMeeter uninstall registry key not found\n");
    return 77;
  }

  vmremote::Library library;
  std::string error;
  if (!library.load(*dir, error)) {
    std::printf("FAIL: %s\n", error.c_str());
    return 1;
  }

  const auto version = vmremote::file_version(library.dll_path());
  std::string absent;
  for (const auto& name : library.missing_optional()) absent += " " + name;
  std::printf("PASS: %s (file version %s), all required VBVMR_* entry points resolved\n",
              library.dll_path().string().c_str(), version ? version->c_str() : "unknown");
  std::printf("Optional entry points absent:%s\n", absent.empty() ? " none" : absent.c_str());
  return 0;
}
