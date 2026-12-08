#pragma once

/// Internal imagekit types: a file-backed pixel scratch buffer and a decoded
/// RGBA frame. None of this is exported outside the library.

#include <cstddef>
#include <cstdint>
#include <optional>

namespace imagekit {

/// Upper bound on the decoded pixel count. A crafted header can advertise
/// enormous dimensions; this keeps the scratch file (and the decode work)
/// bounded regardless of the payload. 100 MP covers every current phone and
/// camera sensor with margin.
inline constexpr std::int64_t k_max_pixels = 100'000'000;

[[nodiscard]] inline bool within_pixel_budget(std::int32_t width, std::int32_t height) {
  return width > 0 && height > 0 &&
         static_cast<std::int64_t>(width) * static_cast<std::int64_t>(height) <= k_max_pixels;
}

/// A scratch buffer staged in a TMPDIR temp file and accessed through mmap.
///
/// A full-resolution decoded frame (e.g. 4032 x 3024 x 4 bytes = 47 MiB) would
/// dominate the resident set of a small server, so it is placed in a temp file
/// that is unlinked immediately: the mapping keeps the file alive, but the
/// kernel can evict its clean pages like any other file-backed memory.
class DiskBuffer {
public:
  DiskBuffer() = default;
  ~DiskBuffer();
  DiskBuffer(DiskBuffer&& other) noexcept;
  DiskBuffer& operator=(DiskBuffer&& other) noexcept;
  DiskBuffer(const DiskBuffer&) = delete;
  DiskBuffer& operator=(const DiskBuffer&) = delete;

  /// Allocates a zero-length-on-disk buffer of `size` bytes in TMPDIR.
  /// Returns nullopt when TMPDIR is unusable or the mapping fails.
  [[nodiscard]] static std::optional<DiskBuffer> create(std::size_t size);

  [[nodiscard]] std::uint8_t* data() noexcept { return data_; }
  [[nodiscard]] const std::uint8_t* data() const noexcept { return data_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool valid() const noexcept { return data_ != nullptr; }

private:
  void reset() noexcept;

  std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
};

/// A decoded, oriented-agnostic RGBA frame (4 bytes per pixel, row-major,
/// stride = width * 4) backed by a DiskBuffer.
struct Frame {
  DiskBuffer pixels;
  std::int32_t width = 0;
  std::int32_t height = 0;

  [[nodiscard]] bool valid() const { return pixels.valid() && width > 0 && height > 0; }
  [[nodiscard]] const std::uint8_t* data() const noexcept { return pixels.data(); }
};

} // namespace imagekit
