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
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <dojio/dojio.hpp>
#include <fmt/format.h>
#include <imagekit/imagekit.hpp>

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
  dojio::SharedValue<DirectoryCheck> state = dojio::SharedValue<DirectoryCheck>::make();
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

/// A safe file name inside dir; appends a short id on conflict so an upload
/// never overwrites a file of the existing collection.
std::string unique_target(const std::string& dir, std::string_view filename) {
  std::string name = base_name(filename);
  if (name.empty() || name == "." || name == "..") {
    name = random_hex(8);
  }
  const std::string candidate = fmt::format("{}/{}", dir, name);
  std::error_code error;
  if (!std::filesystem::exists(candidate, error)) {
    return candidate;
  }
  const auto dot = name.find_last_of('.');
  const std::string stem = dot == std::string::npos ? name : name.substr(0, dot);
  const std::string ext = dot == std::string::npos ? std::string{} : name.substr(dot);
  return fmt::format("{}/{}-{}{}", dir, stem, random_hex(4), ext);
}

/// Root of the derived images (thumbnails, previews) of an account: its
/// `data_dir` when set, else the instance-wide cache directory.
std::string derived_root(const Config& config, const std::string& data_dir) {
  return data_dir.empty() ? config.thumbs_dir : fmt::format("{}/thumbs", data_dir);
}

/// Writes the derived thumbnail/preview for an asset into the account's data
/// directory (its internal content), or the instance cache for legacy accounts.
void write_derived(const Config& config, const std::string& data_dir, Asset& asset, const DerivedImages& derived) {
  if (!derived.ok()) {
    return;
  }
  const std::string root = derived_root(config, data_dir);
  (void)create_directories(root);
  asset.thumbnail_path = fmt::format("{}/{}_thumb.webp", root, asset.id);
  asset.preview_path = fmt::format("{}/{}_preview.webp", root, asset.id);
  if (!write_file(asset.thumbnail_path, derived.thumbnail_webp).has_value() ||
      !write_file(asset.preview_path, derived.preview_webp).has_value()) {
    asset.thumbnail_path.clear();
    asset.preview_path.clear();
  }
}

/// True when the on-disk tuple (size, mtime) still matches the indexed one, so
/// the file does not need to be opened at all.
bool same_file_tuple(const Asset& asset, const FileStat& info) {
  return asset.source_mtime_ns == info.mtime_ns && asset.file_size == info.size;
}

bool is_media(std::string_view mime) { return starts_with(mime, "image/") || starts_with(mime, "video/"); }

/// True when imagekit renders derivatives for this mime (JPEG/PNG/WebP/HEIC).
/// Anything else is indexed from its (size, mtime, name) tuple without being
/// read: videos keep their kind, unsupported pictures get no derivative.
bool wants_derivatives(std::string_view mime) {
  return mime == "image/jpeg" || mime == "image/png" || mime == "image/webp" || mime == "image/heic" ||
         mime == "image/heif";
}

/// Fills the content-derived fields of `asset` from an already-decoded picture
/// and its parsed metadata, leaving identity and user-editable fields (id,
/// flags, tags, description, rating, uploaded_at) to the caller. `data_dir` is
/// the account's internal directory where derived images are written;
/// `mtime_ns` is the source file's modification time at index time.
void apply_asset_content(Asset& asset, const Config& config, const std::string& owner_id, const std::string& path,
                         const std::string& filename, const std::string& mime, const std::string& data_dir,
                         std::int64_t mtime_ns, std::uint64_t size, const DerivedImages& derived,
                         const PhotoMetadata& metadata) {
  asset.owner_id = owner_id;
  asset.original_name = filename;
  asset.original_path = path;
  asset.mime_type = mime;
  asset.file_size = size;
  asset.width = derived.info.width;
  asset.height = derived.info.height;
  asset.kind = derived.info.kind;
  asset.source_mtime_ns = mtime_ns;
  // The identity tuple never hashes the payload: the capture time and the
  // optional camera unique id come from the metadata itself.
  asset.source_created_ms = metadata.created_at_ms();
  asset.source_metadata_id = metadata.unique_id;
  asset.taken_at = metadata.created_at_ms();
  if (asset.uploaded_at == 0) {
    asset.uploaded_at = now_ms();
  }
  asset.updated_at = now_ms();
  asset.exif = to_exif(metadata);
  write_derived(config, data_dir, asset, derived);
}

