#include "library.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory_resource>
#include <optional>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#include <dojio/dojio.hpp>
#include <fmt/format.h>

#include "crypto.hpp"
#include "file_io.hpp"
#include "imaging.hpp"
#include "metadata.hpp"

namespace hyperpix {

namespace {

/// DirectoryCheck boolean bit positions (one bitset, no parallel booleans).
constexpr std::uint8_t k_directory_done = 0;
constexpr std::uint8_t k_directory_have_info = 1;

/// Result of the dojio directory inspection, shared by value between the
/// openat/fstat/close callbacks (Dojio usage guideline #1: no reference
/// captures in callbacks).
struct DirectoryCheck {
  std::bitset<2> flags;
  struct stat info {};
  std::string error;

  [[nodiscard]] bool done() const { return flags.test(k_directory_done); }
  void set_done(bool value) { flags.set(k_directory_done, value); }
  [[nodiscard]] bool have_info() const { return flags.test(k_directory_have_info); }
  void set_have_info(bool value) { flags.set(k_directory_have_info, value); }
};

/// Validates, through dojio (openat + fstat + faccessat + close), that `path` is
/// a directory the process can read, write and search: an account data directory
/// must be listable and accept new files. Returns the reason it is unusable
/// otherwise.
VoidResult check_data_directory(const std::string& path) {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 8});
  if (!engine.has_value()) {
    return tl::unexpected(fmt::format("cannot inspect {}: {}", path, engine.error().message));
  }
  dojio::SharedValue<DirectoryCheck> state =
      dojio::SharedValue<DirectoryCheck>::make_with_allocator(std::pmr::new_delete_resource());
  (**engine).submit(
      dojio::open_at(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC),
      [state, path](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) {
        if (!opened.has_value()) {
          state->error =
              fmt::format("{} is not a readable directory: {}", path, dojio::detail::describe(opened.error()));
          state->set_done(true);
          return;
        }
        const dojio::FileDescriptor fd = opened->fd;
        ring.submit(dojio::fstat(fd), [state, fd, path](dojio::RingEngine& ring2,
                                                        dojio::Result<dojio::FstatResult> stat) {
          if (stat.has_value()) {
            state->info = *stat;
            state->set_have_info(true);
            // AT_EACCESS checks against the effective ids, AT_EMPTY_PATH uses
            // the fd just opened: the same check the kernel performs on write.
            if (::faccessat(fd.value(), "", R_OK | W_OK | X_OK, AT_EACCESS | AT_EMPTY_PATH) != 0) { // C API boundary
              state->error = fmt::format("{} is not usable: read, write and search rights are required ({})", path,
                                         std::strerror(errno));
            }
          } else {
            state->error = fmt::format("cannot stat {}: {}", path, dojio::detail::describe(stat.error()));
          }
          ring2.submit(dojio::close(fd),
                       [state](dojio::RingEngine&, dojio::Result<dojio::CloseResult>) { state->set_done(true); });
        });
      });
  (**engine).process(dojio::RingEngine::ProcessMode::Batch);
  if (!state->done()) {
    return tl::unexpected(fmt::format("cannot inspect {}: io_uring did not complete", path));
  }
  if (!state->error.empty()) {
    return tl::unexpected(std::move(state->error));
  }
  if (!state->have_info() || !S_ISDIR(state->info.st_mode)) {
    return tl::unexpected(fmt::format("{} is not a directory", path));
  }
  return {};
}

/// True when `parent` is `child` or an ancestor of it (path component prefix).
bool path_contains(const std::filesystem::path& parent, const std::filesystem::path& child) {
  auto p = parent.begin();
  auto c = child.begin();
  for (; p != parent.end(); ++p, ++c) {
    if (c == child.end() || *p != *c) {
      return false;
    }
  }
  return true;
}

