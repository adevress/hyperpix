#pragma once

/// imagekit: the internal image codec toolkit.
///
/// Supported inputs: JPEG, PNG, WebP and HEIC/HEIF (the iPhone formats). Any
/// other format is reported as such and no derivative is produced.
///
/// The toolkit is single-threaded and does no application I/O: the caller hands
/// it the encoded bytes (already resident, e.g. an upload) and receives two
/// lossy-WebP payloads. For large files the caller instead feeds a DecodeSession
/// in bounded chunks (the scan uses 256 KiB), so the encoded picture is never
/// held on the process heap. The full decoded frame is staged in a TMPDIR-backed
/// scratch file instead of the process heap, so a 12 MP picture does not cost
/// 48 MiB of RAM.
///
/// This header is internal to hyperpix: it is not installed and there is no ABI
/// contract (the library is a private build product).

#include <cstdint>
#include <memory>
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

/// Pull-based, single-threaded decode session: the caller feeds the encoded
/// picture in bounded chunks (the scan reads 256 KiB at a time) and imagekit
/// never holds the whole encoded image on the process heap. The bytes are staged
/// in a TMPDIR-backed, immediately-unlinked scratch file that the decoders read
/// through mmap, so the resident cost stays bounded by the chunk and the
/// requested output regardless of the input size.
///
/// Usage: construct with the on-disk size, call feed() for every chunk (in
/// order), then finish() once at end of input. finish() returns the derived
/// images; bytes() exposes the staged input for metadata extraction. The
/// session is move-only and performs no I/O of its own.
class DecodeSession {
public:
  /// `expected_size` is the encoded size reported by the filesystem (0 disables
  /// the session). `mime` is only a hint; the container is detected from the
  /// payload.
  explicit DecodeSession(std::uint64_t expected_size, std::string mime = {}, RenderOptions options = {});
  ~DecodeSession();
  DecodeSession(DecodeSession&&) noexcept;
  DecodeSession& operator=(DecodeSession&&) noexcept;
  DecodeSession(const DecodeSession&) = delete;
  DecodeSession& operator=(const DecodeSession&) = delete;

  /// True when the scratch staging area could be created.
  [[nodiscard]] bool valid() const noexcept;

  /// Appends one chunk. Returns false when the chunk did not fit entirely (the
  /// staged prefix is still usable); feeding after finish() is a no-op.
  bool feed(std::span<const std::uint8_t> chunk);

  /// Ends the input and renders the derivatives. Idempotent.
  [[nodiscard]] DerivedImages finish();

  /// The staged encoded bytes (the prefix actually fed so far).
  [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// Renders a deterministic synthetic picture encoded as WebP, used to seed the
/// demo library and to build test fixtures without an external encoder.
[[nodiscard]] std::string render_demo_image(std::uint32_t width, std::uint32_t height, std::uint32_t seed);

} // namespace imagekit