/// Whole-buffer variant used by the upload path (the bytes are already in
/// memory): decode, parse metadata and fill the asset in one go.
void fill_asset(Asset& asset, const Config& config, const std::string& owner_id, const std::string& path,
                const std::string& filename, std::string_view bytes, std::string_view mime,
                std::int64_t fallback_taken, const std::string& data_dir, std::int64_t mtime_ns) {
  const std::string mime_type = mime.empty() ? mime_type_for(filename) : std::string{mime};
  const DerivedImages derived = derive_images(bytes, mime_type);
  const PhotoMetadata metadata = extract_metadata(bytes, mime_type);
  apply_asset_content(asset, config, owner_id, path, filename, mime_type, data_dir, mtime_ns, bytes.size(), derived,
                      metadata);
  (void)fallback_taken;
}

// ---------------------------------------------------------------------------
// Asynchronous media scan (dojio continuation-passing style, single engine,
// single thread, no queues).
//
// Phase 1 walks the tree once with readdir_recursive and counts the media
// files. Its final std::nullopt schedules phase 2: a second interruptible walk
// that, for every picture, grabs a limiter slot, opens + stats the file (an
// unchanged (mtime, size) tuple is skipped without a read), streams the
// payload in 256 KiB chunks through an imagekit DecodeSession, derives the
// metadata and writes the asset. When all 64 slots are busy the walk pauses
// (the RecursiveDirHandle is moved out) and resumes as soon as a slot frees, so
// no path queue is ever built.
// ---------------------------------------------------------------------------

constexpr std::uint64_t k_scan_max_in_flight = 64;
constexpr std::uint64_t k_scan_read_chunk = 256 * 1024;
constexpr std::uint64_t k_scan_readdir_bulk = 64;

struct ScanState;
using ScanStatePtr = dojio::SharedValue<ScanState>;
struct JobState;
using JobStatePtr = dojio::SharedValue<JobState>;

/// Shared state of one scan, kept alive by every continuation through a dojio
/// SharedValue (guideline #1: value semantics, never reference captures).
struct ScanState {
  const Config* config = nullptr;
  Database* db = nullptr;
  User user;
  std::string dir;
  ScanProgressFn* progress = nullptr;
  ScanDoneFn done;

  /// path -> asset of the account, snapshotted when the scan starts.
  std::unordered_map<std::string, Asset> indexed;

  bool counting = true;
  bool listing_done = false;
  bool walk_paused = false;
  bool finished = false;
  bool failed = false;
  std::string error;

  std::uint64_t total = 0;
  std::uint64_t scanned = 0;
  std::uint64_t added = 0;
  std::uint64_t updated = 0;
  std::uint64_t skipped = 0;

  /// Bounds the number of pictures in flight; the walk pauses at the bound
  /// instead of parking limiter waiters, so the limiter never queues.
  dojio::Limiter limiter = dojio::create_limiter(0, static_cast<std::int64_t>(k_scan_max_in_flight));
  /// The paused walk, valid only while walk_paused is true.
  dojio::RecursiveDirHandle paused;
};

/// One file being inspected: the descriptor, its on-disk tuple, the streaming
/// decode session and the already-indexed record when the path is known.
struct JobState {
  JobState(ScanStatePtr scan_state, std::string file_path, std::string mime_type)
      : scan(std::move(scan_state)), path(std::move(file_path)), mime(std::move(mime_type)) {}

  ScanStatePtr scan;
  std::string path;
  std::string mime;
  dojio::FileDescriptor fd;
  std::uint64_t size = 0;
  std::int64_t mtime_ns = 0;
  bool already_indexed = false;
  /// Set when the file must not be indexed (unchanged, empty or unreadable).
  bool discard = false;
  Asset previous;
  std::optional<imagekit::DecodeSession> session;
};