/// Validates the two mandatory account directories: both must exist with
/// compatible rights (read, write and search) and they must be distinct and
/// non-overlapping, so the generated thumbnails can never be re-indexed as
/// media and the two roles stay unambiguous.
VoidResult check_user_directories(const std::string& media_dir, const std::string& data_dir) {
  if (media_dir.empty()) {
    return tl::unexpected("a media directory is required (--mediadir)");
  }
  if (data_dir.empty()) {
    return tl::unexpected("a data directory is required (--datadir)");
  }
  if (const auto valid = check_data_directory(media_dir); !valid.has_value()) {
    return tl::unexpected(fmt::format("media directory: {}", valid.error()));
  }
  if (const auto valid = check_data_directory(data_dir); !valid.has_value()) {
    return tl::unexpected(fmt::format("data directory: {}", valid.error()));
  }
  std::error_code error;
  const auto media = std::filesystem::weakly_canonical(media_dir, error);
  const auto data = std::filesystem::weakly_canonical(data_dir, error);
  if (error) {
    return tl::unexpected(fmt::format("cannot resolve {} and {}: {}", media_dir, data_dir, error.message()));
  }
  if (path_contains(media, data) || path_contains(data, media)) {
    return tl::unexpected(fmt::format(
        "the media directory ({}) and the data directory ({}) must be different and not nested inside each other",
        media_dir, data_dir));
  }
  return {};
}

std::string base_name(std::string_view path) {
  const auto slash = path.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string{path} : std::string{path.substr(slash + 1)};
}

/// A safe file name inside dir for a file hyperpix is about to write. The first
/// 16 hex characters of the content checksum are appended to the stem, so two
/// different pictures that share an original file name never collide (and the
/// same content always maps to the same name). A random tail is added in the
/// unlikely event that the checksum-suffixed name is already taken.
std::string unique_target(const std::string& dir, std::string_view filename, std::string_view checksum) {
  std::string name = base_name(filename);
  if (name.empty() || name == "." || name == "..") {
    name = random_hex(8);
  }
  const auto dot = name.find_last_of('.');
  const std::string stem = dot == std::string::npos ? name : name.substr(0, dot);
  const std::string ext = dot == std::string::npos ? std::string{} : name.substr(dot);
  const std::string suffix = checksum.size() >= 16 ? std::string{checksum.substr(0, 16)} : random_hex(8);
  const std::string candidate = fmt::format("{}/{}-{}{}", dir, stem, suffix, ext);
  std::error_code error;
  if (!std::filesystem::exists(candidate, error)) {
    return candidate;
  }
  return fmt::format("{}/{}-{}-{}{}", dir, stem, suffix, random_hex(4), ext);
}

/// Root of the derived images (thumbnails, previews) of an account: its
/// `data_dir` when set, else the instance-wide cache directory.
std::string derived_root(const Config& config, const std::string& data_dir) {
  return data_dir.empty() ? config.thumbs_dir : fmt::format("{}/thumbs", data_dir);
}

/// Writes the pre-generated thumbnail for an asset into the account's data
/// directory (its internal content), or the instance cache for legacy accounts.
/// The large preview is intentionally *not* generated here: it is rendered
/// lazily the first time it is requested and cached on disk then.
void write_thumbnail(const Config& config, const std::string& data_dir, Asset& asset,
                     const std::string& thumbnail_jpeg) {
  if (thumbnail_jpeg.empty()) {
    return;
  }
  const std::string root = derived_root(config, data_dir);
  (void)create_directories(root);
  asset.thumbnail_path = fmt::format("{}/{}_thumb.jpg", root, asset.id);
  // The preview is generated lazily on first request: only reserve its cache
  // location now, the file is written by the media path.
  asset.preview_path = fmt::format("{}/{}_preview.jpg", root, asset.id);
  if (!write_file(asset.thumbnail_path, thumbnail_jpeg).has_value()) {
    asset.thumbnail_path.clear();
    asset.preview_path.clear();
  }
}

/// Fills the content-derived fields of `asset` from its raw bytes and source
/// path, leaving identity and user-editable fields (id, flags, tags,
/// description, rating, uploaded_at) to the caller. `data_dir` is the
/// account's internal directory, where derived images are written;
/// `mtime_ns` is the source file's modification time at index time.
void fill_asset(Asset& asset, const Config& config, const std::string& owner_id, const std::string& path,
                const std::string& filename, std::string_view bytes, std::string_view mime,
                std::int64_t fallback_taken, const std::string& data_dir, std::int64_t mtime_ns) {
  const DerivedThumbnail derived = derive_thumbnail(bytes, mime);
  asset.owner_id = owner_id;
  asset.original_name = filename;
  asset.original_path = path;
  asset.mime_type = mime.empty() ? mime_type_for(filename) : std::string{mime};
  asset.checksum = blake2s_hex(bytes);
  asset.file_size = bytes.size();
  asset.width = derived.info.width;
  asset.height = derived.info.height;
  asset.kind = derived.info.kind;
  // The capture time is read from the picture metadata itself (EXIF
  // DateTimeOriginal / HEIF Exif); the file mtime is not a capture time. No
  // capture time puts the asset in the "Time unknown" bucket. The same value
  // is kept as the immutable `source_created_ms` component of the change
  // tuple, so a later user edit of `taken_at` cannot fake a changed file.
  const PhotoMetadata metadata = extract_metadata(bytes, mime);
  asset.taken_at = metadata.created_at_ms();
  asset.source_created_ms = metadata.created_at_ms();
  asset.source_mtime_ns = mtime_ns;
  if (asset.uploaded_at == 0) {
    asset.uploaded_at = now_ms();
  }
  asset.updated_at = now_ms();
  asset.exif = read_exif(bytes, mime);
  (void)fallback_taken;
  write_thumbnail(config, data_dir, asset, derived.thumbnail_jpeg);
}

