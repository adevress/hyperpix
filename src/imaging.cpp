#include "imaging.hpp"

#include "metadata.hpp"
#include "util.hpp"
#include "vips_runtime.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <vips/vips.h>

#include <fmt/format.h>

namespace hyperpix {

namespace {

/// Initialises libvips exactly once, on first use, through vips_ensure().
void ensure_vips() { vips_ensure(); }

/// Image formats hyperpix renders derivatives for: JPEG, JXL, HEIC/HEIF, PNG
/// and WebP. Everything else is stored as-is (downloadable) without thumbnails.
[[nodiscard]] bool is_supported_image(std::string_view mime) {
  static constexpr std::array<std::string_view, 9> k_supported = {
      "image/jpeg", "image/jpg",       "image/png",  "image/webp", "image/jxl",
      "image/heic", "image/heif",      "image/heic-sequence", "image/heif-sequence",
  };
  return std::find(k_supported.begin(), k_supported.end(), mime) != k_supported.end();
}

/// stb_image rejected images larger than STBI_MAX_DIMENSIONS (1 << 24) per side.
/// Keep the same decompression-bomb guard; libvips only reads the header until
/// pixels are requested, so the check is cheap.
constexpr int k_max_dimension = 1 << 24;

struct VipsImageDeleter {
  void operator()(VipsImage* image) const {
    if (image != nullptr) {
      g_object_unref(image);
    }
  }
};
using VipsImagePtr = std::unique_ptr<VipsImage, VipsImageDeleter>;

/// Encodes `image` as JPEG into a std::string. Returns an empty string on error.
[[nodiscard]] std::string encode_jpeg(VipsImage* image, int quality) {
  void* buffer = nullptr;
  size_t length = 0;
  if (vips_jpegsave_buffer(image, &buffer, &length, "Q", quality, "strip", TRUE, "optimize-coding", TRUE,
                           nullptr) != 0) {
    return {};
  }
  std::string output(static_cast<const char*>(buffer), length);
  g_free(buffer);
  return output;
}

/// Decodes `bytes` and renders it as a JPEG no larger than `max_dimension` on
/// either side (never upscaling). Uses libvips shrink-on-load, so a large JPEG
/// or HEIC is decoded directly at the target scale instead of at full size.
[[nodiscard]] std::string render_thumbnail(std::string_view bytes, int max_dimension, int quality) {
  vips_error_clear();
  VipsImage* thumb = nullptr;
  if (vips_thumbnail_buffer(const_cast<char*>(bytes.data()), bytes.size(), &thumb, max_dimension, "height",
                            max_dimension, "size", VIPS_SIZE_DOWN, nullptr) != 0) {
    vips_error_clear();
    return {};
  }

  std::vector<VipsImagePtr> owned;
  auto keep = [&owned](VipsImage* image) {
    owned.emplace_back(image);
    return image;
  };
  VipsImage* current = keep(thumb);

  // Drop alpha (RGBA/grey+alpha) to match stb_image's req_comp=3 behaviour of
  // producing a flat RGB image.
  const int bands = vips_image_get_bands(current);
  if (bands == 2 || bands == 4) {
    VipsImage* without_alpha = nullptr;
    if (vips_extract_band(current, &without_alpha, 0, "n", bands - 1, nullptr) != 0) {
      vips_error_clear();
      return {};
    }
    current = keep(without_alpha);
  }

  // Colour-manage to sRGB (also expands 1-band grey to RGB) so the JPEG encoder
  // always receives a browser-correct sRGB image.
  VipsImage* srgb = nullptr;
  if (vips_colourspace(current, &srgb, VIPS_INTERPRETATION_sRGB, nullptr) != 0) {
    vips_error_clear();
    return {};
  }
  current = keep(srgb);

  // Force 8-bit samples (JPEG has no 16-bit path).
  if (vips_image_get_format(current) != VIPS_FORMAT_UCHAR) {
    VipsImage* eight_bit = nullptr;
    if (vips_cast(current, &eight_bit, VIPS_FORMAT_UCHAR, nullptr) != 0) {
      vips_error_clear();
      return {};
    }
    current = keep(eight_bit);
  }

  std::string output = encode_jpeg(current, quality);
  vips_error_clear();
  return output;
}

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

/// Result of the cheap libvips header probe: the geometry and kind, plus
/// whether the payload is a decodable image (so a derivative can be rendered).
struct ImageProbe {
  ImageInfo info;
  bool renderable = false;
};

ImageProbe probe_image(std::string_view bytes, std::string_view mime_type) {
  ImageProbe result;
  const std::string mime = to_lower(mime_type);
  if (starts_with(mime, "video/")) {
    result.info.kind = AssetKind::Video;
    return result;
  }
  if (bytes.empty() || !is_supported_image(mime)) {
    return result;
  }

  ensure_vips();
  vips_error_clear();
  VipsImage* probe = vips_image_new_from_buffer(bytes.data(), bytes.size(), "", nullptr);
  if (probe == nullptr) {
    vips_error_clear();
    return result;
  }
  const int width = vips_image_get_width(probe);
  const int height = vips_image_get_height(probe);
  const bool swap = vips_image_get_orientation_swap(probe) != 0;
  g_object_unref(probe);
  if (width <= 0 || height <= 0 || width > k_max_dimension || height > k_max_dimension) {
    return result;
  }

  result.info.width = swap ? height : width;
  result.info.height = swap ? width : height;
  result.info.kind = AssetKind::Image;
  result.renderable = true;
  return result;
}

} // namespace

DerivedThumbnail derive_thumbnail(std::string_view bytes, std::string_view mime_type) {
  DerivedThumbnail result;
  const ImageProbe probe = probe_image(bytes, mime_type);
  result.info = probe.info;
  if (!probe.renderable) {
    return result;
  }
  result.thumbnail_jpeg = render_thumbnail(bytes, 400, 82);
  if (result.thumbnail_jpeg.empty()) {
    result.info = {}; // no usable derivative: keep the asset as-is
  }
  return result;
}

std::string derive_preview(std::string_view bytes, std::string_view mime_type) {
  const ImageProbe probe = probe_image(bytes, mime_type);
  if (!probe.renderable) {
    return {};
  }
  return render_thumbnail(bytes, 1600, 88);
}

Exif read_exif(std::string_view bytes, std::string_view mime_type) {
  // The metadata extractor is the single source of truth for EXIF: it handles
  // JPEG APP1 and HEIC/HEIF Exif items, the capture time zone and GPS. Map its
  // value-oriented result onto the persisted asset fields.
  const PhotoMetadata metadata = extract_metadata(bytes, mime_type);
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

std::string render_demo_jpeg(std::uint32_t width, std::uint32_t height, std::uint32_t seed) {
  ensure_vips();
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
      std::uint8_t* rgb = &pixels[(static_cast<std::size_t>(y) * width + x) * 3];
      hsv_to_rgb(hue + 60.0 * distance + 30.0 * wave, std::min(1.0, std::max(0.0, saturation)), std::min(1.0, value), rgb);
    }
  }

  vips_error_clear();
  VipsImage* image =
      vips_image_new_from_memory_copy(pixels.data(), pixels.size(), static_cast<int>(width), static_cast<int>(height), 3,
                                      VIPS_FORMAT_UCHAR);
  if (image == nullptr) {
    vips_error_clear();
    return {};
  }
  std::string output = encode_jpeg(image, 88);
  g_object_unref(image);
  vips_error_clear();
  return output;
}

} // namespace hyperpix