void report_progress(const ScanStatePtr& state, std::string_view current) {
  if (state->progress == nullptr || !*state->progress) {
    return;
  }
  (*state->progress)(ScanProgress{.scanned = state->scanned,
                                  .total = state->total,
                                  .indexed = state->added + state->updated,
                                  .current = std::string{current}});
}

void finish_scan(ScanStatePtr state) {
  if (state->finished) {
    return;
  }
  state->finished = true;
  report_progress(state, {});
  if (state->done) {
    if (state->failed) {
      state->done(tl::unexpected(std::move(state->error)));
    } else {
      state->done(ScanReport{.added = state->added, .updated = state->updated, .skipped = state->skipped});
    }
  }
}

void fail_scan(ScanStatePtr state, std::string error) {
  if (state->finished) {
    return;
  }
  state->failed = true;
  state->error = std::move(error);
  finish_scan(std::move(state));
}

/// Completes the scan once the listing is over and every job released its slot.
void maybe_finish(ScanStatePtr state) {
  if (state->finished || !state->listing_done) {
    return;
  }
  if (state->limiter.value() != 0) {
    return;
  }
  finish_scan(std::move(state));
}

void start_count_walk(dojio::RingEngine& engine, ScanStatePtr state);
void start_scan_walk(dojio::RingEngine& engine, ScanStatePtr state);
void resume_walk(dojio::RingEngine& engine, ScanStatePtr state);
void start_read(dojio::RingEngine& engine, JobStatePtr job);
void release_slot(dojio::RingEngine& engine, ScanStatePtr state);
void close_job(dojio::RingEngine& engine, JobStatePtr job);
void finalize_job(dojio::RingEngine& engine, JobStatePtr job);

std::string entry_path(const ScanStatePtr& state, const dojio::DirEntry& entry) {
  std::string result = state->dir;
  if (!result.empty() && result.back() != '/') {
    result.push_back('/');
  }
  result.append(entry.name.data(), entry.name.size());
  return result;
}

/// A candidate file is a regular (or kind-unknown) entry whose name maps to an
/// image or video mime. The walk still reports directories and other files; the
/// predicate filters them out before the total / the scan.
bool is_candidate(const dojio::DirEntry& entry) {
  if (entry.type != dojio::DirEntryType::Regular && entry.type != dojio::DirEntryType::Unknown) {
    return false;
  }
  return is_media(mime_type_for(std::string_view{entry.name.data(), entry.name.size()}));
}

/// Phase 1: count the media files; the final std::nullopt schedules phase 2.
dojio::OperationAction on_count_entry(dojio::RingEngine& engine, ScanStatePtr state,
                                      dojio::Result<dojio::DirRecursiveEntryOpt> result,
                                      dojio::RecursiveDirHandle& handle) {
  (void)handle;
  if (!result.has_value()) {
    return dojio::OperationAction::Continue; // unreadable subdirectory: skip it
  }
  if (!result->has_value()) {
    state->counting = false;
    report_progress(state, state->dir); // the total is now known
    start_scan_walk(engine, std::move(state));
    return dojio::OperationAction::Stop;
  }
  if (is_candidate(**result)) {
    state->total += 1;
  }
  return dojio::OperationAction::Continue;
}

/// Phase 2: inspect each media file, bounded by the limiter. When the bound is
/// reached the walk is paused by moving the handle out; the entry is then
/// re-delivered on resume (never skipped).
dojio::OperationAction on_scan_entry(dojio::RingEngine& engine, ScanStatePtr state,
                                     dojio::Result<dojio::DirRecursiveEntryOpt> result,
                                     dojio::RecursiveDirHandle& handle) {
  if (!result.has_value()) {
    return dojio::OperationAction::Continue; // unreadable subdirectory: skip it
  }
  if (!result->has_value()) {
    state->listing_done = true;
    maybe_finish(std::move(state));
    return dojio::OperationAction::Stop;
  }
  const dojio::DirEntry& entry = **result;
  if (!is_candidate(entry)) {
    return dojio::OperationAction::Continue;
  }
  if (state->limiter.value() >= static_cast<std::int64_t>(k_scan_max_in_flight)) {
    state->paused = std::move(handle);
    state->walk_paused = true;
    return dojio::OperationAction::Continue;
  }
  const std::string mime = mime_type_for(std::string_view{entry.name.data(), entry.name.size()});
  JobStatePtr job = JobStatePtr::make_with_allocator(std::pmr::new_delete_resource(), state, entry_path(state, entry),
                                                     mime);
  state->limiter.increment_and_do(engine, [job](dojio::RingEngine& ring) { start_read(ring, job); });
  return dojio::OperationAction::Continue;
}

