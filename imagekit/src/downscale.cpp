#include "downscale.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace imagekit {

std::string downscale_rgba_to_rgb(const std::uint8_t* rgba, std::int32_t src_w, std::int32_t src_h,
                                  std::int32_t dst_w, std::int32_t dst_h) {
  if (rgba == nullptr || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
    return {};
  }
  if (dst_w > src_w || dst_h > src_h) {
    return {};
  }
  std::string out(static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 3U, '\0');
  for (std::int32_t y = 0; y < dst_h; y += 1) {
    const std::int32_t sy0 = y * src_h / dst_h;
    std::int32_t sy1 = (y + 1) * src_h / dst_h;
    if (sy1 <= sy0) {
      sy1 = sy0 + 1;
    }
    for (std::int32_t x = 0; x < dst_w; x += 1) {
      const std::int32_t sx0 = x * src_w / dst_w;
      std::int32_t sx1 = (x + 1) * src_w / dst_w;
      if (sx1 <= sx0) {
        sx1 = sx0 + 1;
      }
      std::uint32_t red = 0;
      std::uint32_t green = 0;
      std::uint32_t blue = 0;
      std::uint32_t count = 0;
      for (std::int32_t sy = sy0; sy < sy1; sy += 1) {
        const std::uint8_t* row = rgba + static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) * 4U;
        for (std::int32_t sx = sx0; sx < sx1; sx += 1) {
          const std::uint8_t* pixel = row + static_cast<std::size_t>(sx) * 4U;
          red += pixel[0];
          green += pixel[1];
          blue += pixel[2];
          count += 1;
        }
      }
      const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) +
                                  static_cast<std::size_t>(x)) * 3U;
      out[offset] = static_cast<char>(red / count);
      out[offset + 1] = static_cast<char>(green / count);
      out[offset + 2] = static_cast<char>(blue / count);
    }
  }
  return out;
}

std::string orient_rgb(std::string rgb, std::int32_t& width, std::int32_t& height, int orientation) {
  if (orientation < 2 || orientation > 8 || width <= 0 || height <= 0 ||
      rgb.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3U) {
    return rgb;
  }
  const bool swaps = orientation >= 5;
  const std::int32_t src_w = width;
  const std::int32_t src_h = height;
  const std::int32_t dst_w = swaps ? src_h : src_w;
  const std::int32_t dst_h = swaps ? src_w : src_h;
  std::string out(rgb.size(), '\0');
  auto src_pixel = [&](std::int32_t sx, std::int32_t sy) -> const char* {
    return &rgb[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx)) * 3U];
  };
  for (std::int32_t y = 0; y < dst_h; y += 1) {
    for (std::int32_t x = 0; x < dst_w; x += 1) {
      std::int32_t sx = x;
      std::int32_t sy = y;
      switch (orientation) {
      case 2: // mirror horizontal
        sx = src_w - 1 - x;
        break;
      case 3: // rotate 180
        sx = src_w - 1 - x;
        sy = src_h - 1 - y;
        break;
      case 4: // mirror vertical
        sy = src_h - 1 - y;
        break;
      case 5: // transpose (mirror across the main diagonal)
        sx = y;
        sy = x;
        break;
      case 6: // rotate 90 clockwise
        sx = y;
        sy = src_h - 1 - x;
        break;
      case 7: // transverse (mirror across the anti-diagonal)
        sx = src_w - 1 - y;
        sy = src_h - 1 - x;
        break;
      case 8: // rotate 270 clockwise (90 counter-clockwise)
        sx = src_w - 1 - y;
        sy = x;
        break;
      default:
        break;
      }
      const char* source = src_pixel(sx, sy);
      char* target = &out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) +
                           static_cast<std::size_t>(x)) * 3U];
      target[0] = source[0];
      target[1] = source[1];
      target[2] = source[2];
    }
  }
  width = dst_w;
  height = dst_h;
  return out;
}

} // namespace imagekit
