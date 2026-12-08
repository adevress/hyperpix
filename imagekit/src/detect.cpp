#include "imagekit/imagekit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace imagekit {

namespace {

bool starts_with(std::span<const std::uint8_t> bytes, std::string_view magic) {
  if (bytes.size() < magic.size()) {
    return false;
  }
  for (std::size_t i = 0; i < magic.size(); i += 1) {
    if (bytes[i] != static_cast<std::uint8_t>(magic[i])) {
      return false;
    }
  }
  return true;
}

/// True for the brands Apple (and compatible) writes for HEIC/HEIF still images.
bool is_heif_brand(std::string_view brand) {
  static constexpr std::array<std::string_view, 12> k_brands = {
      "heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs",
      "mif1", "msf1", "heif", "heis",
  };
  return std::find(k_brands.begin(), k_brands.end(), brand) != k_brands.end();
}

} // namespace

Format detect_format(std::span<const std::uint8_t> bytes, std::string_view mime) {
  if (bytes.size() >= 12 && starts_with(bytes, "\xFF\xD8\xFF")) {
    return Format::Jpeg;
  }
  if (starts_with(bytes, "\x89PNG\r\n\x1a\n")) {
    return Format::Png;
  }
  if (bytes.size() >= 12 && starts_with(bytes, "RIFF") && bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' &&
      bytes[11] == 'P') {
    return Format::Webp;
  }
  if (bytes.size() >= 12 && bytes[4] == 'f' && bytes[5] == 't' && bytes[6] == 'y' && bytes[7] == 'p') {
    const std::string_view brand{reinterpret_cast<const char*>(bytes.data() + 8), 4}; // C API boundary
    if (is_heif_brand(brand)) {
      return Format::Heic;
    }
  }
  // The MIME hint never overrides the magic, but an empty/unknown payload with a
  // matching hint is still worth attempting.
  const std::string mime_lower = [&] {
    std::string out{mime};
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
  }();
  if (mime_lower == "image/jpeg" || mime_lower == "image/jpg") {
    return Format::Jpeg;
  }
  if (mime_lower == "image/png") {
    return Format::Png;
  }
  if (mime_lower == "image/webp") {
    return Format::Webp;
  }
  if (mime_lower == "image/heic" || mime_lower == "image/heif" || mime_lower == "image/heic-sequence" ||
      mime_lower == "image/heif-sequence") {
    return Format::Heic;
  }
  return Format::Unknown;
}

bool is_supported(Format format) {
  switch (format) {
  case Format::Jpeg:
  case Format::Png:
  case Format::Webp:
  case Format::Heic:
    return true;
  default:
    return false;
  }
}

bool is_video(std::string_view mime) {
  return mime.size() >= 6 && mime.substr(0, 6) == "video/";
}

} // namespace imagekit
