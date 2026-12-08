#include "imagekit/imagekit.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "encode_webp.hpp"

namespace imagekit {

namespace {

void hsv_to_rgb(double h, double s, double v, std::uint8_t* rgb) {
  h = std::fmod(h, 360.0);
  const double c = v * s;
  const double x = c * (1.0 - std::fabs(std::fmod(h / 60.0, 2.0) - 1.0));
  const double m = v - c;
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  if (h < 60.0) {
    r = c;
    g = x;
  } else if (h < 120.0) {
    r = x;
    g = c;
  } else if (h < 180.0) {
    g = c;
    b = x;
  } else if (h < 240.0) {
    g = x;
    b = c;
  } else if (h < 300.0) {
    r = x;
    b = c;
  } else {
    r = c;
    b = x;
  }
  rgb[0] = static_cast<std::uint8_t>((r + m) * 255.0);
  rgb[1] = static_cast<std::uint8_t>((g + m) * 255.0);
  rgb[2] = static_cast<std::uint8_t>((b + m) * 255.0);
}

} // namespace

std::string render_demo_image(std::uint32_t width, std::uint32_t height, std::uint32_t seed) {
  if (width == 0 || height == 0) {
    return {};
  }
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3U);
  const double hue = static_cast<double>(seed * 47U % 360U);
  for (std::uint32_t y = 0; y < height; y += 1) {
    for (std::uint32_t x = 0; x < width; x += 1) {
      const double nx = static_cast<double>(x) / static_cast<double>(width);
      const double ny = static_cast<double>(y) / static_cast<double>(height);
      const double distance = std::sqrt((nx - 0.5) * (nx - 0.5) + (ny - 0.5) * (ny - 0.5));
      const double wave = 0.5 + 0.5 * std::sin((nx * 6.0 + ny * 4.0 + static_cast<double>(seed)) * 3.141592653589793);
      const double value = 0.35 + 0.55 * (1.0 - distance) + 0.10 * wave;
      const double saturation = 0.55 + 0.35 * std::sin((nx + ny) * 3.141592653589793);
      std::uint8_t* rgb = &pixels[(static_cast<std::size_t>(y) * width + x) * 3U];
      hsv_to_rgb(hue + 60.0 * distance + 30.0 * wave, std::min(1.0, std::max(0.0, saturation)),
                 std::min(1.0, value), rgb);
    }
  }
  return encode_webp_rgb(pixels.data(), static_cast<std::int32_t>(width), static_cast<std::int32_t>(height), 85, 4);
}

} // namespace imagekit
