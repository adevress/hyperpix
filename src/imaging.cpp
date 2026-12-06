#include "imaging.hpp"

#include "util.hpp"
#include "vips_runtime.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <libexif/exif-data.h>
#include <libexif/exif-entry.h>
#include <libexif/exif-tag.h>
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

std::string exif_tag(ExifData* data, ExifTag tag) {
  if (data == nullptr) {
    return {};
  }
  ExifEntry* entry = exif_data_get_entry(data, tag);
  if (entry == nullptr) {
    return {};
  }
  std::array<char, 256> buffer{};
  exif_entry_get_value(entry, buffer.data(), static_cast<unsigned int>(buffer.size()));
  const char* text = buffer.data();
  return trim(text);
}

double parse_double(std::string_view text) {
  double value = 0.0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return 0.0;
  }
  return value;
}

std::int32_t parse_int(std::string_view text) {
  std::int32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return 0;
  }
  return value;
}

double parse_rational(std::string_view text) {
  const auto slash = text.find('/');
  if (slash == std::string_view::npos) {
    return parse_double(text);
  }
  const double numerator = parse_double(text.substr(0, slash));
  const double denominator = parse_double(text.substr(slash + 1));
  return denominator == 0.0 ? 0.0 : numerator / denominator;
}

double gps_coordinate(ExifData* data, ExifTag tag, ExifTag ref_tag, const char* positive, const char* negative) {
  const std::string value = exif_tag(data, tag);
  if (value.empty()) {
    return 0.0;
  }
  double degrees = 0.0;
  double minutes = 0.0;
  double seconds = 0.0;
  const auto parts = split(value, ',');
  if (!parts.empty()) {
    degrees = parse_rational(parts[0]);
  }
  if (parts.size() > 1) {
    minutes = parse_rational(parts[1]);
  }
  if (parts.size() > 2) {
    seconds = parse_rational(parts[2]);
  }
  double coordinate = degrees + minutes / 60.0 + seconds / 3600.0;
  const std::string ref = to_lower(exif_tag(data, ref_tag));
  if (ref.find(negative) != std::string::npos) {
    coordinate = -coordinate;
  } else if (ref.empty() && value.find(negative) != std::string::npos) {
    coordinate = -coordinate;
  }
  (void)positive;
  return coordinate;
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

} // namespace

DerivedImages derive_images(std::string_view bytes, std::string_view mime_type) {
  DerivedImages result;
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
  result.thumbnail_jpeg = render_thumbnail(bytes, 400, 82);
  result.preview_jpeg = render_thumbnail(bytes, 1600, 88);
  if (result.thumbnail_jpeg.empty() && result.preview_jpeg.empty()) {
    result.info = {};
    return result;
  }
  result.info.kind = AssetKind::Image;
  return result;
}

Exif read_exif(std::string_view bytes) {
  Exif result;
  ExifData* data = exif_data_new_from_data(reinterpret_cast<const unsigned char*>(bytes.data()),
                                           static_cast<unsigned int>(bytes.size()));
  if (data == nullptr) {
    return result;
  }
  result.make = exif_tag(data, EXIF_TAG_MAKE);
  result.model = exif_tag(data, EXIF_TAG_MODEL);
  result.lens = exif_tag(data, EXIF_TAG_LENS_MODEL);
  result.software = exif_tag(data, EXIF_TAG_SOFTWARE);
  result.exposure_time = exif_tag(data, EXIF_TAG_EXPOSURE_TIME);
  const std::string fnumber = exif_tag(data, EXIF_TAG_FNUMBER);
  if (!fnumber.empty()) {
    result.f_number = parse_rational(fnumber);
  }
  const std::string focal = exif_tag(data, EXIF_TAG_FOCAL_LENGTH);
  if (!focal.empty()) {
    result.focal_length = parse_rational(focal);
  }
  const std::string iso = exif_tag(data, EXIF_TAG_ISO_SPEED_RATINGS);
  if (!iso.empty()) {
    result.iso = parse_int(iso);
  }
  result.latitude = gps_coordinate(data, static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE),
                                   static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE_REF), "N", "S");
  result.longitude = gps_coordinate(data, static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE),
                                    static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE_REF), "E", "W");
  result.date_time_original = exif_tag(data, EXIF_TAG_DATE_TIME_ORIGINAL);
  exif_data_unref(data);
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
