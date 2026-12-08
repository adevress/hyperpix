#pragma once

/// libwebp lossy encoding of packed RGB frames.

#include <cstdint>
#include <string>

namespace imagekit {

/// Encodes a packed RGB buffer (3 bytes per pixel) as a lossy WebP. `method` is
/// the libwebp compression effort (0..6). Returns an empty string on failure.
[[nodiscard]] std::string encode_webp_rgb(const std::uint8_t* rgb, std::int32_t width, std::int32_t height,
                                          std::int32_t quality, std::int32_t method);

} // namespace imagekit
