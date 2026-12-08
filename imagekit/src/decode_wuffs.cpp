#include "decode.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <wuffs/wuffs-v0.4.c>

namespace imagekit {

namespace {

using ImageDecoder = wuffs_base__image_decoder;

/// Allocates a Wuffs decoder for a JPEG or PNG payload (both are wrapped by the
/// same generic image-decoder vtable). The pointer is malloc'd and released
/// with std::free, exactly like Wuffs' own unique_ptr deleter does.
ImageDecoder* make_decoder(Format format) {
  switch (format) {
  case Format::Jpeg:
    return wuffs_jpeg__decoder__alloc_as__wuffs_base__image_decoder();
  case Format::Png:
    return wuffs_png__decoder__alloc_as__wuffs_base__image_decoder();
  default:
    return nullptr;
  }
}

struct FreeDecoder {
  void operator()(ImageDecoder* decoder) const { std::free(decoder); }
};

/// Runs one full decode into a fresh DiskBuffer with the requested destination
/// pixel format. A Wuffs decoder is single-use for a failed frame, so the
/// caller re-creates it between attempts.
std::optional<Frame> attempt_decode(ImageDecoder* decoder, std::span<const std::uint8_t> bytes,
                                    std::uint32_t pixel_format) {
  wuffs_base__io_buffer source = wuffs_base__ptr_u8__reader(
      const_cast<std::uint8_t*>(bytes.data()), bytes.size(), true); // C API boundary
  wuffs_base__image_config config = wuffs_base__null_image_config();
  wuffs_base__status status = wuffs_base__image_decoder__decode_image_config(decoder, &config, &source);
  if (!wuffs_base__status__is_ok(&status)) {
    return std::nullopt;
  }
  const std::int32_t width = static_cast<std::int32_t>(wuffs_base__pixel_config__width(&config.pixcfg));
  const std::int32_t height = static_cast<std::int32_t>(wuffs_base__pixel_config__height(&config.pixcfg));
  if (!within_pixel_budget(width, height)) {
    return std::nullopt;
  }
  const std::size_t pixel_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
  const wuffs_base__range_ii_u64 workbuf_range = wuffs_base__image_decoder__workbuf_len(decoder);
  std::vector<std::uint8_t> workbuf(static_cast<std::size_t>(workbuf_range.max_incl));

  std::optional<DiskBuffer> buffer = DiskBuffer::create(pixel_bytes);
  if (!buffer.has_value()) {
    return std::nullopt;
  }
  wuffs_base__pixel_config destination_config;
  wuffs_base__pixel_config__set(&destination_config, pixel_format, 0, static_cast<std::uint32_t>(width),
                                static_cast<std::uint32_t>(height));
  wuffs_base__pixel_buffer destination;
  wuffs_base__slice_u8 destination_slice = wuffs_base__make_slice_u8(buffer->data(), buffer->size());
  status = wuffs_base__pixel_buffer__set_from_slice(&destination, &destination_config, destination_slice);
  if (!wuffs_base__status__is_ok(&status)) {
    return std::nullopt;
  }
  wuffs_base__slice_u8 workbuf_slice = wuffs_base__make_slice_u8(workbuf.data(), workbuf.size());
  status = wuffs_base__image_decoder__decode_frame(decoder, &destination, &source, WUFFS_BASE__PIXEL_BLEND__SRC,
                                                   workbuf_slice, nullptr);
  if (!wuffs_base__status__is_ok(&status)) {
    return std::nullopt;
  }

  Frame frame;
  frame.pixels = std::move(*buffer);
  frame.width = width;
  frame.height = height;
  // Wuffs can hand back BGRA; normalise it to RGBA so the downscaler always
  // reads R, G, B, A in that order.
  if (pixel_format == WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL) {
    std::uint8_t* pixels = frame.pixels.data();
    for (std::size_t i = 0; i < pixel_bytes; i += 4) {
      std::swap(pixels[i], pixels[i + 2]);
    }
  }
  return frame;
}

} // namespace

std::optional<Frame> decode_wuffs(std::span<const std::uint8_t> bytes, Format format) {
  if (bytes.empty()) {
    return std::nullopt;
  }
  // Wuffs builds may restrict the destination pixel formats they swizzle to;
  // try the two RGB(A) layouts we can consume and stop at the first success.
  for (const std::uint32_t pixel_format :
       {WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL}) {
    std::unique_ptr<ImageDecoder, FreeDecoder> decoder{make_decoder(format)};
    if (!decoder) {
      return std::nullopt;
    }
    if (std::optional<Frame> frame = attempt_decode(decoder.get(), bytes, pixel_format)) {
      return frame;
    }
  }
  return std::nullopt;
}

} // namespace imagekit
