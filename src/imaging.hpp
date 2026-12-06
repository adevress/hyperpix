#pragma once

/// Image inspection and thumbnail/preview generation (libvips + libexif).
/// Supported inputs: JPEG, JXL, HEIC/HEIF, PNG and WebP; anything else is
/// stored as-is without derivatives. This code is CPU bound and is always
/// called from a worker thread.

#include <cstdint>
#include <string>
#include <string_view>

#include "models.hpp"

namespace hyperpix {

struct ImageInfo {
  std::int32_t width = 0;
  std::int32_t height = 0;
  AssetKind kind = AssetKind::Other;
};

struct DerivedImages {
  ImageInfo info;
  std::string thumbnail_jpeg;
  std::string preview_jpeg;
};

/// Decodes an image, extracts its dimensions and renders a 400px thumbnail
/// and a 1600px preview as JPEG. Unsupported formats return empty payloads and
/// a zero dimension (the asset is still stored and downloadable).
[[nodiscard]] DerivedImages derive_images(std::string_view bytes, std::string_view mime_type);

/// Reads the common EXIF fields (camera, exposure, capture time, GPS). `mime_type`
/// is only a hint: the container is detected from the payload itself. Returns an
/// empty structure when the payload carries no EXIF block.
[[nodiscard]] Exif read_exif(std::string_view bytes, std::string_view mime_type = {});

/// Renders a deterministic synthetic JPEG used to seed the demo library.
[[nodiscard]] std::string render_demo_jpeg(std::uint32_t width, std::uint32_t height, std::uint32_t seed);

} // namespace hyperpix
