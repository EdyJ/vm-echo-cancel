// vm_aec: live echo cancellation in VoiceMeeter's callback, from the notification area. Runs
// live::Runtime with vm_aec.ini on the main thread's message loop: the icon and its tooltip show
// the state, the menu drives it, and a notification says when echo cancellation is off. A second
// launch opens the running one's menu. vm_aec_console is the same from the console.

#include "autostart.h"
#include "instance.h"
#include "runtime.h"
#include "tray_icon.h"
#include "tray_status.h"

#include <objbase.h>
#include <shellapi.h>

#include <cstring>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using Mode = live::RuntimeStatus::Mode;

const wchar_t kWindowClass[] = L"vm-echo-cancel-tray";
const wchar_t kTitle[] = L"vm_aec";
constexpr UINT kIconId = 1;
constexpr UINT kIconMessage = WM_APP + 1;      // from the notification area
constexpr UINT kShowMenuMessage = WM_APP + 2;  // from a second launch
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 50;
constexpr double kAddRetrySeconds = 1.0;
constexpr int kModes = 4;

enum Command : UINT { kBypass = 1, kNoiseSuppression, kRearm, kSaveReplay, kOpenLogs, kOpenSettings, kAutostart, kRestart, kQuit };

struct App {
  std::unique_ptr<live::Runtime> runtime;
  std::filesystem::path exe;
  std::filesystem::path config_file;
  HWND window = nullptr;
  HICON icons[kModes] = {};
  UINT taskbar_created = 0;
  bool icon_added = false;
  double next_add = 0.0;
  Mode shown_mode = Mode::NoCallbacks;
  std::wstring shown_tip;
  live::TrayAlerts alerts;
  bool menu_open = false;
  bool stopped = false;
  bool restart = false;
};

App g_app;

std::wstring wide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                    nullptr, 0);
  std::wstring text(n > 0 ? static_cast<size_t>(n) : 0, L'\0');
  if (n > 0)
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), text.data(), n);
  return text;
}

void error_box(const std::string& text) {
  MessageBoxW(nullptr, wide(text).c_str(), kTitle, MB_OK | MB_ICONERROR);
}

std::filesystem::path module_path() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (n < path.size()) {
      path.resize(n);
      return path;
    }
    path.resize(path.size() * 2);
  }
}

// Seconds on a clock that stops while the machine sleeps, unlike Runtime::seconds().
double awake_seconds() {
  ULONGLONG t = 0;
  QueryUnbiasedInterruptTime(&t);
  return t / 1e7;
}

// A 32-bit icon with alpha from tray_icon_pixels().
HICON make_icon(Mode mode, int size) {
  const std::vector<uint32_t> pixels = live::tray_icon_pixels(mode, size);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = size;
  info.bmiHeader.biHeight = -size;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (color == nullptr) return nullptr;
  std::memcpy(bits, pixels.data(), pixels.size() * sizeof(uint32_t));
  const std::vector<BYTE> mask_bits(static_cast<size_t>((size + 15) / 16) * 2 * size, 0);
  HBITMAP mask = CreateBitmap(size, size, 1, 1, mask_bits.data());
  ICONINFO icon_info{TRUE, 0, 0, mask, color};
  HICON icon = mask != nullptr ? CreateIconIndirect(&icon_info) : nullptr;
  if (mask != nullptr) DeleteObject(mask);
  DeleteObject(color);
  return icon;
}

NOTIFYICONDATAW icon_data() {
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof data;
  data.hWnd = g_app.window;
  data.uID = kIconId;
  return data;
}

void set_look(NOTIFYICONDATAW& data, const live::RuntimeStatus& status, std::wstring tip) {
  g_app.shown_mode = status.mode;
  g_app.shown_tip = std::move(tip);
  data.uFlags |= NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  data.hIcon = g_app.icons[static_cast<int>(status.mode)];
  wcsncpy_s(data.szTip, g_app.shown_tip.c_str(), _TRUNCATE);
}