/// Type-erases the phase the walk is in: the same callback drives phase 1 and
/// phase 2, switching on ScanState::counting.
auto walk_callback(ScanStatePtr state) {
  return [state](dojio::RingEngine& engine, dojio::Result<dojio::DirRecursiveEntryOpt> result,
                 dojio::RecursiveDirHandle& handle) -> dojio::OperationAction {
    if (state->counting) {
      return on_count_entry(engine, state, std::move(result), handle);
    }
    return on_scan_entry(engine, state, std::move(result), handle);
  };
}

void open_walk(dojio::RingEngine& engine, ScanStatePtr state) {
  std::pmr::memory_resource* resource = std::pmr::new_delete_resource();
  std::pmr::string dir(state->dir.data(), state->dir.size(), resource);
  engine.submit(dojio::opendir(std::move(dir)),
                [state, resource](dojio::RingEngine& ring, dojio::OpenDirOp::result opened) mutable {
                  if (!opened.has_value()) {
                    const std::string message =
                        fmt::format("scan {}: {}", state->dir, dojio::detail::describe(opened.error()));
                    fail_scan(std::move(state), message);
                    return;
                  }
                  dojio::ReaddirRecursiveOptions options;
                  options.readdir.bulk_size = k_scan_readdir_bulk;
                  dojio::readdir_recursive(ring, std::move(opened).value(), options, resource,
                                           walk_callback(std::move(state)));
                });
}

void start_count_walk(dojio::RingEngine& engine, ScanStatePtr state) {
  state->counting = true;
  open_walk(engine, std::move(state));
}

void start_scan_walk(dojio::RingEngine& engine, ScanStatePtr state) {
  state->counting = false;
  state->listing_done = false;
  open_walk(engine, std::move(state));
}

void resume_walk(dojio::RingEngine& engine, ScanStatePtr state) {
  state->walk_paused = false;
  dojio::ReaddirRecursiveOptions options;
  options.readdir.bulk_size = k_scan_readdir_bulk;
  dojio::readdir_recursive(engine, std::move(state->paused), options, std::pmr::new_delete_resource(),
                           walk_callback(state));
}

/// Releases one limiter slot (inline, since a job is in flight) then resumes the
/// paused walk or completes the scan.
void release_slot(dojio::RingEngine& engine, ScanStatePtr state) {
  state->limiter.decrement_and_do(engine, [state = std::move(state)](dojio::RingEngine& ring) mutable {
    if (state->walk_paused && !state->finished) {
      resume_walk(ring, std::move(state));
      return;
    }
    maybe_finish(std::move(state));
  });
}

void read_chunk(dojio::RingEngine& engine, JobStatePtr job, std::uint64_t offset) {
  if (offset >= job->size) {
    close_job(engine, std::move(job));
    return;
  }
  const std::uint64_t chunk = std::min<std::uint64_t>(job->size - offset, k_scan_read_chunk);
  std::string buffer(static_cast<std::size_t>(chunk), '\0');
  engine.submit(
      dojio::pread(job->fd, offset, std::move(buffer)),
      [job, offset](dojio::RingEngine& ring, dojio::Result<dojio::PreadResult<std::string>> result) mutable {
        if (!result.has_value() || result->size == 0) {
          close_job(ring, std::move(job)); // short file (shrunk) or read error
          return;
        }
        if (job->session.has_value()) {
          job->session->feed(std::span<const std::uint8_t>(
              reinterpret_cast<const std::uint8_t*>(result->buffer.data()), static_cast<std::size_t>(result->size)));
        }
        read_chunk(ring, std::move(job), offset + result->size);
      });
}

