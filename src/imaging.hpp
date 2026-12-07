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

struct DerivedThumbnail {
  ImageInfo info;
  std::string thumbnail_jpeg;
};

/// Decodes an image, extracts its dimensions and renders the small 400px
/// thumbnail JPEG that the scan pre-generates. Unsupported formats return an
/// empty payload and a zero dimension (the asset is still stored and
/// downloadable).
[[nodiscard]] DerivedThumbnail derive_thumbnail(std::string_view bytes, std::string_view mime_type);

/// Renders the large 1600px preview JPEG. Previews are **not** generated during
/// a scan: this is called lazily the first time a preview is requested, then the
/// result is cached on disk. Returns an empty string for unsupported formats.
[[nodiscard]] std::string derive_preview(std::string_view bytes, std::string_view mime_type);

/// Reads the common EXIF fields (camera, exposure, capture time, GPS). `mime_type`
/// is only a hint: the container is detected from the payload itself. Returns an
/// empty structure when the payload carries no EXIF block.
[[nodiscard]] Exif read_exif(std::string_view bytes, std::string_view mime_type = {});

/// Renders a deterministic synthetic JPEG used to seed the demo library.
[[nodiscard]] std::string render_demo_jpeg(std::uint32_t width, std::uint32_t height, std::uint32_t seed);

} // namespace hyperpix
