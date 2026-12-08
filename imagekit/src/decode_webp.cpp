#include "decode.hpp"
#include "frame.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include <webp/decode.h>

namespace imagekit {

std::optional<Frame> decode_webp(std::span<const std::uint8_t> bytes) {
  if (bytes.empty()) {
    return std::nullopt;
  }
  int width = 0;
  int height = 0;
  if (WebPGetInfo(bytes.data(), bytes.size(), &width, &height) == 0 ||
      !within_pixel_budget(static_cast<std::int32_t>(width), static_cast<std::int32_t>(height))) {
    return std::nullopt;
  }
  const std::size_t pixel_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
  std::optional<DiskBuffer> buffer = DiskBuffer::create(pixel_bytes);
  if (!buffer.has_value()) {
    return std::nullopt;
  }
  // Decode straight into the file-backed buffer: the opaque pixels never live
  // on the process heap.
  if (WebPDecodeRGBAInto(bytes.data(), bytes.size(), buffer->data(), buffer->size(), width * 4) == nullptr) {
    return std::nullopt;
  }
  Frame frame;
  frame.pixels = std::move(*buffer);
  frame.width = width;
  frame.height = height;
  return frame;
}

} // namespace imagekit
