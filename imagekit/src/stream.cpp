#include "imagekit/imagekit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "frame.hpp"

namespace imagekit {

/// Staging state of a decode session. The encoded picture lives in a
/// file-backed DiskBuffer (a TMPDIR temp file mapped read-only), so the process
/// heap only ever holds the chunk the caller is feeding.
struct DecodeSession::Impl {
  Impl(std::uint64_t expected_size, std::string mime_type, RenderOptions render_options)
      : capacity(expected_size), mime(std::move(mime_type)), options(render_options) {
    if (capacity > 0) {
      buffer = DiskBuffer::create(static_cast<std::size_t>(capacity));
    }
  }

  [[nodiscard]] bool valid() const { return buffer.has_value() && buffer->valid(); }

  std::optional<DiskBuffer> buffer;
  std::uint64_t capacity = 0;
  std::uint64_t written = 0;
  bool finished = false;
  std::string mime;
  RenderOptions options;
  DerivedImages result;
};

DecodeSession::DecodeSession(std::uint64_t expected_size, std::string mime, RenderOptions options)
    : impl_(std::make_unique<Impl>(expected_size, std::move(mime), options)) {}

DecodeSession::~DecodeSession() = default;
DecodeSession::DecodeSession(DecodeSession&&) noexcept = default;
DecodeSession& DecodeSession::operator=(DecodeSession&&) noexcept = default;

bool DecodeSession::valid() const noexcept { return impl_ != nullptr && impl_->valid(); }

bool DecodeSession::feed(std::span<const std::uint8_t> chunk) {
  if (impl_ == nullptr || impl_->finished || !impl_->valid()) {
    return false;
  }
  const std::uint64_t room = impl_->capacity - impl_->written;
  const std::size_t copy = static_cast<std::size_t>(std::min<std::uint64_t>(room, chunk.size()));
  if (copy > 0) {
    std::copy_n(chunk.data(), copy, impl_->buffer->data() + impl_->written);
    impl_->written += copy;
  }
  return copy == chunk.size();
}

DerivedImages DecodeSession::finish() {
  if (impl_ == nullptr) {
    return {};
  }
  if (impl_->finished) {
    return impl_->result;
  }
  impl_->finished = true;
  if (impl_->valid() && impl_->written > 0) {
    impl_->result = derive_images(bytes(), impl_->mime, impl_->options);
  }
  return impl_->result;
}

std::span<const std::uint8_t> DecodeSession::bytes() const noexcept {
  if (impl_ == nullptr || !impl_->valid() || impl_->written == 0) {
    return {};
  }
  return std::span<const std::uint8_t>(impl_->buffer->data(), static_cast<std::size_t>(impl_->written));
}

} // namespace imagekit
