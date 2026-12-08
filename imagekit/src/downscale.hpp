#pragma once

/// Downscaling and EXIF re-orientation primitives. Pure CPU, no I/O.

#include <cstdint>
#include <string>

namespace imagekit {

/// Box-filter (area average) downscale of an interleaved RGBA frame into a
/// packed RGB buffer (3 bytes per pixel). `dst_w`/`dst_h` must not exceed the
/// source dimensions; returns an empty string otherwise. The alpha channel is
/// dropped (thumbnails and previews are opaque, exactly like the historical
/// JPEG derivatives).
[[nodiscard]] std::string downscale_rgba_to_rgb(const std::uint8_t* rgba, std::int32_t src_w,
                                                std::int32_t src_h, std::int32_t dst_w, std::int32_t dst_h);

/// Re-orients a packed RGB image following the EXIF orientation (1..8). Width
/// and height are swapped in place for the four transposed values (5..8).
[[nodiscard]] std::string orient_rgb(std::string rgb, std::int32_t& width, std::int32_t& height, int orientation);

} // namespace imagekit
