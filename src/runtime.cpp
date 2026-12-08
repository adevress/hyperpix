#include "runtime.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <exception>
#include <memory_resource>
#include <string>
#include <utility>

#include <fmt/format.h>

namespace hyperpix {

namespace {

/// Shared state of one async whole-file read (dojio openat/fstat/pread/close).
struct AsyncRead {
  dojio::FileDescriptor fd;
  std::string path;
  std::string data;
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
  UniqueFunction<void(Result<std::string>)> callback;
};

/// Closes the read fd (when still open) on the engine, then runs `then`. `then`
/// is a concrete lambda, so no type erasure is needed for the continuation.
template <typename Then>
void close_then(dojio::RingEngine& engine, dojio::SharedValue<AsyncRead> state, Then then) {
  if (state->fd) {
    const dojio::FileDescriptor fd = state->fd;
    state->fd = dojio::FileDescriptor{};
    engine.submit(dojio::close(fd),
                  [then = std::move(then)](dojio::RingEngine&, dojio::Result<dojio::CloseResult>) mutable { then(); });
  } else {
    then();
  }
}

void fail_read(dojio::RingEngine& engine, dojio::SharedValue<AsyncRead> state, std::string message) {
  UniqueFunction<void(Result<std::string>)> callback = std::move(state->callback);
  close_then(engine, std::move(state), [callback = std::move(callback), message = std::move(message)]() mutable {
    callback(tl::unexpected(std::move(message)));
  });
}

void finish_read(dojio::RingEngine& engine, dojio::SharedValue<AsyncRead> state) {
  UniqueFunction<void(Result<std::string>)> callback = std::move(state->callback);
  std::string data = std::move(state->data);
  close_then(engine, std::move(state), [callback = std::move(callback), data = std::move(data)]() mutable {
    callback(std::move(data));
  });
}

void read_next(dojio::RingEngine& engine, dojio::SharedValue<AsyncRead> state) {
  if (state->offset >= state->size) {
    finish_read(engine, std::move(state));
    return;
  }
  const std::uint64_t remaining = state->size - state->offset;
  const std::uint64_t chunk = std::min<std::uint64_t>(remaining, 1U << 20);
  std::string buffer(static_cast<std::size_t>(chunk), '\0');
  engine.submit(dojio::pread(state->fd, state->offset, std::move(buffer)),
                [state](dojio::RingEngine& ring, dojio::Result<dojio::PreadResult<std::string>> result) mutable {
                  if (!result.has_value()) {
                    std::string message =
                        fmt::format("read {}: {}", state->path, dojio::detail::describe(result.error()));
                    fail_read(ring, std::move(state), std::move(message));
                    return;
                  }
                  if (result->size == 0) {
                    state->size = state->offset; // file shrank: stop here
                    finish_read(ring, std::move(state));
                    return;
                  }
                  state->data.append(result->buffer.data(), static_cast<std::size_t>(result->size));
                  state->offset += result->size;
                  read_next(ring, std::move(state));
                });
}

} // namespace

Runtime::Runtime(dojio::RingEngine& engine) : engine_(engine) {}

Runtime::~Runtime() {
  if (read_op_.value != 0) {
    engine_.cancel(read_op_);
    read_op_ = dojio::k_invalid_operation_id;
  }
  if (wake_read_ >= 0) {
    ::close(wake_read_); // C API boundary
    wake_read_ = -1;
  }
  if (wake_write_ >= 0) {
    ::close(wake_write_); // C API boundary
    wake_write_ = -1;
  }
}

bool Runtime::start() {
  std::array<std::int32_t, 2> fds{-1, -1};
  if (::pipe2(fds.data(), O_NONBLOCK | O_CLOEXEC) != 0) { // C API boundary
    fmt::print(stderr, "hyperpix: pipe2: {}\n", std::strerror(errno));
    return false;
  }
  wake_read_ = fds[0];
  wake_write_ = fds[1];
  return true;
}

void Runtime::arm() { arm_read(); }

void Runtime::disarm() {
  stopping_ = true;
  if (wake_write_ >= 0) {
    const char byte = 'x';
    const ssize_t written = ::write(wake_write_, &byte, 1); // C API boundary
    (void)written; // a full pipe already has a byte ready for the pending read
  }
}

void Runtime::read_file_async(std::string path, UniqueFunction<void(Result<std::string>)> callback) {
  // Runs on the event-loop thread so every dojio operation is submitted there.
  post([this, path = std::move(path), callback = std::move(callback)]() mutable {
    dojio::SharedValue<AsyncRead> state = dojio::SharedValue<AsyncRead>::make(std::pmr::new_delete_resource());
    state->path = std::move(path);
    state->callback = std::move(callback);
    engine_.submit(dojio::open_at(state->path, O_RDONLY | O_CLOEXEC),
                   [state](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> result) mutable {
                     if (!result.has_value()) {
                       std::string message =
                           fmt::format("open {}: {}", state->path, dojio::detail::describe(result.error()));
                       fail_read(ring, std::move(state), std::move(message));
                       return;
                     }
                     state->fd = result->fd;
                     ring.submit(dojio::fstat(state->fd),
                                 [state](dojio::RingEngine& ring2, dojio::Result<dojio::FstatResult> info) mutable {
                                   if (!info.has_value()) {
                                     std::string message = fmt::format("stat {} failed", state->path);
                                     fail_read(ring2, std::move(state), std::move(message));
                                     return;
                                   }
                                   state->size = static_cast<std::uint64_t>(info->st_size);
                                   state->data.clear();
                                   if (state->size > 0) {
                                     state->data.reserve(static_cast<std::size_t>(state->size));
                                   }
                                   read_next(ring2, std::move(state));
                                 });
                   });
  });
}

void Runtime::submit(UniqueFunction<void()> job) {
  try {
    job();
  } catch (const std::exception& error) {
    fmt::print(stderr, "hyperpix job: {}\n", error.what());
  } catch (...) {
    fmt::print(stderr, "hyperpix job: unknown error\n");
  }
}

void Runtime::post(UniqueFunction<void()> completion) {
  completions_.push_back(std::move(completion));
  const char byte = 'x';
  const ssize_t written = ::write(wake_write_, &byte, 1); // C API boundary
  (void)written; // a full pipe is fine: an earlier wakeup will drain the queue
}

void Runtime::arm_read() {
  if (stopping_ || wake_read_ < 0) {
    return;
  }
  std::array<std::uint8_t, 256> buffer{};
  read_op_ = engine_.submit(
      dojio::read(dojio::FileDescriptor{wake_read_}, buffer),
      [this](dojio::RingEngine&, dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result) {
        on_read(std::move(result));
      });
}

void Runtime::drain_completions() {
  // Swap out first: a completion may post another completion, which must wait
  // for the next wakeup instead of running inside this drain.
  std::deque<UniqueFunction<void()>> completions;
  completions.swap(completions_);
  for (auto& completion : completions) {
    if (stopping_) {
      break;
    }
    try {
      completion();
    } catch (const std::exception& error) {
      fmt::print(stderr, "hyperpix completion: {}\n", error.what());
    } catch (...) {
      fmt::print(stderr, "hyperpix completion: unknown error\n");
    }
  }
}

void Runtime::on_read(dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result) {
  read_op_ = dojio::k_invalid_operation_id;
  if (!result.has_value()) {
    if (!stopping_) {
      arm_read();
    }
    return;
  }
  std::array<char, 512> drain{};
  while (::read(wake_read_, drain.data(), drain.size()) > 0) { // C API boundary
  }
  if (stopping_) {
    return; // shutting down: drop queued completions instead of starting work
  }
  drain_completions();
  if (!stopping_) {
    arm_read();
  }
}

} // namespace hyperpix
