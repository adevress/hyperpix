#include "encode_webp.hpp"

#include <cstddef>
#include <string>

#include <webp/encode.h>

namespace imagekit {

std::string encode_webp_rgb(const std::uint8_t* rgb, std::int32_t width, std::int32_t height,
                            std::int32_t quality, std::int32_t method) {
  if (rgb == nullptr || width <= 0 || height <= 0) {
    return {};
  }
  WebPConfig config;
  if (WebPConfigInit(&config) == 0) {
    return {};
  }
  config.quality = static_cast<float>(quality);
  config.method = method;
  config.lossless = 0;
  // Near-lossless off, default filtering: a good size/quality trade-off for a
  // photo thumbnail.
  config.alpha_quality = 100;

  WebPPicture picture;
  if (WebPPictureInit(&picture) == 0) {
    return {};
  }
  picture.use_argb = 1;
  picture.width = width;
  picture.height = height;
  if (WebPPictureImportRGB(&picture, rgb, width * 3) == 0) {
    WebPPictureFree(&picture);
    return {};
  }

  WebPMemoryWriter writer;
  WebPMemoryWriterInit(&writer);
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &writer;

  std::string output;
  if (WebPEncode(&config, &picture) != 0) {
    output.assign(reinterpret_cast<const char*>(writer.mem), writer.size); // C API boundary
  }
  WebPMemoryWriterClear(&writer);
  WebPPictureFree(&picture);
  return output;
}

} // namespace imagekit
