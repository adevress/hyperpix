#include "frame.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace imagekit {

namespace {

/// TMPDIR when set and non-empty, "/tmp" otherwise.
std::string temp_directory() {
  const char* value = std::getenv("TMPDIR"); // C API boundary
  if (value != nullptr && *value != '\0') {
    return value;
  }
  return "/tmp";
}

} // namespace

DiskBuffer::~DiskBuffer() { reset(); }

DiskBuffer::DiskBuffer(DiskBuffer&& other) noexcept : data_(other.data_), size_(other.size_) {
  other.data_ = nullptr;
  other.size_ = 0;
}

DiskBuffer& DiskBuffer::operator=(DiskBuffer&& other) noexcept {
  if (this != &other) {
    reset();
    data_ = other.data_;
    size_ = other.size_;
    other.data_ = nullptr;
    other.size_ = 0;
  }
  return *this;
}

void DiskBuffer::reset() noexcept {
  if (data_ != nullptr) {
    ::munmap(data_, size_); // C API boundary
    data_ = nullptr;
  }
  size_ = 0;
}

std::optional<DiskBuffer> DiskBuffer::create(std::size_t size) {
  if (size == 0) {
    return std::nullopt;
  }
  std::string path = temp_directory() + "/imagekit-XXXXXX";
  const int fd = ::mkstemp(path.data()); // C API boundary
  if (fd < 0) {
    return std::nullopt;
  }
  // Unlink at once: the open descriptor (and the later mapping) keeps the file
  // alive, but nothing is left behind if the process dies.
  (void)::unlink(path.c_str()); // C API boundary
  if (::ftruncate(fd, static_cast<off_t>(size)) != 0) { // C API boundary
    ::close(fd);                                        // C API boundary
    return std::nullopt;
  }
  void* mapping = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); // C API boundary
  ::close(fd);                                                                      // C API boundary
  if (mapping == MAP_FAILED) {
    return std::nullopt;
  }
  DiskBuffer buffer;
  buffer.data_ = static_cast<std::uint8_t*>(mapping);
  buffer.size_ = size;
  return buffer;
}

} // namespace imagekit
