#pragma once

/// Single-threaded dispatcher around one dojio ring.
///
/// hyperpix runs the whole process on the event-loop thread: there is no worker
/// pool and no `std::thread`. Blocking work (RocksDB, EXIF, image decoding) is
/// executed inline by submit(); completions are queued and drained through a
/// self-pipe wakeup so a completion never re-enters a dojio callback.

#include <array>
#include <cstdint>
#include <deque>
#include <string>

#include <dojio/dojio.hpp>

#include "unique_function.hpp"
#include "util.hpp"

namespace hyperpix {

class Runtime {
public:
  explicit Runtime(dojio::RingEngine& engine);
  ~Runtime();
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  /// Creates the wakeup pipe. The read side is armed separately with arm(),
  /// once the engine loop is about to run (a pending read in flight would
  /// otherwise stall a Batch process() call).
  [[nodiscard]] bool start();

  /// Arms the wakeup pipe read on the event-loop thread.
  void arm();

  /// Stops accepting wakeups and completes the pending wakeup-pipe read. Must
  /// be called on the event-loop thread once the loop has returned and before
  /// the HTTP server is destroyed: the armed read is an operation that never
  /// completes on its own, and kiwaii's shutdown drain (`process(Batch)`) would
  /// otherwise block forever waiting for it.
  void disarm();

  /// Runs blocking work. There is no worker pool: the job executes inline on
  /// the calling (event-loop) thread.
  void submit(UniqueFunction<void()> job);
  template <typename Job> void submit(Job&& job) { submit(UniqueFunction<void()>(std::forward<Job>(job))); }

  /// Queues a completion to run on the event-loop thread. Never runs inline,
  /// even when called from the event-loop thread, so a completion cannot
  /// re-enter the dojio callback that produced it.
  void post(UniqueFunction<void()> completion);
  template <typename Completion> void post(Completion&& completion) {
    post(UniqueFunction<void()>(std::forward<Completion>(completion)));
  }

  /// Reads a whole file with dojio (openat/fstat/pread/close). The callback runs
  /// on the event-loop thread. This is the path used to serve pictures.
  void read_file_async(std::string path, UniqueFunction<void(Result<std::string>)> callback);
  template <typename Callback> void read_file_async(std::string path, Callback&& callback) {
    read_file_async(std::move(path),
                    UniqueFunction<void(Result<std::string>)>(std::forward<Callback>(callback)));
  }

private:
  void arm_read();
  void on_read(dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result);
  void drain_completions();

  dojio::RingEngine& engine_;
  std::deque<UniqueFunction<void()>> completions_;
  std::int32_t wake_read_ = -1;
  std::int32_t wake_write_ = -1;
  dojio::OperationId read_op_{dojio::k_invalid_operation_id};
  bool stopping_ = false;
};

} // namespace hyperpix