void start_read(dojio::RingEngine& engine, JobStatePtr job) {
  engine.submit(
      dojio::open_at(job->path, O_RDONLY | O_CLOEXEC),
      [job](dojio::RingEngine& ring, dojio::Result<dojio::OpenAtResult> opened) mutable {
        if (!opened.has_value()) {
          job->discard = true; // vanished between listing and open
          close_job(ring, std::move(job));
          return;
        }
        job->fd = opened->fd;
        ring.submit(dojio::fstat(job->fd),
                    [job](dojio::RingEngine& ring2, dojio::Result<dojio::FstatResult> info) mutable {
                      if (!info.has_value()) {
                        job->discard = true;
                        close_job(ring2, std::move(job));
                        return;
                      }
                      job->size = static_cast<std::uint64_t>(info->st_size);
                      job->mtime_ns = static_cast<std::int64_t>(info->st_mtim.tv_sec) * 1'000'000'000 +
                                      info->st_mtim.tv_nsec;
                      const auto known = job->scan->indexed.find(job->path);
                      if (known != job->scan->indexed.end()) {
                        job->already_indexed = true;
                        job->previous = known->second;
                        if (same_file_tuple(known->second, FileStat{.size = job->size, .mtime_ns = job->mtime_ns})) {
                          // Unchanged: never read the file again.
                          job->discard = true;
                          job->scan->skipped += 1;
                          close_job(ring2, std::move(job));
                          return;
                        }
                      }
                      if (job->size == 0) {
                        job->discard = true; // empty payload: nothing to index
                        close_job(ring2, std::move(job));
                        return;
                      }
                      if (!wants_derivatives(job->mime)) {
                        close_job(ring2, std::move(job)); // no payload read: video / unsupported
                        return;
                      }
                      job->session.emplace(job->size, job->mime);
                      read_chunk(ring2, std::move(job), 0);
                    });
      });
}

void close_job(dojio::RingEngine& engine, JobStatePtr job) {
  if (job->fd) {
    const dojio::FileDescriptor fd = job->fd;
    job->fd = dojio::FileDescriptor{};
    engine.submit(dojio::close(fd), [job](dojio::RingEngine& ring,
                                          dojio::Result<dojio::CloseResult>) mutable {
      finalize_job(ring, std::move(job));
    });
    return;
  }
  finalize_job(engine, std::move(job));
}

void finalize_job(dojio::RingEngine& engine, JobStatePtr job) {
  ScanStatePtr state = job->scan;
  const std::string filename = base_name(job->path);
  if (!job->discard) {
    DerivedImages derived;
    PhotoMetadata metadata;
    if (job->session.has_value()) {
      derived = to_derived_images(job->session->finish());
      const std::span<const std::uint8_t> staged = job->session->bytes();
      if (!staged.empty()) {
        metadata = extract_metadata(
            std::string_view{reinterpret_cast<const char*>(staged.data()), staged.size()}, job->mime);
      }
    } else {
      // Not read: videos keep their kind, unsupported pictures stay plain.
      derived.info.kind = starts_with(job->mime, "video/") ? AssetKind::Video : AssetKind::Other;
    }

    if (job->already_indexed) {
      Asset updated = job->previous; // keep id and user-editable fields
      apply_asset_content(updated, *state->config, state->user.id, job->path, filename, job->mime, state->user.data_dir,
                          job->mtime_ns, job->size, derived, metadata);
      if (state->db->put_asset(updated, job->previous).has_value()) {
        state->indexed[job->path] = updated;
        state->updated += 1;
      }
    } else {
      Asset asset;
      asset.id = random_uuid();
      apply_asset_content(asset, *state->config, state->user.id, job->path, filename, job->mime, state->user.data_dir,
                          job->mtime_ns, job->size, derived, metadata);
      if (state->db->put_asset(asset).has_value()) {
        state->indexed.emplace(job->path, asset);
        state->added += 1;
      }
    }
  }
  // Every inspected file advances the progress, including the discarded ones,
  // so `scanned` always reaches the counted total.
  state->scanned += 1;
  report_progress(state, filename);
  release_slot(engine, std::move(state));
}

} // namespace

Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                      const std::string& media_dir, const std::string& data_dir,
                                      const std::string& filename, std::string_view bytes,
                                      std::string_view mime_type, std::int64_t fallback_taken) {
  if (bytes.empty()) {
    return tl::unexpected("empty file");
  }
  const std::string dir = media_dir.empty() ? config.originals_dir : media_dir;
  if (const auto created = create_directories(dir); !created.has_value()) {
    return tl::unexpected(created.error());
  }

  std::string ext = file_extension(filename);
  if (ext.empty()) {
    ext = "bin";
  }
  std::string stem = base_name(filename);
  const auto dot = stem.find_last_of('.');
  if (dot != std::string::npos) {
    stem = stem.substr(0, dot);
  }
  if (stem.empty()) {
    stem = random_hex(4);
  }
  const std::string target = unique_target(dir, fmt::format("{}.{}", stem, ext));
  if (!write_file(target, bytes).has_value()) {
    return tl::unexpected(fmt::format("cannot write {}", target));
  }
  std::int64_t mtime_ns = 0;
  if (const auto info = stat_file(target); info.has_value()) {
    mtime_ns = info->mtime_ns;
  }
  Asset asset;
  asset.id = random_uuid();
  fill_asset(asset, config, owner_id, target, base_name(target), bytes, mime_type, fallback_taken, data_dir, mtime_ns);
  if (const auto saved = db.put_asset(asset); !saved.has_value()) {
    return tl::unexpected(saved.error());
  }
  return StoredAsset{.asset = std::move(asset), .duplicate = false};
}

