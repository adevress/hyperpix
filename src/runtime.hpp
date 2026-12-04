#pragma once

/// Worker pool plus a dojio wakeup pipe. All blocking work runs on the pool;
/// completions are queued and executed on the event-loop thread, which is the
/// only thread allowed to complete a kiwaii response.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dojio/dojio.hpp>

#include "util.hpp"

namespace hyperpix {

class Runtime {
public:
  Runtime(dojio::RingEngine& engine, std::uint32_t threads);
  ~Runtime();
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  /// Creates the wakeup pipe and starts the worker threads. The read side is
  /// armed separately with arm(), once the engine loop is about to run (a
  /// pending read in flight would otherwise stall a Batch process() call).
  [[nodiscard]] bool start();

  /// Arms the wakeup pipe read on the event-loop thread.
  void arm();

  /// Stops accepting wakeups and completes the pending wakeup-pipe read. Must
  /// be called on the event-loop thread once the loop has returned and before
  /// the HTTP server is destroyed: the armed read is an operation that never
  /// completes on its own, and kiwaii's shutdown drain (`process(Batch)`) would
  /// otherwise block forever waiting for it.
  void disarm();

  /// Queues blocking work on the worker pool.
  void submit(std::function<void()> job);

  /// Queues a completion to run on the event-loop thread (thread safe).
  void post(std::function<void()> completion);

  /// Reads a whole file with dojio (openat/fstat/pread/close). The callback runs
  /// on the event-loop thread, so an HTTP response can be completed from it.
  /// Safe to call from a worker thread. This is the path used to serve pictures.
  void read_file_async(std::string path, std::function<void(Result<std::string>)> callback);

private:
  void worker_loop();
  void arm_read();
  void on_read(dojio::Result<dojio::ReadResult<std::array<std::uint8_t, 256>>> result);

  dojio::RingEngine& engine_;
  std::uint32_t thread_count_;
  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> jobs_;
  std::deque<std::function<void()>> completions_;
  std::int32_t wake_read_ = -1;
  std::int32_t wake_write_ = -1;
  dojio::OperationId read_op_{dojio::k_invalid_operation_id};
  std::atomic<bool> stopping_{false};
};

} // namespace hyperpix
