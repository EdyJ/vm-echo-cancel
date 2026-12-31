#pragma once

#include <windows.h>

namespace live {

inline HANDLE instance_mutex = nullptr;

// Lets another vm_aec start while this process still runs.
inline void release_instance() {
  if (instance_mutex != nullptr) CloseHandle(instance_mutex);
  instance_mutex = nullptr;
}

// One vm_aec per session, tray or console: each holds this mutex until release_instance() or the
// process exits. False when another instance holds it.
inline bool claim_instance() {
  instance_mutex = CreateMutexW(nullptr, FALSE, L"Local\\vm-echo-cancel");
  if (instance_mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
    release_instance();
    return false;
  }
  return true;
}

}  // namespace live
