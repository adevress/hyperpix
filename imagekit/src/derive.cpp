#include "imagekit/imagekit.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "decode.hpp"
#include "downscale.hpp"
#include "encode_webp.hpp"
#include "frame.hpp"

namespace imagekit {

namespace {

std::string to_lower(std::string_view text) {
  std::string out{text};
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::optional<Frame> decode_any(std::span<const std::uint8_t> bytes, Format format) {
  switch (format) {
  case Format::Jpeg:
  case Format::Png:
    return decode_wuffs(bytes, format);
  case Format::Webp:
    return decode_webp(bytes);
  case Format::Heic:
    return decode_heic(bytes);
  default:
    return std::nullopt;
  }
}

/// Renders one derivative (thumbnail or preview): downscale in the source
/// orientation, re-orient the small buffer, then encode it as lossy WebP.
bool render_one(const Frame& frame, int orientation, std::int32_t max_dimension, std::int32_t quality,
                std::int32_t method, std::string& output, std::int32_t& out_width, std::int32_t& out_height) {
  const bool swaps = orientation >= 5;
  const std::int32_t oriented_width = swaps ? frame.height : frame.width;
  const std::int32_t oriented_height = swaps ? frame.width : frame.height;
  const double scale = std::min(1.0, static_cast<double>(max_dimension) /
                                         static_cast<double>(std::max(oriented_width, oriented_height)));
  std::int32_t target_oriented_width = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(static_cast<double>(oriented_width) * scale)));
  std::int32_t target_oriented_height = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(static_cast<double>(oriented_height) * scale)));
  // The downscaler has no notion of orientation: it fills the un-rotated box,
  // which orient_rgb() then turns into the final (possibly swapped) dimensions.
  const std::int32_t downscale_width = swaps ? target_oriented_height : target_oriented_width;
  const std::int32_t downscale_height = swaps ? target_oriented_width : target_oriented_height;
  std::string rgb = downscale_rgba_to_rgb(frame.data(), frame.width, frame.height, downscale_width,
                                          downscale_height);
  if (rgb.empty()) {
    return false;
  }
  std::int32_t width = downscale_width;
  std::int32_t height = downscale_height;
  if (orientation != 1) {
    rgb = orient_rgb(std::move(rgb), width, height, orientation);
  }
  output = encode_webp_rgb(reinterpret_cast<const std::uint8_t*>(rgb.data()), width, height, quality, method);
  out_width = width;
  out_height = height;
  return !output.empty();
}

} // namespace

DerivedImages derive_images(std::span<const std::uint8_t> bytes, std::string_view mime, RenderOptions options) {
  DerivedImages result;
  const std::string mime_lower = to_lower(mime);
  if (is_video(mime_lower)) {
    result.info.kind = ImageKind::Video;
    return result;
  }
  if (bytes.empty()) {
    return result;
  }
  const Format format = detect_format(bytes, mime_lower);
  if (!is_supported(format)) {
    return result;
  }
  const std::optional<Frame> frame = decode_any(bytes, format);
  if (!frame.has_value() || !frame->valid()) {
    return result;
  }
  const int orientation = read_orientation(bytes, format);
  const bool swaps = orientation >= 5;
  result.info.kind = ImageKind::Image;
  result.info.width = swaps ? frame->height : frame->width;
  result.info.height = swaps ? frame->width : frame->height;
  std::int32_t width = 0;
  std::int32_t height = 0;
  if (!render_one(*frame, orientation, options.preview_max, options.preview_quality, options.method,
                  result.preview_webp, width, height) ||
      !render_one(*frame, orientation, options.thumbnail_max, options.thumbnail_quality, options.method,
                  result.thumbnail_webp, width, height)) {
    result.info = {};
    result.thumbnail_webp.clear();
    result.preview_webp.clear();
  }
  return result;
}

} // namespace imagekit
