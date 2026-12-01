#include "tray_icon.h"

#include <algorithm>
#include <cmath>

namespace live {
namespace {

struct Color {
  float r, g, b;
};

constexpr Color kGreen{0x2e / 255.f, 0xa0 / 255.f, 0x43 / 255.f};
constexpr Color kGrey{0x8c / 255.f, 0x8c / 255.f, 0x8c / 255.f};
constexpr Color kRed{0xd1 / 255.f, 0x34 / 255.f, 0x38 / 255.f};
constexpr Color kWhite{1.f, 1.f, 1.f};

// Signed distances in pixels, negative inside.
float circle(float x, float y, float cx, float cy, float r) {
  return std::hypot(x - cx, y - cy) - r;
}

float box(float x, float y, float cx, float cy, float hx, float hy) {
  const float qx = std::abs(x - cx) - hx, qy = std::abs(y - cy) - hy;
  return std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f);
}

// A segment from (ax, ay) to (bx, by) with round ends, r thick on each side.
float capsule(float x, float y, float ax, float ay, float bx, float by, float r) {
  const float px = x - ax, py = y - ay, dx = bx - ax, dy = by - ay;
  const float h = std::clamp((px * dx + py * dy) / (dx * dx + dy * dy), 0.f, 1.f);
  return std::hypot(px - dx * h, py - dy * h) - r;
}

// An equilateral triangle pointing up, sides 2r long, its centroid at (cx, cy).
float triangle(float x, float y, float cx, float cy, float r) {
  const float k = std::sqrt(3.f);
  float px = std::abs(x - cx) - r;
  float py = (cy - y) + r / k;
  if (px + k * py > 0.f) {
    const float nx = (px - k * py) / 2.f, ny = (-k * px - py) / 2.f;
    px = nx;
    py = ny;
  }
  px -= std::clamp(px, -2.f * r, 0.f);
  return py > 0.f ? -std::hypot(px, py) : std::hypot(px, py);
}

// Premultiplied.
struct Pixel {
  float r = 0.f, g = 0.f, b = 0.f, a = 0.f;
  void over(const Color& c, float distance) {
    const float cover = std::clamp(0.5f - distance, 0.f, 1.f);
    r = c.r * cover + r * (1.f - cover);
    g = c.g * cover + g * (1.f - cover);
    b = c.b * cover + b * (1.f - cover);
    a = cover + a * (1.f - cover);
  }
  uint32_t argb() const {
    if (a <= 0.f) return 0;
    const auto byte = [](float v) {
      return static_cast<uint32_t>(std::lround(std::clamp(v, 0.f, 1.f) * 255.f));
    };
    return byte(a) << 24 | byte(r / a) << 16 | byte(g / a) << 8 | byte(b / a);
  }
};

}  // namespace

std::vector<uint32_t> tray_icon_pixels(RuntimeStatus::Mode mode, int size) {
  using Mode = RuntimeStatus::Mode;
  const float s = static_cast<float>(size), c = s / 2.f;
  const float k = std::sqrt(3.f);
  const float tri_r = 0.47f * s, tri_h = tri_r * k, apex = c - tri_h / 2.f;
  std::vector<uint32_t> pixels(static_cast<size_t>(size) * size);
  for (int row = 0; row < size; ++row) {
    for (int col = 0; col < size; ++col) {
      const float x = col + 0.5f, y = row + 0.5f;
      Pixel p;
      switch (mode) {
        case Mode::Aec:
          p.over(kGreen, circle(x, y, c, c, 0.42f * s));
          break;
        case Mode::Bypass:
          p.over(kGrey, circle(x, y, c, c, 0.42f * s));
          p.over(kWhite, box(x, y, c, c, 0.25f * s, 0.075f * s));
          break;
        case Mode::Watchdog:
          p.over(kRed, triangle(x, y, c, c + tri_r / (2.f * k), tri_r));
          p.over(kWhite,
                 capsule(x, y, c, apex + 0.36f * tri_h, c, apex + 0.66f * tri_h, 0.065f * s));
          p.over(kWhite, circle(x, y, c, apex + 0.84f * tri_h, 0.075f * s));
          break;
        case Mode::NoCallbacks:
          p.over(kGrey, std::abs(circle(x, y, c, c, 0.36f * s)) - 0.075f * s);
          break;
      }
      pixels[static_cast<size_t>(row) * size + col] = p.argb();
    }
  }
  return pixels;
}

}  // namespace live
