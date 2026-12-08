#include "imaging.hpp"

#include <cstdint>
#include <span>
#include <string>

#include <imagekit/imagekit.hpp>

#include "metadata.hpp"

namespace hyperpix {

DerivedImages derive_images(std::string_view bytes, std::string_view mime_type) {
  const imagekit::DerivedImages derived = imagekit::derive_images(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()), mime_type);
  return to_derived_images(derived);
}

DerivedImages to_derived_images(const imagekit::DerivedImages& derived) {
  DerivedImages result;
  result.info.width = derived.info.width;
  result.info.height = derived.info.height;
  switch (derived.info.kind) {
  case imagekit::ImageKind::Image:
    result.info.kind = AssetKind::Image;
    break;
  case imagekit::ImageKind::Video:
    result.info.kind = AssetKind::Video;
    break;
  default:
    result.info.kind = AssetKind::Other;
    break;
  }
  result.thumbnail_webp = derived.thumbnail_webp;
  result.preview_webp = derived.preview_webp;
  return result;
}

Exif read_exif(std::string_view bytes, std::string_view mime_type) {
  // The metadata extractor is the single source of truth for EXIF: it handles
  // JPEG APP1 and HEIC/HEIF Exif items, the capture time zone and GPS. Map its
  // value-oriented result onto the persisted asset fields.
  return to_exif(extract_metadata(bytes, mime_type));
}

Exif to_exif(const PhotoMetadata& metadata) {
  Exif result;
  result.make = metadata.make;
  result.model = metadata.model;
  result.lens = metadata.lens;
  result.software = metadata.software;
  result.exposure_time = metadata.shutter_speed;
  result.f_number = metadata.f_number;
  result.focal_length = metadata.focal_length_mm;
  result.iso = metadata.iso;
  result.latitude = metadata.gps.latitude;
  result.longitude = metadata.gps.longitude;
  result.gps_valid = metadata.gps.valid;
  if (metadata.has_created()) {
    result.date_time_original = metadata.created_at;
  }
  return result;
}

std::string render_demo_image(std::uint32_t width, std::uint32_t height, std::uint32_t seed) {
  return imagekit::render_demo_image(width, height, seed);
}

} // namespace hyperpix
