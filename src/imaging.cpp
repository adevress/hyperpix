#include "imaging.hpp"

#include "util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include <libexif/exif-data.h>
#include <libexif/exif-entry.h>
#include <libexif/exif-tag.h>
#include <webp/decode.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image.h"
#include "stb_image_resize2.h"
#include "stb_image_write.h"
#pragma GCC diagnostic pop

#include <fmt/format.h>

namespace hyperpix {

namespace {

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

double parse_rational(std::string_view text) {
  const auto slash = text.find('/');
  if (slash == std::string_view::npos) {
    try {
      return std::stod(std::string{text});
    } catch (...) {
      return 0.0;
    }
  }
  try {
    const double numerator = std::stod(std::string{text.substr(0, slash)});
    const double denominator = std::stod(std::string{text.substr(slash + 1)});
    return denominator == 0.0 ? 0.0 : numerator / denominator;
  } catch (...) {
    return 0.0;
  }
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

void jpeg_writer(void* context, void* data, int size) {
  auto* out = static_cast<std::string*>(context);
  if (size > 0) {
    out->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
  }
}

std::string encode_resized(const unsigned char* rgba, std::int32_t width, std::int32_t height,
                           std::int32_t max_dimension, int quality) {
  const double scale = std::min(1.0, static_cast<double>(max_dimension) / static_cast<double>(std::max(width, height)));
  const std::int32_t target_w = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<double>(width) * scale)));
  const std::int32_t target_h = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<double>(height) * scale)));
  std::vector<unsigned char> resized(static_cast<std::size_t>(target_w * target_h * 3));
  if (stbir_resize_uint8_linear(rgba, width, height, 0, resized.data(), target_w, target_h, 0, STBIR_RGB) == nullptr) {
    return {};
  }
  std::string output;
  stbi_write_jpg_to_func(jpeg_writer, &output, target_w, target_h, 3, resized.data(), quality);
  return output;
}

void hsv_to_rgb(double h, double s, double v, unsigned char* rgb) {
  h = std::fmod(h, 360.0);
  const double c = v * s;
  const double x = c * (1.0 - std::fabs(std::fmod(h / 60.0, 2.0) - 1.0));
  const double m = v - c;
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  if (h < 60.0) { r = c; g = x; }
  else if (h < 120.0) { r = x; g = c; }
  else if (h < 180.0) { g = c; b = x; }
  else if (h < 240.0) { g = x; b = c; }
  else if (h < 300.0) { r = x; b = c; }
  else { r = c; b = x; }
  rgb[0] = static_cast<unsigned char>((r + m) * 255.0);
  rgb[1] = static_cast<unsigned char>((g + m) * 255.0);
  rgb[2] = static_cast<unsigned char>((b + m) * 255.0);
}

} // namespace

DerivedImages derive_images(std::string_view bytes, std::string_view mime_type) {
  DerivedImages result;
  if (starts_with(to_lower(std::string{mime_type}), "video/")) {
    result.info.kind = AssetKind::Video;
    return result;
  }
  int width = 0;
  int height = 0;
  int channels = 0;
  unsigned char* decoded = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                                                 static_cast<int>(bytes.size()), &width, &height, &channels, 3);
  if (decoded != nullptr) {
    result.info.width = width;
    result.info.height = height;
    result.info.kind = AssetKind::Image;
    result.thumbnail_jpeg = encode_resized(decoded, width, height, 400, 82);
    result.preview_jpeg = encode_resized(decoded, width, height, 1600, 88);
    stbi_image_free(decoded);
    return result;
  }
  // stb_image has no WebP decoder; fall back to libwebp for thumbnails.
  if (WebPGetInfo(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &width, &height) != 0 &&
      width > 0 && height > 0) {
    std::uint8_t* rgb = WebPDecodeRGB(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), &width, &height);
    if (rgb != nullptr) {
      result.info.width = width;
      result.info.height = height;
      result.info.kind = AssetKind::Image;
      result.thumbnail_jpeg = encode_resized(rgb, width, height, 400, 82);
      result.preview_jpeg = encode_resized(rgb, width, height, 1600, 88);
      WebPFree(rgb);
    }
  }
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
    try {
      result.iso = std::stoi(iso);
    } catch (...) {
      result.iso = 0;
    }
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
  std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 3);
  const double hue = static_cast<double>(seed * 47U % 360U);
  for (std::uint32_t y = 0; y < height; y += 1) {
    for (std::uint32_t x = 0; x < width; x += 1) {
      const double nx = static_cast<double>(x) / static_cast<double>(width);
      const double ny = static_cast<double>(y) / static_cast<double>(height);
      const double distance = std::sqrt((nx - 0.5) * (nx - 0.5) + (ny - 0.5) * (ny - 0.5));
      const double wave = 0.5 + 0.5 * std::sin((nx * 6.0 + ny * 4.0 + static_cast<double>(seed)) * 3.141592653589793);
      const double value = 0.35 + 0.55 * (1.0 - distance) + 0.10 * wave;
      const double saturation = 0.55 + 0.35 * std::sin((nx + ny) * 3.141592653589793);
      unsigned char* rgb = &pixels[(static_cast<std::size_t>(y) * width + x) * 3];
      hsv_to_rgb(hue + 60.0 * distance + 30.0 * wave, std::min(1.0, std::max(0.0, saturation)), std::min(1.0, value), rgb);
    }
  }
  std::string output;
  stbi_write_jpg_to_func(jpeg_writer, &output, static_cast<int>(width), static_cast<int>(height), 3, pixels.data(), 88);
  return output;
}

} // namespace hyperpix