bool is_media(std::string_view mime) { return starts_with(mime, "image/") || starts_with(mime, "video/"); }

} // namespace

Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                      const std::string& media_dir, const std::string& data_dir,
                                      const std::string& filename, std::string_view bytes,
                                      std::string_view mime_type, std::int64_t fallback_taken) {
  if (bytes.empty()) {
    return tl::unexpected("empty file");
  }
  const std::string checksum = blake2s_hex(bytes);
  if (const auto existing = db.asset_by_checksum(owner_id, checksum);
      existing.has_value() && !existing->trashed()) {
    return StoredAsset{.asset = *existing, .duplicate = true};
  }
  const std::string dir = media_dir.empty() ? config.originals_dir : media_dir;
  if (const auto created = create_directories(dir); !created.has_value()) {
    return tl::unexpected(created.error());
  }

  std::string ext = file_extension(filename);
  if (ext.empty()) {
    ext = "bin";
  }
  const std::string original_name = base_name(filename);
  std::string stem = original_name;
  const auto dot = stem.find_last_of('.');
  if (dot != std::string::npos) {
    stem = stem.substr(0, dot);
  }
  if (stem.empty()) {
    stem = random_hex(4);
  }
  const std::string target = unique_target(dir, fmt::format("{}.{}", stem, ext), checksum);
  if (!write_file(target, bytes).has_value()) {
    return tl::unexpected(fmt::format("cannot write {}", target));
  }
  std::int64_t mtime_ns = 0;
  if (const auto info = stat_file(target); info.has_value()) {
    mtime_ns = info->mtime_ns;
  }
  Asset asset;
  asset.id = random_uuid();
  // The checksum-suffixed name is only on disk; the asset keeps the name the
  // user uploaded it under.
  fill_asset(asset, config, owner_id, target, original_name.empty() ? base_name(target) : original_name, bytes,
             mime_type, fallback_taken, data_dir, mtime_ns);
  if (const auto saved = db.put_asset(asset); !saved.has_value()) {
    return tl::unexpected(saved.error());
  }
  return StoredAsset{.asset = std::move(asset), .duplicate = false};
}

namespace {

// ---------------------------------------------------------------------------
// Asynchronous scan pipeline (dojio continuation-passing style).
//
// The engine runs every filesystem operation as a continuation: one recursive
// listing, a pool of stat lanes and a pool of read lanes, all in flight at the
// same time. The CPU-bound tail (libvips thumbnail, EXIF, BLAKE2s checksum,
// RocksDB write) runs on dedicated threads. The stages communicate exclusively
// through dojio MPMC queues, so nothing ever blocks the engine thread.
// ---------------------------------------------------------------------------

/// Tuning of the asynchronous scan pipeline.
constexpr std::uint64_t k_stat_lanes = 16; ///< parallel stat continuations
constexpr std::uint64_t k_read_lanes = 8;  ///< parallel whole-file read lanes
constexpr std::uint64_t k_cpu_threads = 4; ///< decode / thumbnail / DB workers
constexpr std::uint64_t k_read_chunk = 1U << 20;

/// Item flowing from the lister/stat stage to the read stage. `previous` is the
/// already-indexed record when the path is known (the file changed).
struct ScanItem {
  std::string path;
  std::string mime;
  std::int64_t mtime_ns = 0;
  std::uint64_t size = 0;
  bool has_previous = false;
  Asset previous;
};

/// A ScanItem is too large to be captured by value in a dojio Action (the
/// callback must fit in `max_size_action`), so it is boxed in a SharedValue and
/// only the handle travels through the queues and the continuations.
using ScanItemPtr = dojio::SharedValue<ScanItem>;

/// Work handed by the engine (after an asynchronous read) to a CPU worker.
struct CpuJob {
  std::string path;
  std::string mime;
  std::string filename;
  std::string bytes;
  std::int64_t mtime_ns = 0;
  bool has_previous = false;
  Asset previous;
};

/// Outcome reported by a CPU worker back to the engine.
struct CpuResult {
  bool ok = false;
  bool updated = false;
};

/// Shared state of one scan. It lives in a dojio SharedValue (not a
/// std::shared_ptr, per the dojio guideline) and is captured by value by every
/// continuation and CPU thread, so it stays alive exactly while one runs.
struct ScanState {
  const Config* config = nullptr;
  Database* db = nullptr;
  const User* user = nullptr;
  std::string dir;
  ScanProgressFn* progress = nullptr;
  ScanDoneFn done;

