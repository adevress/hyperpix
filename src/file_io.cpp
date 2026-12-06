#include "file_io.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include <fmt/format.h>

namespace hyperpix {

Result<std::string> read_file(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC); // C API boundary
  if (fd < 0) {
    return tl::unexpected(fmt::format("open {}: {}", path, std::strerror(errno)));
  }
  struct stat info {};
  if (::fstat(fd, &info) != 0) { // C API boundary
    const std::string error = std::strerror(errno);
    ::close(fd); // C API boundary
    return tl::unexpected(fmt::format("stat {}: {}", path, error));
  }
  std::string data(static_cast<std::size_t>(info.st_size), '\0');
  std::uint64_t total = 0;
  while (total < data.size()) {
    const ssize_t read = ::read(fd, data.data() + total, data.size() - total); // C API boundary
    if (read < 0) {
      if (errno == EINTR) {
        continue;
      }
      const std::string error = std::strerror(errno);
      ::close(fd); // C API boundary
      return tl::unexpected(fmt::format("read {}: {}", path, error));
    }
    if (read == 0) {
      break;
    }
    total += static_cast<std::uint64_t>(read);
  }
  data.resize(total);
  ::close(fd); // C API boundary
  return data;
}

VoidResult write_file(const std::string& path, std::string_view data) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); // C API boundary
  if (fd < 0) {
    return tl::unexpected(fmt::format("open {}: {}", path, std::strerror(errno)));
  }
  std::uint64_t total = 0;
  while (total < data.size()) {
    const ssize_t written = ::write(fd, data.data() + total, data.size() - total); // C API boundary
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      const std::string error = std::strerror(errno);
      ::close(fd); // C API boundary
      return tl::unexpected(fmt::format("write {}: {}", path, error));
    }
    total += static_cast<std::uint64_t>(written);
  }
  ::close(fd); // C API boundary
  return {};
}

} // namespace hyperpix