void scan_directory(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                    std::string dir, ScanProgressFn* progress, ScanDoneFn on_done) {
  ScanStatePtr state = dojio::SharedValue<ScanState>::make();
  state->config = &config;
  state->db = &db;
  state->user = user;
  state->dir = std::move(dir);
  state->progress = progress;
  state->done = std::move(on_done);
  for (const auto& asset : db.all_assets(user.id)) {
    state->indexed.emplace(asset.original_path, asset);
  }
  if (state->dir.empty()) {
    finish_scan(std::move(state));
    return;
  }
  report_progress(state, state->dir); // phase 1: the total is not known yet
  start_count_walk(engine, std::move(state));
}

void scan_library(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                  ScanProgressFn* progress, ScanDoneFn on_done) {
  if (user.media_dir.empty()) {
    if (on_done) {
      on_done(ScanReport{});
    }
    return;
  }
  scan_directory(engine, config, db, user, user.media_dir, progress, std::move(on_done));
}

Result<ScanReport> scan_directory_wait(const Config& config, Database& db, const User& user, const std::string& dir,
                                       ScanProgressFn* progress) {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 1024});
  if (!engine.has_value()) {
    return tl::unexpected(fmt::format("io_uring unavailable: {}", engine.error().message));
  }
  Result<ScanReport> outcome = tl::unexpected(std::string{"scan did not complete"});
  bool done = false;
  ScanDoneFn on_done{[&outcome, &done](Result<ScanReport> result) {
    outcome = std::move(result);
    done = true;
  }};
  scan_directory(**engine, config, db, user, dir, progress, std::move(on_done));
  while (!done) {
    (**engine).process(dojio::RingEngine::ProcessMode::Batch);
  }
  return outcome;
}

Result<ScanReport> scan_library_wait(const Config& config, Database& db, const User& user,
                                     ScanProgressFn* progress) {
  return scan_directory_wait(config, db, user, user.media_dir, progress);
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
  if (const auto indexed = scan_library_wait(config, db, user, progress); !indexed.has_value()) {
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
    if (const auto indexed = scan_library_wait(config, db, *user, progress); !indexed.has_value()) {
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

Result<User> set_user_password(Database& db, std::string_view email, std::string_view password) {
  if (password.size() < 6) {
    return tl::unexpected("password must be at least 6 characters");
  }
  auto user = db.user_by_email(email);
  if (!user.has_value()) {
    return tl::unexpected(fmt::format("user {} not found", email));
  }
  user->password_hash = hash_password(password);
  user->set_flag(k_user_password_pending, false);
  if (const auto stored = db.put_user(*user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  return *user;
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