  /// path -> asset of the account, snapshotted when the scan starts. Only the
  /// engine thread reads it.
  std::unordered_map<std::string, Asset> indexed;

  std::uint64_t scanned = 0;
  std::uint64_t total = 0;
  std::uint64_t added = 0;
  std::uint64_t updated = 0;
  std::uint64_t skipped = 0;

  std::uint64_t stat_lanes_open = 0;
  std::uint64_t read_lanes_open = 0;
  std::uint64_t expected = 0; ///< CPU jobs enqueued
  std::uint64_t received = 0; ///< CPU results consumed
  bool listing_done = false;
  bool failed = false;
  bool finished = false;
  std::string error;

  std::optional<dojio::MpmcSender<ScanItemPtr>> stat_sender;
  std::optional<dojio::MpmcReceiver<ScanItemPtr>> stat_receiver;
  std::optional<dojio::MpmcSender<ScanItemPtr>> read_sender;
  std::optional<dojio::MpmcReceiver<ScanItemPtr>> read_receiver;
  std::optional<dojio::MpmcSender<CpuJob>> cpu_sender;
  std::optional<dojio::MpmcReceiver<CpuJob>> cpu_receiver;
  std::optional<dojio::MpmcSender<CpuResult>> result_sender;
  std::optional<dojio::MpmcReceiver<CpuResult>> result_receiver;

  std::vector<std::thread> cpu_threads;
  bool cpu_joined = false;

  /// Closes the CPU queues (which wakes the sleeping workers) and joins them.
  /// Idempotent. A worker never joins itself: the current thread is detached,
  /// so the state can be destroyed from inside a worker without an EDEADLK.
  void join_cpu() {
    if (cpu_joined) {
      return;
    }
    cpu_joined = true;
    if (cpu_sender.has_value()) {
      cpu_sender->close();
    }
    if (result_sender.has_value()) {
      result_sender->close();
    }
    for (auto& thread : cpu_threads) {
      if (!thread.joinable()) {
        continue;
      }
      if (thread.get_id() == std::this_thread::get_id()) {
        thread.detach();
      } else {
        thread.join();
      }
    }
  }

