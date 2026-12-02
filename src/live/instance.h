#pragma once

#include <windows.h>

namespace live {

// One vm_aec per session, tray or console: each holds this mutex while it runs. False when another
// instance holds it.
inline bool claim_instance() {
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\vm-echo-cancel");
  if (mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(mutex);
    return false;
  }
  return true;  // held until the process exits
}

}  // namespace live
