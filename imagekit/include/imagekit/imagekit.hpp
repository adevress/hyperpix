#pragma once

/// imagekit: the internal image codec toolkit.
///
/// Supported inputs: JPEG, PNG, WebP and HEIC/HEIF (the iPhone formats). Any
/// other format is reported as such and no derivative is produced.
///
/// The toolkit is single-threaded and does no application I/O: the caller hands
/// it the encoded bytes (already resident, e.g. an upload) and receives two
/// lossy-WebP payloads. The full decoded frame is staged in a TMPDIR-backed
/// scratch file instead of the process heap, so a 12 MP picture does not cost
/// 48 MiB of RAM.
///
/// This header is internal to hyperpix: it is not installed and there is no ABI
/// contract (the library is a private build product).

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace imagekit {

/// Classification of the input, mirroring hyperpix's asset kinds.
enum class ImageKind : std::uint8_t {
  Other = 0,
  Image = 1,
  Video = 2,
};

/// Container detected from the payload itself (never trusted from the name).
enum class Format : std::uint8_t {
  Unknown = 0,
  Jpeg,
  Png,
  Webp,
  Heic,
};

struct ImageInfo {
  std::int32_t width = 0;
  std::int32_t height = 0;
  ImageKind kind = ImageKind::Other;
};

struct DerivedImages {
  ImageInfo info;
  std::string thumbnail_webp;
  std::string preview_webp;

  [[nodiscard]] bool ok() const { return !thumbnail_webp.empty() && !preview_webp.empty(); }
};

/// Output shape. The defaults match the historical libvips-derived sizes
/// (400 px thumbnail, 1600 px preview) with a WebP lossy quality close to the
/// old JPEG quality.
struct RenderOptions {
  std::int32_t thumbnail_max = 400;
  std::int32_t preview_max = 1600;
  std::int32_t thumbnail_quality = 80;
  std::int32_t preview_quality = 85;
  /// libwebp compression effort (0 fastest, 6 slowest).
  std::int32_t method = 4;
};

/// Detects the container from the magic bytes; `mime` is only a fallback hint.
[[nodiscard]] Format detect_format(std::span<const std::uint8_t> bytes, std::string_view mime = {});

/// True when imagekit renders derivatives for this container.
[[nodiscard]] bool is_supported(Format format);

/// True when `mime` names a video container (assets kept as-is, no derivative).
[[nodiscard]] bool is_video(std::string_view mime);

/// Extracts the orientation (EXIF value 1..8; 1 = upright) from the payload.
/// Returns 1 when the payload carries no orientation tag.
[[nodiscard]] std::uint8_t read_orientation(std::span<const std::uint8_t> bytes, Format format);

/// Decodes the picture, reports its (orientation-corrected) dimensions and
/// renders a thumbnail and a preview as lossy WebP. Unsupported or undecodable
/// inputs yield empty payloads and a zero dimension (`info.kind` may still be
/// set). Never loads the full decoded frame into process memory.
[[nodiscard]] DerivedImages derive_images(std::span<const std::uint8_t> bytes, std::string_view mime = {},
                                          RenderOptions options = {});

/// Renders a deterministic synthetic picture encoded as WebP, used to seed the
/// demo library and to build test fixtures without an external encoder.
[[nodiscard]] std::string render_demo_image(std::uint32_t width, std::uint32_t height, std::uint32_t seed);

} // namespace imagekit