  ~ScanState() { join_cpu(); }
};

using ScanStatePtr = dojio::SharedValue<ScanState>;

void report_progress(const ScanStatePtr& state, std::string_view current) {
  if (state->progress != nullptr && *state->progress) {
    (*state->progress)(ScanProgress{.scanned = state->scanned,
                                    .total = state->total,
                                    .indexed = state->added + state->updated,
                                    .current = std::string{current}});
  }
}

void finish_scan(ScanStatePtr state);

/// Completes the scan exactly once, after the listing, both lane pools and every
/// CPU result are in. Closing the two CPU-facing queues first wakes the sleeping
/// CPU threads and the armed result continuation, then reports the outcome.
void try_finish(ScanStatePtr state) {
  if (state->finished || !state->listing_done) {
    return;
  }
  if (state->stat_lanes_open != 0 || state->read_lanes_open != 0) {
    return;
  }
  if (state->received != state->expected) {
    return;
  }
  finish_scan(std::move(state));
}

void finish_scan(ScanStatePtr state) {
  if (state->finished) {
    return;
  }
  state->finished = true;
  state->join_cpu();
  report_progress(state, {}); // final report, with the settled added/updated counts
  if (state->done) {
    if (state->failed) {
      state->done(tl::unexpected(state->error));
    } else {
      state->done(ScanReport{.added = state->added, .updated = state->updated, .skipped = state->skipped});
    }
  }
}

void read_lane_rearm(dojio::RingEngine& engine, ScanStatePtr state);
void stat_lane_rearm(dojio::RingEngine& engine, ScanStatePtr state);

/// Reads the next chunk of a whole file, appending to `data`, and hands the
/// complete payload to the CPU pool once `size` bytes were read.
void read_next_chunk(dojio::RingEngine& engine, ScanStatePtr state, ScanItemPtr item, dojio::FileDescriptor fd,
                     std::string data, std::uint64_t offset, std::uint64_t size) {
  if (offset >= size) {
    engine.submit(dojio::close(fd), [state, item = std::move(item), data = std::move(data)](
                                        dojio::RingEngine& ring, dojio::Result<dojio::CloseResult>) mutable {
      CpuJob job;
      job.path = std::move(item->path);
      job.mime = item->mime;
      job.filename = base_name(job.path);
      job.bytes = std::move(data);
      job.mtime_ns = item->mtime_ns;
      job.has_previous = item->has_previous;
      job.previous = std::move(item->previous);
      state->expected += 1;
      (void)state->cpu_sender->try_enqueue(std::move(job));
      read_lane_rearm(ring, state);
    });
    return;
  }
  const std::uint64_t chunk = std::min<std::uint64_t>(size - offset, k_read_chunk);
  std::string buffer(static_cast<std::size_t>(chunk), '\0');
  engine.submit(
      dojio::pread(fd, offset, std::move(buffer)),
      [state, item = std::move(item), fd, data = std::move(data), offset, size](
          dojio::RingEngine& ring, dojio::Result<dojio::PreadResult<std::string>> result) mutable {
        if (!result.has_value() || result->size == 0) {
          ring.submit(dojio::close(fd), [state](dojio::RingEngine& r, dojio::Result<dojio::CloseResult>) {
            read_lane_rearm(r, state);
          });
          return;
        }
        data.append(result->buffer.data(), static_cast<std::size_t>(result->size));
        read_next_chunk(ring, state, std::move(item), fd, std::move(data), offset + result->size, size);
      });
}

void read_lane_step(dojio::RingEngine& engine, ScanStatePtr state, ScanItemPtr item) {
  engine.submit(dojio::open_at(item->path, O_RDONLY | O_CLOEXEC),
                [state, item = std::move(item)](dojio::RingEngine& ring,
                                                dojio::Result<dojio::OpenAtResult> opened) mutable {
                  if (!opened.has_value()) {
                    read_lane_rearm(ring, state);
                    return;
                  }
                  const std::uint64_t size = item->size;
                  read_next_chunk(ring, state, std::move(item), opened->fd, {}, 0, size);
                });
}

void read_lane_closed(dojio::RingEngine& engine, ScanStatePtr state) {
  state->read_lanes_open -= 1;
  if (state->read_lanes_open == 0) {
    // No more reads will ever be enqueued: let the CPU threads drain and exit.
    if (state->cpu_sender.has_value()) {
      state->cpu_sender->close();
    }
    try_finish(state);
  }
  (void)engine;
}

void read_lane_rearm(dojio::RingEngine& engine, ScanStatePtr state) {
  state->read_receiver->dequeue_with_continuation(
      engine,
      [state](dojio::RingEngine& ring, tl::expected<ScanItemPtr, dojio::QueueError> item) {
        if (!item.has_value()) {
          read_lane_closed(ring, state);
          return;
        }
        read_lane_step(ring, state, std::move(*item));
      },
      false);
}

void stat_lane_step(dojio::RingEngine& engine, ScanStatePtr state, ScanItemPtr item) {
  engine.submit(
      dojio::open_at(item->path, O_RDONLY | O_CLOEXEC),
      [state, item = std::move(item)](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) mutable {
        if (!opened.has_value()) {
          stat_lane_rearm(ring, state);
          return;
        }
        const dojio::FileDescriptor fd = opened->fd;
        ring.submit(dojio::fstat(fd),
                    [state, item = std::move(item), fd](dojio::RingEngine& ring2,
                                                        dojio::Result<dojio::FstatResult> info) mutable {
                      if (!info.has_value()) {
                        ring2.submit(dojio::close(fd), [state](dojio::RingEngine& r,
                                                               dojio::Result<dojio::CloseResult>) {
                          stat_lane_rearm(r, state);
                        });
                        return;
                      }
                      const std::int64_t mtime_ns =
                          static_cast<std::int64_t>(info->st_mtim.tv_sec) * 1'000'000'000 +
                          info->st_mtim.tv_nsec;
                      const std::uint64_t size = static_cast<std::uint64_t>(info->st_size);
                      const auto known = state->indexed.find(item->path);
                      const bool already = known != state->indexed.end();
                      const bool unchanged = already && known->second.source_mtime_ns == mtime_ns &&
                                             known->second.file_size == size;
                      item->mtime_ns = mtime_ns;
                      item->size = size;
                      if (already) {
                        item->has_previous = true;
                        item->previous = known->second;
                      }
                      ring2.submit(
                          dojio::close(fd),
                          [state, item = std::move(item), unchanged](dojio::RingEngine& r,
                                                                     dojio::Result<dojio::CloseResult>) mutable {
                            if (unchanged) {
                              state->skipped += 1; // already treated: never read
                              stat_lane_rearm(r, state);
                              return;
                            }
                            (void)state->read_sender->try_enqueue(std::move(item));
                            stat_lane_rearm(r, state);
                          });
                    });
      });
}

void stat_lane_closed(dojio::RingEngine& engine, ScanStatePtr state) {
  state->stat_lanes_open -= 1;
  if (state->stat_lanes_open == 0) {
    // The listing is over: no more read items will be produced.
    if (state->read_sender.has_value()) {
      state->read_sender->close();
    }
    try_finish(state);
  }
  (void)engine;
}

void stat_lane_rearm(dojio::RingEngine& engine, ScanStatePtr state) {
  state->stat_receiver->dequeue_with_continuation(
      engine,
      [state](dojio::RingEngine& ring, tl::expected<ScanItemPtr, dojio::QueueError> item) {
        if (!item.has_value()) {
          stat_lane_closed(ring, state);
          return;
        }
        stat_lane_step(ring, state, std::move(*item));
      },
      false);
}

/// Everything a CPU worker needs, by value. The scan state itself is *not*
/// shared with the workers: dojio's SharedValue reference count is non-atomic
/// and only safe on the engine thread. The queue handles are AtomicSharedValue
/// based and safe from any thread; the config/database/user are read-only.
struct CpuContext {
  dojio::MpmcReceiver<CpuJob> receiver;
  dojio::MpmcSender<CpuResult> sender;
  const Config* config = nullptr;
  Database* db = nullptr;
  const User* user = nullptr;
};

/// CPU worker: takes a fully read file, generates its thumbnail, EXIF, BLAKE2s
/// checksum and record, writes the record, and reports the outcome back to the
/// engine through the result queue.
void cpu_loop(CpuContext context) {
  for (;;) {
    auto job = context.receiver.dequeue();
    if (!job.has_value()) {
      return; // queue closed and drained
    }
    CpuJob work = std::move(*job);
    Asset asset;
    if (work.has_previous) {
      asset = work.previous;
    } else {
      asset.id = random_uuid();
    }
    fill_asset(asset, *context.config, context.user->id, work.path, work.filename, work.bytes, work.mime, 0,
               context.user->data_dir, work.mtime_ns);
    CpuResult result;
    if (work.has_previous) {
      result.ok = context.db->put_asset(asset, work.previous).has_value();
      result.updated = result.ok;
    } else {
      result.ok = context.db->put_asset(asset).has_value();
    }
    (void)context.sender.try_enqueue(result);
  }
}

void result_lane_rearm(dojio::RingEngine& engine, ScanStatePtr state) {
  state->result_receiver->dequeue_with_continuation(
      engine,
      [state](dojio::RingEngine& ring, tl::expected<CpuResult, dojio::QueueError> result) {
        if (!result.has_value()) {
          try_finish(state);
          return;
        }
        if (result->ok) {
          if (result->updated) {
            state->updated += 1;
          } else {
            state->added += 1;
          }
        }
        state->received += 1;
        if (state->finished) {
          return;
        }
        try_finish(state);
        if (!state->finished) {
          result_lane_rearm(ring, state);
        }
      },
      false);
}

/// Starts the recursive directory listing, feeding every media file into the
/// stat queue. On completion (or error) the stat queue is closed, which drains
/// the lanes and tears the pipeline down stage by stage.
void start_listing(dojio::RingEngine& engine, ScanStatePtr state) {
  std::pmr::memory_resource* resource = std::pmr::new_delete_resource();
  dojio::ListRecursiveOptions options;
  options.readdir.bulk_size = 64;
  options.follow_symlinks = false;
  std::pmr::string root(state->dir.data(), state->dir.size(), resource);
  dojio::list_recursive(
      engine, std::move(root), options, resource,
      [state](dojio::RingEngine&, dojio::Result<dojio::DirEntryOpt> result) -> dojio::OperationAction {
        if (!result.has_value()) {
          state->failed = true;
          state->error = fmt::format("scan {}: {}", state->dir, dojio::detail::describe(result.error()));
          state->listing_done = true;
          state->stat_sender->close();
          return dojio::OperationAction::Stop;
        }
        if (!result->has_value()) {
          state->listing_done = true;
          state->stat_sender->close();
          try_finish(state);
          return dojio::OperationAction::Continue;
        }
        const dojio::DirEntry& entry = result->value();
        if (entry.type == dojio::DirEntryType::Regular) {
          std::string path(entry.name.data(), entry.name.size());
          // `total`/`scanned` count every inspected file, media or not, so the
          // progress bar reports how much of the directory was walked.
          state->total += 1;
          state->scanned += 1;
          report_progress(state, base_name(path));
          const std::string mime = mime_type_for(path);
          if (is_media(mime)) {
            ScanItemPtr item = ScanItemPtr::make_with_allocator(std::pmr::new_delete_resource(),
                                                                ScanItem{.path = std::move(path), .mime = mime});
            (void)state->stat_sender->try_enqueue(std::move(item));
          }
        }
        return dojio::OperationAction::Continue;
      });
}

/// Synchronous driver used by the account-management operations (create_user /
/// modify_user): the scan itself is asynchronous, this only creates an engine
/// and pumps it until the completion callback runs.
Result<ScanReport> run_scan_blocking(const Config& config, Database& db, const User& user,
                                     ScanProgressFn* progress) {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 4096});
  if (!engine.has_value()) {
    return tl::unexpected(fmt::format("io_uring unavailable: {}", engine.error().message));
  }
  dojio::RingEngine* engine_ptr = engine->get();
  Result<ScanReport> report = tl::unexpected(std::string{"scan did not complete"});
  bool completed = false;
  scan_library_async(*engine_ptr, config, db, user, progress,
                     ScanDoneFn{[&report, &completed, engine_ptr](Result<ScanReport> outcome) {
                       report = std::move(outcome);
                       completed = true;
                       engine_ptr->request_stop();
                     }});
  (*engine)->process(dojio::RingEngine::ProcessMode::Forever);
  if (!completed) {
    return tl::unexpected(std::string{"scan did not complete"});
  }
  return report;
}

} // namespace

