#include "runtime.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <exception>
#include <memory>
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
  std::function<void(Result<std::string>)> callback;
  std::function<void()> advance;
};

} // namespace

Runtime::Runtime(dojio::RingEngine& engine, std::uint32_t threads)
    : engine_(engine), thread_count_(threads == 0 ? 1 : threads) {}

Runtime::~Runtime() {
  stopping_.store(true);
  cv_.notify_all();
  for (auto& thread : threads_) {
    if (thread.joinable()) {
      thread.join();
    }
  }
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
  for (std::uint32_t i = 0; i < thread_count_; i += 1) {
    threads_.emplace_back([this] { worker_loop(); });
  }
  return true;
}

void Runtime::arm() { arm_read(); }

void Runtime::disarm() {
  stopping_.store(true);
  if (wake_write_ >= 0) {
    const char byte = 'x';
    const ssize_t written = ::write(wake_write_, &byte, 1); // C API boundary
    (void)written; // a full pipe already has a byte ready for the pending read
  }
}

void Runtime::read_file_async(std::string path, std::function<void(Result<std::string>)> callback) {
  // Runs on the event-loop thread so every dojio operation is submitted there.
  post([this, path = std::move(path), callback = std::move(callback)]() mutable {
    auto state = std::make_shared<AsyncRead>();
    state->path = std::move(path);
    state->callback = std::move(callback);

    auto close_then = [this, state](std::function<void()> then) {
      if (state->fd) {
        const auto fd = state->fd;
        state->fd = dojio::FileDescriptor{};
        engine_.submit(dojio::close(fd),
                       [then = std::move(then)](dojio::RingEngine&, dojio::Result<dojio::CloseResult>) mutable { then(); });
      } else {
        then();
      }
    };
    auto fail = [close_then, state](std::string message) mutable {
      auto callback = state->callback;
      close_then([callback, message = std::move(message)]() mutable { callback(tl::unexpected(std::move(message))); });
    };
    auto finish = [close_then, state]() mutable {
      auto callback = state->callback;
      auto data = std::move(state->data);
      close_then([callback, data = std::move(data)]() mutable { callback(std::move(data)); });
    };

    // Reads the file in 1 MiB chunks until the stat size is reached (or EOF).
    state->advance = [this, state, fail, finish]() mutable {
      if (state->offset >= state->size) {
        finish();
        return;
      }
      const std::uint64_t remaining = state->size - state->offset;
      const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, 1U << 20));
      std::string buffer(chunk, '\0');
      engine_.submit(dojio::pread(state->fd, state->offset, std::move(buffer)),
                     [this, state, fail, finish](dojio::RingEngine&,
                                                 dojio::Result<dojio::PreadResult<std::string>> r) mutable {
                       if (!r.has_value()) {
                         fail(fmt::format("read {}: {}", state->path, dojio::detail::describe(r.error())));
                         return;
                       }
                       if (r->size == 0) {
                         state->size = state->offset; // file shrank: stop here
                         finish();
                         return;
                       }
                       state->data.append(r->buffer.data(), static_cast<std::size_t>(r->size));
                       state->offset += r->size;
                       state->advance();
                     });
    };

    engine_.submit(dojio::open_at(state->path, O_RDONLY | O_CLOEXEC),
                   [this, state, fail](dojio::RingEngine&, dojio::Result<dojio::OpenAtResult> r) mutable {
                     if (!r.has_value()) {
                       fail(fmt::format("open {}: {}", state->path, dojio::detail::describe(r.error())));
                       return;
                     }
                     state->fd = r->fd;
                     engine_.submit(dojio::fstat(state->fd),
                                    [this, state, fail](dojio::RingEngine&,
                                                        dojio::Result<dojio::FstatResult> st) mutable {
                                      if (!st.has_value()) {
                                        fail(fmt::format("stat {} failed", state->path));
                                        return;
                                      }
                                      state->size = static_cast<std::uint64_t>(st->st_size);
                                      state->data.clear();
                                      if (state->size > 0) {
                                        state->data.reserve(static_cast<std::size_t>(state->size));
                                      }
                                      state->advance();
                                    });
                   });
  });
}

void Runtime::submit(std::function<void()> job) {
  {
    std::lock_guard lock{mutex_};
    jobs_.push_back(std::move(job));
  }
  cv_.notify_one();
}

void Runtime::post(std::function<void()> completion) {
  {
    std::lock_guard lock{mutex_};
    completions_.push_back(std::move(completion));
  }
  const char byte = 'x';
  const ssize_t written = ::write(wake_write_, &byte, 1); // C API boundary
  (void)written; // a full pipe is fine: an earlier wakeup will drain the queue
}

void Runtime::worker_loop() {
  for (;;) {
    std::function<void()> job;
    {
      std::unique_lock lock{mutex_};
      cv_.wait(lock, [this] { return stopping_.load() || !jobs_.empty(); });
      if (stopping_.load() && jobs_.empty()) {
        return;
      }
      job = std::move(jobs_.front());
      jobs_.pop_front();
    }
    try {
      job();
    } catch (const std::exception& error) {
      fmt::print(stderr, "hyperpix worker: {}\n", error.what());
    } catch (...) {
      fmt::print(stderr, "hyperpix worker: unknown error\n");
    }
  }
}

void Runtime::arm_read() {
  if (stopping_.load() || wake_read_ < 0) {
    return;
  }
  std::array<std::uint8_t, 256> buffer{};
  read_op_ = engine_.submit(dojio::read(dojio::FileDescriptor{wake_read_}, buffer),
                            [this](dojio::RingEngine&, dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result) {
                              on_read(std::move(result));
                            });
}

void Runtime::on_read(dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result) {
  read_op_ = dojio::k_invalid_operation_id;
  if (!result.has_value()) {
    if (!stopping_.load()) {
      arm_read();
    }
    return;
  }
  std::array<char, 512> drain{};
  while (::read(wake_read_, drain.data(), drain.size()) > 0) { // C API boundary
  }
  std::deque<std::function<void()>> completions;
  {
    std::lock_guard lock{mutex_};
    completions.swap(completions_);
  }
  if (stopping_.load()) {
    return; // shutting down: drop queued completions instead of starting work
  }
  for (auto& completion : completions) {
    try {
      completion();
    } catch (const std::exception& error) {
      fmt::print(stderr, "hyperpix completion: {}\n", error.what());
    } catch (...) {
      fmt::print(stderr, "hyperpix completion: unknown error\n");
    }
  }
  if (!stopping_.load()) {
    arm_read();
  }
}

} // namespace hyperpix
