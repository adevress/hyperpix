#include "decode.hpp"
#include "frame.hpp"
#include "imagekit/imagekit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace imagekit {

namespace {

std::uint16_t read_be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
std::uint32_t read_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}
std::uint16_t read_le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8));
}
std::uint32_t read_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

/// Reads the EXIF Orientation tag (0x0112) from a TIFF/EXIF block. Returns
/// 1 (upright) when the block is malformed or has no such tag.
std::uint8_t tiff_orientation(std::span<const std::uint8_t> tiff) {
  if (tiff.size() < 8) {
    return 1;
  }
  const bool little = tiff[0] == 'I' && tiff[1] == 'I';
  const bool big = tiff[0] == 'M' && tiff[1] == 'M';
  if (!little && !big) {
    return 1;
  }
  auto u16 = [little](const std::uint8_t* p) { return little ? read_le16(p) : read_be16(p); };
  auto u32 = [little](const std::uint8_t* p) { return little ? read_le32(p) : read_be32(p); };
  if (u16(&tiff[2]) != 0x002A) {
    return 1;
  }
  const std::uint32_t ifd = u32(&tiff[4]);
  if (ifd + 2 > tiff.size()) {
    return 1;
  }
  const std::uint16_t count = u16(&tiff[ifd]);
  for (std::uint16_t i = 0; i < count; i += 1) {
    const std::size_t entry = static_cast<std::size_t>(ifd) + 2 + static_cast<std::size_t>(i) * 12;
    if (entry + 12 > tiff.size()) {
      return 1;
    }
    if (u16(&tiff[entry]) == 0x0112) {
      const std::uint16_t value = u16(&tiff[entry + 8]);
      return value >= 1 && value <= 8 ? static_cast<std::uint8_t>(value) : 1;
    }
  }
  return 1;
}

std::uint8_t jpeg_orientation(std::span<const std::uint8_t> bytes) {
  std::size_t i = 2;
  while (i + 4 <= bytes.size()) {
    if (bytes[i] != 0xFF) {
      break;
    }
    const std::uint8_t marker = bytes[i + 1];
    if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) { // standalone markers
      i += 2;
      continue;
    }
    if (marker == 0xDA || marker == 0xD9) {
      break; // start of scan: no more metadata segments
    }
    const std::uint16_t length = read_be16(&bytes[i + 2]);
    if (length < 2 || i + 2 + length > bytes.size()) {
      break;
    }
    if (marker == 0xE1 && length >= 8 && bytes[i + 4] == 'E' && bytes[i + 5] == 'x' && bytes[i + 6] == 'i' &&
        bytes[i + 7] == 'f' && bytes[i + 8] == '\0' && bytes[i + 9] == '\0') {
      return tiff_orientation(bytes.subspan(i + 10, length - 8));
    }
    i += 2 + length;
  }
  return 1;
}

std::uint8_t png_orientation(std::span<const std::uint8_t> bytes) {
  std::size_t i = 8;
  while (i + 8 <= bytes.size()) {
    const std::uint32_t length = read_be32(&bytes[i]);
    if (i + 12 + length > bytes.size()) {
      break;
    }
    if (bytes[i + 4] == 'e' && bytes[i + 5] == 'X' && bytes[i + 6] == 'I' && bytes[i + 7] == 'f') {
      return tiff_orientation(bytes.subspan(i + 8, length));
    }
    if (bytes[i + 4] == 'I' && bytes[i + 5] == 'E' && bytes[i + 6] == 'N' && bytes[i + 7] == 'D') {
      break;
    }
    i += 12 + length;
  }
  return 1;
}

std::uint8_t webp_orientation(std::span<const std::uint8_t> bytes) {
  std::size_t i = 12; // "RIFF" + size + "WEBP"
  while (i + 8 <= bytes.size()) {
    const std::uint32_t length = read_le32(&bytes[i + 4]);
    if (i + 8 + length > bytes.size()) {
      break;
    }
    if (bytes[i] == 'E' && bytes[i + 1] == 'X' && bytes[i + 2] == 'I' && bytes[i + 3] == 'F') {
      std::span<const std::uint8_t> block = bytes.subspan(i + 8, length);
      if (block.size() >= 6 && block[0] == 'E' && block[1] == 'x' && block[2] == 'i' && block[3] == 'f') {
        block = block.subspan(6);
      }
      return tiff_orientation(block);
    }
    i += 8 + length + (length & 1U); // chunks are padded to an even size
  }
  return 1;
}

} // namespace

std::uint8_t read_orientation(std::span<const std::uint8_t> bytes, Format format) {
  switch (format) {
  case Format::Jpeg:
    return jpeg_orientation(bytes);
  case Format::Png:
    return png_orientation(bytes);
  case Format::Webp:
    return webp_orientation(bytes);
  case Format::Heic:
    return heic_orientation(bytes);
  default:
    return 1;
  }
}

} // namespace imagekit
