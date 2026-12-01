#pragma once

#include "runtime_status.h"

#include <cstdint>
#include <vector>

namespace live {

// The tray icon for a mode, size x size pixels, rows from the top, each pixel 0xAARRGGBB with
// straight alpha, edges anti-aliased:
// - AEC: a green disc;
// - bypass: a grey disc with a white bar across;
// - watchdog: a red triangle with a white exclamation mark;
// - no callbacks: a grey ring.
std::vector<uint32_t> tray_icon_pixels(RuntimeStatus::Mode mode, int size);

}  // namespace live
