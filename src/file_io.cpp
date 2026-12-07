#include "file_io.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <memory>
#include <memory_resource>
#include <string>
#include <vector>

#include <dojio/dojio.hpp>
#include <fmt/format.h>

namespace hyperpix {

namespace {

// ---------------------------------------------------------------------------
// dojio-backed whole-file I/O.
//
// Every load/save goes through io_uring (dojio). Worker threads use a private,
// per-thread ring driven to completion with process(Batch); the event-loop
// thread keeps its own engine for Runtime::read_file_async. Creating the ring
// is dojio's concern, so there is no blocking std::filesystem or POSIX
// fallback here.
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

struct StatState {
  bool done = false;
  bool failed = false;
  std::string error;
  struct stat info {};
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
  dojio::SharedValue<IoState> state = dojio::SharedValue<IoState>::make_with_allocator(std::pmr::new_delete_resource());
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
  dojio::SharedValue<IoState> state = dojio::SharedValue<IoState>::make_with_allocator(std::pmr::new_delete_resource());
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
// Recursive directory creation and scanning through dojio (mkdir_recursive and
// list_recursive). Both run on the caller's worker thread: the engine is driven
// to completion there, but every filesystem operation is issued through
// io_uring instead of the blocking std::filesystem traversal helpers.
// ---------------------------------------------------------------------------

struct MkdirState {
  bool done = false;
  bool failed = false;
  std::string error;
};

VoidResult create_directories_dojio(const std::string& path) {
  dojio::RingEngine* engine = worker_engine();
  if (engine == nullptr) {
    return tl::unexpected(std::string{"io_uring unavailable"});
  }
  dojio::SharedValue<MkdirState> state = dojio::SharedValue<MkdirState>::make_with_allocator(std::pmr::new_delete_resource());
  dojio::mkdir_recursive(*engine, path, 0755,
                         [state, path](dojio::RingEngine&, dojio::Result<void> result) {
                           if (!result.has_value()) {
                             state->failed = true;
                             state->error = fmt::format("create directories {}: {}", path,
                                                        dojio::detail::describe(result.error()));
                           }
                           state->done = true;
                         });
  engine->process(dojio::RingEngine::ProcessMode::Batch);
  if (state->failed) {
    return tl::unexpected(state->error);
  }
  if (!state->done) {
    return tl::unexpected(fmt::format("create directories {}: io_uring did not complete", path));
  }
  return {};
}

struct ScanState {
  bool done = false;
  bool failed = false;
  std::string error;
  std::vector<std::string> paths;
};

Result<std::vector<std::string>> list_directory_recursive_dojio(const std::string& root) {
  dojio::RingEngine* engine = worker_engine();
  if (engine == nullptr) {
    return tl::unexpected(std::string{"io_uring unavailable"});
  }
  dojio::SharedValue<ScanState> state = dojio::SharedValue<ScanState>::make_with_allocator(std::pmr::new_delete_resource());
  dojio::ListRecursiveOptions options;
  options.readdir.bulk_size = 64;
  options.follow_symlinks = false; // do not recurse through links (cycle safety)
  std::pmr::memory_resource* resource = std::pmr::new_delete_resource();
  std::pmr::string root_path(root.data(), root.size(), resource);
  dojio::list_recursive(*engine, std::move(root_path), options, resource,
                        [state](dojio::RingEngine&, dojio::Result<dojio::DirEntryOpt> result)
                            -> dojio::OperationAction {
                          if (!result.has_value()) {
                            state->failed = true;
                            state->error = fmt::format("scan: {}", dojio::detail::describe(result.error()));
                            return dojio::OperationAction::Stop;
                          }
                          if (!result->has_value()) {
                            state->done = true;
                            return dojio::OperationAction::Continue;
                          }
                          const dojio::DirEntry& entry = result->value();
                          if (entry.type == dojio::DirEntryType::Regular) {
                            state->paths.emplace_back(entry.name);
                          }
                          return dojio::OperationAction::Continue;
                        });
  engine->process(dojio::RingEngine::ProcessMode::Batch);
  if (state->failed) {
    return tl::unexpected(std::move(state->error));
  }
  if (!state->done) {
    return tl::unexpected(fmt::format("scan {}: io_uring did not complete", root));
  }
  return std::move(state->paths);
}

} // namespace

Result<FileStat> stat_file_dojio(const std::string& path) {
  dojio::RingEngine* engine = worker_engine();
  if (engine == nullptr) {
    return tl::unexpected(std::string{"io_uring unavailable"});
  }
  dojio::SharedValue<StatState> state = dojio::SharedValue<StatState>::make_with_allocator(std::pmr::new_delete_resource());
  engine->submit(dojio::open_at(path, O_RDONLY | O_CLOEXEC),
                 [state, path](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) {
                   if (!opened.has_value()) {
                     state->failed = true;
                     state->error = fmt::format("stat {}: {}", path, dojio::detail::describe(opened.error()));
                     return;
                   }
                   const dojio::FileDescriptor fd = opened->fd;
                   ring.submit(dojio::fstat(fd),
                               [state, fd](dojio::RingEngine& ring2, dojio::Result<dojio::FstatResult> info) {
                                 if (!info.has_value()) {
                                   state->failed = true;
                                   state->error = fmt::format("stat: {}", dojio::detail::describe(info.error()));
                                 } else {
                                   state->info = *info;
                                 }
                                 ring2.submit(dojio::close(fd), [state](dojio::RingEngine&,
                                                                         dojio::Result<dojio::CloseResult>) {
                                   state->done = true;
                                 });
                               });
                 });
  engine->process(dojio::RingEngine::ProcessMode::Batch);
  if (state->failed) {
    return tl::unexpected(std::move(state->error));
  }
  if (!state->done) {
    return tl::unexpected(fmt::format("stat {}: io_uring did not complete", path));
  }
  return FileStat{.size = static_cast<std::uint64_t>(state->info.st_size),
                  .mtime_ns = static_cast<std::int64_t>(state->info.st_mtim.tv_sec) * 1'000'000'000 +
                              state->info.st_mtim.tv_nsec};
}

Result<std::string> read_file(const std::string& path) { return read_file_dojio(path); }

Result<FileStat> stat_file(const std::string& path) { return stat_file_dojio(path); }

VoidResult write_file(const std::string& path, std::string_view data) { return write_file_dojio(path, data); }

VoidResult create_directories(const std::string& path) {
  if (path.empty()) {
    return {};
  }
  return create_directories_dojio(path);
}

Result<std::vector<std::string>> list_directory_recursive(const std::string& root) {
  if (root.empty()) {
    return std::vector<std::string>{};
  }
  return list_directory_recursive_dojio(root);
}

} // namespace hyperpix