void scan_directory_async(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                          std::string dir, ScanProgressFn* progress, ScanDoneFn on_done) {
  std::pmr::memory_resource* resource = std::pmr::new_delete_resource();
  ScanStatePtr state = ScanStatePtr::make_with_allocator(resource);
  state->config = &config;
  state->db = &db;
  state->user = &user;
  state->dir = std::move(dir);
  state->progress = progress;
  state->done = std::move(on_done);

  if (state->dir.empty()) {
    // Complete on the next engine turn so the caller can always pump the loop.
    engine.submit(dojio::Timer{std::chrono::milliseconds{0}},
                  [state](dojio::RingEngine&, dojio::Result<dojio::TimeoutResult>) {
                    if (state->done) {
                      state->done(ScanReport{});
                    }
                  });
    return;
  }

  for (const auto& asset : db.all_assets(user.id)) {
    state->indexed.emplace(asset.original_path, asset);
  }

  auto [stat_sender, stat_receiver] = dojio::make_mpmc_queue<ScanItemPtr>({}, resource);
  auto [read_sender, read_receiver] = dojio::make_mpmc_queue<ScanItemPtr>({}, resource);
  auto [cpu_sender, cpu_receiver] = dojio::make_mpmc_queue<CpuJob>({}, resource);
  auto [result_sender, result_receiver] = dojio::make_mpmc_queue<CpuResult>({}, resource);
  state->stat_sender.emplace(std::move(stat_sender));
  state->stat_receiver.emplace(std::move(stat_receiver));
  state->read_sender.emplace(std::move(read_sender));
  state->read_receiver.emplace(std::move(read_receiver));
  state->cpu_sender.emplace(std::move(cpu_sender));
  state->cpu_receiver.emplace(std::move(cpu_receiver));
  state->result_sender.emplace(std::move(result_sender));
  state->result_receiver.emplace(std::move(result_receiver));

  for (std::uint64_t i = 0; i < k_cpu_threads; i += 1) {
    CpuContext context{.receiver = *state->cpu_receiver,
                       .sender = *state->result_sender,
                       .config = &config,
                       .db = &db,
                       .user = &user};
    state->cpu_threads.emplace_back([context = std::move(context)]() mutable { cpu_loop(std::move(context)); });
  }

  state->stat_lanes_open = k_stat_lanes;
  state->read_lanes_open = k_read_lanes;
  for (std::uint64_t i = 0; i < k_stat_lanes; i += 1) {
    stat_lane_rearm(engine, state);
  }
  for (std::uint64_t i = 0; i < k_read_lanes; i += 1) {
    read_lane_rearm(engine, state);
  }
  result_lane_rearm(engine, state);
  report_progress(state, state->dir);
  start_listing(engine, state);
}

