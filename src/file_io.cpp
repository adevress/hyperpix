#include "file_io.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <memory_resource>
#include <string>

#include <dojio/dojio.hpp>
#include <fmt/format.h>

namespace hyperpix {

namespace {

// ---------------------------------------------------------------------------
// dojio-backed whole-file I/O.
//
// Every load/save goes through io_uring (dojio). Worker threads use a private,
// per-thread ring driven to completion with process(Batch); the event-loop
// thread keeps its own engine for Runtime::read_file_async. If io_uring is
// unavailable (e.g. a restricted sandbox) the helpers fall back to the POSIX C
// API so the process still works.
// ---------------------------------------------------------------------------

dojio::RingEngine* worker_engine() {
  thread_local std::unique_ptr<dojio::RingEngine> engine = [] {
    auto created = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 64});
    if (!created.has_value()) {
      return std::unique_ptr<dojio::RingEngine>{};
    }
    return std::move(*created);
  }();
  return engine.get();
}

struct IoState {
  bool done = false;
  bool failed = false;
  std::string error;
  std::string data;
  std::uint64_t size = 0;
};

void close_and_finish(dojio::RingEngine& engine, dojio::SharedValue<IoState> state, dojio::FileDescriptor fd) {
  engine.submit(dojio::close(fd), [state](dojio::RingEngine&, dojio::Result<dojio::CloseResult>) { state->done = true; });
}

void finish_with_error(dojio::RingEngine& engine, dojio::SharedValue<IoState> state, dojio::FileDescriptor fd,
                       std::string message) {
  state->failed = true;
  state->error = std::move(message);
  close_and_finish(engine, std::move(state), fd);
}

void read_chunks(dojio::RingEngine& engine, dojio::SharedValue<IoState> state, dojio::FileDescriptor fd) {
  const std::uint64_t offset = state->data.size();
  if (offset >= state->size) {
    close_and_finish(engine, std::move(state), fd);
    return;
  }
  const std::uint64_t chunk = std::min<std::uint64_t>(state->size - offset, 1U << 20);
  std::string buffer(static_cast<std::size_t>(chunk), '\0');
  engine.submit(dojio::pread(fd, offset, std::move(buffer)),
                [state, fd](dojio::RingEngine& ring, dojio::Result<dojio::PreadResult<std::string>> result) {
                  if (!result.has_value()) {
                    finish_with_error(ring, std::move(state), fd, "read failed");
                    return;
                  }
                  if (result->size == 0) {
                    state->size = state->data.size(); // file shrank: stop here
                    close_and_finish(ring, std::move(state), fd);
                    return;
                  }
                  state->data.append(result->buffer.data(), static_cast<std::size_t>(result->size));
                  read_chunks(ring, std::move(state), fd);
                });
}

void write_chunks(dojio::RingEngine& engine, dojio::SharedValue<IoState> state, dojio::FileDescriptor fd,
                  std::shared_ptr<const std::string> payload, std::uint64_t offset) {
  if (offset >= payload->size()) {
    close_and_finish(engine, std::move(state), fd);
    return;
  }
  const std::uint64_t chunk = std::min<std::uint64_t>(payload->size() - offset, 1U << 20);
  std::string buffer = payload->substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(chunk));
  engine.submit(dojio::pwrite(fd, offset, std::move(buffer)),
                [state, fd, payload, offset](dojio::RingEngine& ring,
                                             dojio::Result<dojio::PwriteResult<std::string>> result) {
                  if (!result.has_value() || result->size == 0) {
                    finish_with_error(ring, std::move(state), fd, "write failed");
                    return;
                  }
                  write_chunks(ring, std::move(state), fd, payload, offset + result->size);
                });
}

Result<std::string> read_file_dojio(const std::string& path) {
  dojio::RingEngine* engine = worker_engine();
  if (engine == nullptr) {
    return tl::unexpected(std::string{"io_uring unavailable"});
  }
  dojio::SharedValue<IoState> state = dojio::SharedValue<IoState>::make(std::pmr::new_delete_resource());
  engine->submit(dojio::open_at(path, O_RDONLY | O_CLOEXEC),
                 [state, path](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) {
                   if (!opened.has_value()) {
                     state->failed = true;
                     state->error = fmt::format("open {}: {}", path, dojio::detail::describe(opened.error()));
                     state->done = true;
                     return;
                   }
                   const dojio::FileDescriptor fd = opened->fd;
                   ring.submit(dojio::fstat(fd),
                               [state, fd, path](dojio::RingEngine& ring2, dojio::Result<dojio::FstatResult> info) {
                                 if (!info.has_value()) {
                                   finish_with_error(ring2, std::move(state), fd, fmt::format("stat {} failed", path));
                                   return;
                                 }
                                 state->size = static_cast<std::uint64_t>(info->st_size);
                                 read_chunks(ring2, std::move(state), fd);
                               });
                 });
  engine->process(dojio::RingEngine::ProcessMode::Batch);
  if (state->failed) {
    return tl::unexpected(state->error);
  }
  if (!state->done) {
    return tl::unexpected(fmt::format("read {}: io_uring did not complete", path));
  }
  return std::move(state->data);
}

VoidResult write_file_dojio(const std::string& path, std::string_view data) {
  dojio::RingEngine* engine = worker_engine();
  if (engine == nullptr) {
    return tl::unexpected(std::string{"io_uring unavailable"});
  }
  auto payload = std::make_shared<const std::string>(data);
  dojio::SharedValue<IoState> state = dojio::SharedValue<IoState>::make(std::pmr::new_delete_resource());
  engine->submit(dojio::open_at(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644),
                 [state, path, payload](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) {
                   if (!opened.has_value()) {
                     state->failed = true;
                     state->error = fmt::format("open {}: {}", path, dojio::detail::describe(opened.error()));
                     state->done = true;
                     return;
                   }
                   write_chunks(ring, std::move(state), opened->fd, payload, 0);
                 });
  engine->process(dojio::RingEngine::ProcessMode::Batch);
  if (state->failed) {
    return tl::unexpected(state->error);
  }
  if (!state->done) {
    return tl::unexpected(fmt::format("write {}: io_uring did not complete", path));
  }
  return {};
}

// ---------------------------------------------------------------------------
// POSIX fallback (used only when io_uring cannot be created).
// ---------------------------------------------------------------------------

Result<std::string> read_file_posix(const std::string& path) {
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

VoidResult write_file_posix(const std::string& path, std::string_view data) {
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

} // namespace

Result<std::string> read_file(const std::string& path) {
  if (worker_engine() != nullptr) {
    return read_file_dojio(path);
  }
  return read_file_posix(path);
}

VoidResult write_file(const std::string& path, std::string_view data) {
  if (worker_engine() != nullptr) {
    return write_file_dojio(path, data);
  }
  return write_file_posix(path, data);
}

} // namespace hyperpix