// Fails while the taskbar is not there yet, at login or while Explorer restarts.
void add_icon() {
  NOTIFYICONDATAW data = icon_data();
  data.uFlags = NIF_MESSAGE;
  data.uCallbackMessage = kIconMessage;
  const live::RuntimeStatus& status = g_app.runtime->status();
  set_look(data, status, wide(live::tooltip_text(status)));
  if (!Shell_NotifyIconW(NIM_ADD, &data)) return;
  data.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &data);
  g_app.icon_added = true;
}

void update_icon(const live::RuntimeStatus& status) {
  std::wstring tip = wide(live::tooltip_text(status));
  if (status.mode == g_app.shown_mode && tip == g_app.shown_tip) return;
  NOTIFYICONDATAW data = icon_data();
  set_look(data, status, std::move(tip));
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void notify(live::TrayAlerts::Alert alert, const live::RuntimeStatus& status) {
  NOTIFYICONDATAW data = icon_data();
  data.uFlags = NIF_INFO;
  data.dwInfoFlags = NIIF_WARNING;
  wcsncpy_s(data.szInfoTitle, wide(live::alert_title(alert)).c_str(), _TRUNCATE);
  wcsncpy_s(data.szInfo, wide(live::alert_text(alert, status)).c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void poll() {
  if (g_app.stopped) return;
  g_app.runtime->poll();
  const live::RuntimeStatus& status = g_app.runtime->status();
  const double now = g_app.runtime->seconds();
  if (!g_app.icon_added && now >= g_app.next_add) {
    add_icon();
    g_app.next_add = now + kAddRetrySeconds;
  } else if (g_app.icon_added) {
    update_icon(status);
  }
  if (!g_app.icon_added) return;
  const live::TrayAlerts::Alert alert = g_app.alerts.update(awake_seconds(), status);
  if (alert != live::TrayAlerts::Alert::None) notify(alert, status);
}

// Stops the runtime, which writes the learned state and the summary, and removes the icon.
void shut_down() {
  if (g_app.stopped) return;
  g_app.stopped = true;
  KillTimer(g_app.window, kPollTimer);
  g_app.runtime->stop();
  if (g_app.icon_added) {
    NOTIFYICONDATAW data = icon_data();
    Shell_NotifyIconW(NIM_DELETE, &data);
    g_app.icon_added = false;
  }
}

void open(const std::filesystem::path& path) {
  const auto result = reinterpret_cast<INT_PTR>(
      ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
  if (result <= 32) error_box("cannot open " + path.u8string());
}

// Starts this executable again, once the runtime has stopped.
void start_again() {
  g_app.runtime.reset();
  live::release_instance();
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(g_app.exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                      &startup, &process)) {
    error_box("cannot start " + g_app.exe.u8string() + " (" + std::to_string(GetLastError()) + ")");
    return;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
}

void run_command(UINT command) {
  if (g_app.stopped) return;
  live::Runtime& runtime = *g_app.runtime;
  std::string error;
  switch (command) {
    case kBypass: runtime.toggle_bypass(); break;
    case kNoiseSuppression: runtime.toggle_ns(); break;
    case kRearm: runtime.rearm_watchdog(); break;
    case kSaveReplay: runtime.save_replay(); break;
    case kOpenLogs: open(runtime.log_folder()); break;
    case kOpenSettings: open(g_app.config_file); break;
    case kAutostart:
      if (!live::set_autostart(g_app.exe, !live::autostart_enabled(g_app.exe), error))
        error_box(error);
      break;
    case kRestart: {
      live::RuntimeOptions next;
      if (!live::load_settings(next, error)) {
        error_box(error);
        break;
      }
      g_app.restart = true;
      shut_down();
      DestroyWindow(g_app.window);
      break;
    }
    case kQuit:
      shut_down();
      DestroyWindow(g_app.window);
      break;
    default: break;
  }
}

void show_menu() {
  if (g_app.menu_open || g_app.stopped) return;
  const live::Runtime& runtime = *g_app.runtime;
  const live::RuntimeStatus& status = runtime.status();
  HMENU menu = CreatePopupMenu();
  if (menu == nullptr) return;
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, wide(live::mode_text(status)).c_str());
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (runtime.bypass() ? MF_CHECKED : 0), kBypass, L"Bypass");
  AppendMenuW(menu,
              MF_STRING | (runtime.ns_enabled() ? MF_CHECKED : 0) | (runtime.has_ns() ? 0 : MF_GRAYED),
              kNoiseSuppression, L"Noise suppression");
  if (runtime.watchdog_latched()) AppendMenuW(menu, MF_STRING, kRearm, L"Re-arm watchdog");
  const bool saving = status.replay == live::RuntimeStatus::Replay::Saving;
  AppendMenuW(menu, MF_STRING | (saving ? MF_GRAYED : 0), kSaveReplay, L"Save replay");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kOpenLogs, L"Open log folder");
  AppendMenuW(menu, MF_STRING, kOpenSettings, L"Open settings (applied at restart)");
  AppendMenuW(menu, MF_STRING | (live::autostart_enabled(g_app.exe) ? MF_CHECKED : 0), kAutostart,
              L"Start at login");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kRestart, L"Restart");
  AppendMenuW(menu, MF_STRING, kQuit, L"Quit");

  POINT at{};
  GetCursorPos(&at);
  // The menu closes when the user clicks elsewhere only if the window is in the foreground.
  SetForegroundWindow(g_app.window);
  g_app.menu_open = true;
  const UINT command = static_cast<UINT>(TrackPopupMenuEx(
      menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, g_app.window, nullptr));
  g_app.menu_open = false;
  PostMessageW(g_app.window, WM_NULL, 0, 0);
  DestroyMenu(menu);
  run_command(command);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == g_app.taskbar_created && message != 0) {
    g_app.icon_added = false;
    add_icon();
    return 0;
  }
  switch (message) {
    case WM_TIMER:
      if (wparam == kPollTimer) poll();
      return 0;
    case kIconMessage:
      switch (LOWORD(lparam)) {
        case WM_CONTEXTMENU:
        case NIN_SELECT:
        case NIN_KEYSELECT: show_menu(); break;
        default: break;
      }
      return 0;
    case kShowMenuMessage:
      show_menu();
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (wparam) shut_down();
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(window, message, wparam, lparam);
  }
}