void scan_library_async(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                        ScanProgressFn* progress, ScanDoneFn on_done) {
  scan_directory_async(engine, config, db, user, user.media_dir, progress, std::move(on_done));
}


Result<User> create_user(const Config& config, Database& db, std::string_view email, std::string_view media_dir,
                         std::string_view data_dir, bool admin, ScanProgressFn* progress) {
  if (!is_valid_email(email)) {
    return tl::unexpected(fmt::format("'{}' is not a valid email address", email));
  }
  if (db.user_by_email(email).has_value()) {
    return tl::unexpected(fmt::format("user {} already exists", email));
  }
  if (const auto valid = check_user_directories(std::string{media_dir}, std::string{data_dir}); !valid.has_value()) {
    return tl::unexpected(valid.error());
  }
  User user;
  user.id = random_uuid();
  user.email = std::string{email};
  user.name = std::string{email}; // account names are email addresses
  user.password_hash.clear();
  user.set_flag(k_user_password_pending, true);
  if (admin) {
    user.set_flag(k_user_admin, true);
  }
  user.created_at = now_ms();
  user.media_dir = std::string{media_dir};
  user.data_dir = std::string{data_dir};
  if (const auto stored = db.put_user(user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  if (const auto indexed = run_scan_blocking(config, db, user, progress); !indexed.has_value()) {
    return tl::unexpected(indexed.error());
  }
  return user;
}

Result<User> modify_user(const Config& config, Database& db, std::string_view email, std::string_view media_dir,
                        std::string_view data_dir, ScanProgressFn* progress) {
  auto user = db.user_by_email(email);
  if (!user.has_value()) {
    return tl::unexpected(fmt::format("user {} not found", email));
  }
  if (const auto valid = check_user_directories(std::string{media_dir}, std::string{data_dir}); !valid.has_value()) {
    return tl::unexpected(valid.error());
  }
  const bool media_changed = media_dir != user->media_dir;
  user->media_dir = std::string{media_dir};
  user->data_dir = std::string{data_dir};
  user->name = user->email; // account names are email addresses
  if (const auto stored = db.put_user(*user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  if (media_changed) {
    if (const auto indexed = run_scan_blocking(config, db, *user, progress); !indexed.has_value()) {
      return tl::unexpected(indexed.error());
    }
  }
  return *user;
}

std::uint64_t normalize_user_names(Database& db) {
  std::uint64_t updated = 0;
  for (auto user : db.users()) {
    if (user.name != user.email) {
      user.name = user.email;
      if (db.put_user(user).has_value()) {
        updated += 1;
      }
    }
  }
  return updated;
}

Result<User> reset_user_password(Database& db, std::string_view email) {
  auto user = db.user_by_email(email);
  if (!user.has_value()) {
    return tl::unexpected(fmt::format("user {} not found", email));
  }
  user->password_hash.clear();
  user->set_flag(k_user_password_pending, true);
  if (const auto stored = db.put_user(*user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  return *user;
}

Result<std::uint64_t> delete_user(const Config& config, Database& db, std::string_view email) {
  const auto user = db.user_by_email(email);
  if (!user.has_value()) {
    return tl::unexpected(fmt::format("user {} not found", email));
  }
  // Deleting an account never touches the disk: neither the user's own
  // collection nor the files hyperpix stored for them are unlinked.
  (void)config;
  std::uint64_t removed = 0;
  for (const auto& asset : db.all_assets(user->id)) {
    if (db.remove_asset(asset).has_value()) {
      removed += 1;
    }
  }
  if (const auto erased = db.erase_user(*user); !erased.has_value()) {
    return tl::unexpected(erased.error());
  }
  return removed;
}

} // namespace hyperpix
