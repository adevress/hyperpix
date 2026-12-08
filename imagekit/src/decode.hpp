#pragma once

/// Internal decoder entry points. Each one returns a decoded RGBA frame staged
/// in a TMPDIR-backed DiskBuffer, or nullopt when the payload cannot be decoded.
/// None of them performs application I/O.

#include <optional>
#include <span>

#include "frame.hpp"
#include "imagekit/imagekit.hpp"

namespace imagekit {

/// JPEG and PNG through Wuffs (memory-safe, in-memory incremental decode).
[[nodiscard]] std::optional<Frame> decode_wuffs(std::span<const std::uint8_t> bytes, Format format);

/// WebP through libwebp.
[[nodiscard]] std::optional<Frame> decode_webp(std::span<const std::uint8_t> bytes);

/// HEIC/HEIF through the in-house ISO-BMFF container parser and libde265.
[[nodiscard]] std::optional<Frame> decode_heic(std::span<const std::uint8_t> bytes);

/// Orientation (1..8) of a HEIC/HEIF payload: the EXIF Orientation tag when
/// present, otherwise the `irot`/`imir` transform properties. Returns 1 when
/// neither is found.
[[nodiscard]] std::uint8_t heic_orientation(std::span<const std::uint8_t> bytes);

} // namespace imagekit
