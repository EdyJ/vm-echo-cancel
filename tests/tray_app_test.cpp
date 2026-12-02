// The tray app's parts that need no desktop: each mode's icon at the usual small-icon sizes (shape
// and colour at a few points, transparent corners), and the autostart value: written quoted, and
// recognised quoted or not, in any case, with arguments, but not for another executable.

#include "autostart.h"
#include "tray_icon.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using Mode = live::RuntimeStatus::Mode;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

uint32_t at(const std::vector<uint32_t>& pixels, int size, double fx, double fy) {
  const int x = static_cast<int>(fx * size), y = static_cast<int>(fy * size);
  return pixels[static_cast<size_t>(y) * size + x];
}

uint32_t alpha(uint32_t argb) { return argb >> 24; }
uint32_t rgb(uint32_t argb) { return argb & 0xffffff; }

void test_icons() {
  for (int size : {16, 20, 24, 32}) {
    const std::string at_size = " at " + std::to_string(size) + " px";
    const auto aec = live::tray_icon_pixels(Mode::Aec, size);
    const auto bypass = live::tray_icon_pixels(Mode::Bypass, size);
    const auto watchdog = live::tray_icon_pixels(Mode::Watchdog, size);
    const auto quiet = live::tray_icon_pixels(Mode::NoCallbacks, size);
    expect(aec.size() == static_cast<size_t>(size) * size, "size x size pixels" + at_size);
    for (const auto* icon : {&aec, &bypass, &watchdog, &quiet})
      expect(alpha(at(*icon, size, 0.0, 0.0)) == 0 && alpha(at(*icon, size, 0.99, 0.99)) == 0,
             "transparent corners" + at_size);
    expect(at(aec, size, 0.5, 0.5) == 0xff2ea043u, "AEC: green disc" + at_size);
    expect(at(bypass, size, 0.5, 0.5) == 0xffffffffu &&
               at(bypass, size, 0.5, 0.2) == 0xff8c8c8cu,
           "bypass: white bar across a grey disc" + at_size);
    expect(at(watchdog, size, 0.5, 0.5) == 0xffffffffu &&
               at(watchdog, size, 0.3, 0.8) == 0xffd13438u &&
               alpha(at(watchdog, size, 0.15, 0.3)) == 0,
           "watchdog: white mark on a red triangle" + at_size);
    expect(alpha(at(quiet, size, 0.5, 0.5)) == 0 && alpha(at(quiet, size, 0.5, 0.15)) > 0 &&
               rgb(at(quiet, size, 0.5, 0.15)) == 0x8c8c8cu,
           "no callbacks: grey ring" + at_size);
  }
}

void test_autostart() {
  const std::filesystem::path exe = L"D:\\Workbench Projects\\vm aec\\vm_aec.exe";
  const std::wstring command = live::autostart_command(exe);
  expect(command == L"\"D:\\Workbench Projects\\vm aec\\vm_aec.exe\"", "the path, quoted");
  expect(live::autostart_starts(command, exe), "its own command");
  expect(live::autostart_starts(L"  \"d:\\workbench projects\\VM AEC\\VM_AEC.EXE\" --x", exe),
         "any case, arguments after the quoted path");
  expect(live::autostart_starts(L"D:\\Workbench Projects\\vm aec\\vm_aec.exe", exe), "unquoted");
  expect(!live::autostart_starts(L"\"D:\\other\\vm_aec.exe\"", exe), "another executable");
  expect(!live::autostart_starts(L"\"D:\\Workbench Projects\\vm aec\\vm_aec.exe", exe) &&
             !live::autostart_starts(L"", exe),
         "unterminated quote or empty");
}

}  // namespace

int main() {
  test_icons();
  test_autostart();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
