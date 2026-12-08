#pragma once

/// Image inspection and thumbnail/preview generation, backed by the internal
/// imagekit library (Wuffs + libwebp + libde265; no libvips).
///
/// Supported inputs: JPEG, PNG, WebP and HEIC/HEIF; anything else is stored
/// as-is without derivatives. This code is CPU bound and single-threaded.

#include <cstdint>
#include <string>
#include <string_view>

#include "metadata.hpp"
#include "models.hpp"

namespace imagekit {
struct DerivedImages;
} // namespace imagekit

namespace hyperpix {

struct ImageInfo {
  std::int32_t width = 0;
  std::int32_t height = 0;
  AssetKind kind = AssetKind::Other;
};

struct DerivedImages {
  ImageInfo info;
  std::string thumbnail_webp;
  std::string preview_webp;

  [[nodiscard]] bool ok() const { return !thumbnail_webp.empty() && !preview_webp.empty(); }
};

/// Decodes the picture, extracts its (orientation-corrected) dimensions and
/// renders a 400 px thumbnail and a 1600 px preview as lossy WebP. Unsupported
/// formats return empty payloads and a zero dimension (the asset is still
/// stored and downloadable).
[[nodiscard]] DerivedImages derive_images(std::string_view bytes, std::string_view mime_type);

/// Reads the common EXIF fields (camera, exposure, capture time, GPS). `mime_type`
/// is only a hint: the container is detected from the payload itself. Returns an
/// empty structure when the payload carries no EXIF block.
[[nodiscard]] Exif read_exif(std::string_view bytes, std::string_view mime_type = {});

/// Maps an already-parsed PhotoMetadata onto the persisted Exif fields, so the
/// scan (which extracts the metadata once) does not re-parse the payload.
[[nodiscard]] Exif to_exif(const PhotoMetadata& metadata);

/// Maps an imagekit result (produced by a streamed DecodeSession) onto the
/// hyperpix-facing DerivedImages, so the scan does not re-decode the picture.
[[nodiscard]] DerivedImages to_derived_images(const imagekit::DerivedImages& derived);

/// Renders a deterministic synthetic picture encoded as WebP, used to seed the
/// demo library.
[[nodiscard]] std::string render_demo_image(std::uint32_t width, std::uint32_t height, std::uint32_t seed);

} // namespace hyperpix