// Another vm_aec holds the instance: a tray is asked to open its menu; for a console, a message.
void show_running() {
  HWND window = FindWindowW(kWindowClass, nullptr);
  if (window == nullptr) {
    MessageBoxW(nullptr, L"vm_aec is already running in a console; quit it there first.", kTitle,
                MB_OK | MB_ICONINFORMATION);
    return;
  }
  DWORD process = 0;
  GetWindowThreadProcessId(window, &process);
  AllowSetForegroundWindow(process);
  PostMessageW(window, kShowMenuMessage, 0, 0);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  SetProcessDPIAware();
  if (!live::claim_instance()) {
    show_running();
    return 0;
  }
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  std::string error;
  live::RuntimeOptions run;
  if (!live::load_settings(run, error)) {
    error_box(error);
    return 2;
  }
  live::apply_settings(run);
  g_app.exe = module_path();
  g_app.config_file = run.config_file;
  g_app.runtime = std::make_unique<live::Runtime>(std::move(run), [](const std::string&) {});
  if (!g_app.runtime->start(error)) {
    error_box(error);
    return 1;
  }

  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof window_class;
  window_class.lpfnWndProc = window_proc;
  window_class.hInstance = instance;
  window_class.lpszClassName = kWindowClass;
  RegisterClassExW(&window_class);
  // A hidden top-level window, not a message-only one: those miss TaskbarCreated and the session
  // end messages.
  g_app.window = CreateWindowExW(0, kWindowClass, kTitle, WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                 nullptr, instance, nullptr);
  if (g_app.window == nullptr) {
    g_app.runtime->stop();
    error_box("cannot create the tray window (" + std::to_string(GetLastError()) + ")");
    return 1;
  }
  g_app.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
  const int size = GetSystemMetrics(SM_CXSMICON);
  for (int m = 0; m < kModes; ++m) g_app.icons[m] = make_icon(static_cast<Mode>(m), size);
  add_icon();
  g_app.next_add = g_app.runtime->seconds() + kAddRetrySeconds;
  SetTimer(g_app.window, kPollTimer, kPollMs, nullptr);

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  shut_down();
  for (HICON icon : g_app.icons)
    if (icon != nullptr) DestroyIcon(icon);
  if (g_app.restart) start_again();
  CoUninitialize();
  return 0;
}
