#include "library.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <bitset>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory_resource>
#include <system_error>
#include <unordered_set>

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
      dojio::SharedValue<DirectoryCheck>::make(std::pmr::new_delete_resource());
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
  if (derived.thumbnail_jpeg.empty()) {
    return;
  }
  const std::string root = derived_root(config, data_dir);
  (void)create_directories(root);
  asset.thumbnail_path = fmt::format("{}/{}_thumb.jpg", root, asset.id);
  asset.preview_path = fmt::format("{}/{}_preview.jpg", root, asset.id);
  if (!write_file(asset.thumbnail_path, derived.thumbnail_jpeg).has_value() ||
      !write_file(asset.preview_path, derived.preview_jpeg).has_value()) {
    asset.thumbnail_path.clear();
    asset.preview_path.clear();
  }
}

/// Fills the common asset fields from raw bytes and the source path. `data_dir`
/// is the account's internal directory, where derived images are written.
Asset build_asset(const Config& config, Database& db, const std::string& owner_id, const std::string& path,
                  const std::string& filename, std::string_view bytes, std::string_view mime,
                  std::int64_t fallback_taken, const std::string& data_dir) {
  const DerivedImages derived = derive_images(bytes, mime);
  Asset asset;
  asset.id = random_uuid();
  asset.owner_id = owner_id;
  asset.original_name = filename;
  asset.original_path = path;
  asset.mime_type = mime.empty() ? mime_type_for(filename) : std::string{mime};
  asset.checksum = sha256_hex(bytes);
  asset.file_size = bytes.size();
  asset.width = derived.info.width;
  asset.height = derived.info.height;
  asset.kind = derived.info.kind;
  // The capture time is read from the picture metadata itself (EXIF
  // DateTimeOriginal / HEIF Exif); the file mtime is not a capture time. No
  // capture time puts the asset in the "Time unknown" bucket.
  const PhotoMetadata metadata = extract_metadata(bytes, mime);
  asset.taken_at = metadata.created_at_ms();
  asset.uploaded_at = now_ms();
  asset.updated_at = asset.uploaded_at;
  asset.exif = read_exif(bytes, mime);
  (void)fallback_taken;
  write_derived(config, data_dir, asset, derived);
  (void)db;
  return asset;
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
  const std::string checksum = sha256_hex(bytes);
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
  Asset asset = build_asset(config, db, owner_id, target, base_name(target), bytes, mime_type, fallback_taken, data_dir);
  if (const auto saved = db.put_asset(asset); !saved.has_value()) {
    return tl::unexpected(saved.error());
  }
  return StoredAsset{.asset = std::move(asset), .duplicate = false};
}

Result<std::uint64_t> sync_directory(const Config& config, Database& db, const User& user, const std::string& dir,
                                     ScanProgressFn* progress) {
  if (dir.empty()) {
    return 0;
  }
  std::error_code error;
  if (!std::filesystem::exists(dir, error) || !std::filesystem::is_directory(dir, error)) {
    return tl::unexpected(fmt::format("{} is not a directory", dir));
  }
  auto report = [progress](std::uint64_t scanned, std::uint64_t total, std::uint64_t indexed, std::string current) {
    if (progress != nullptr && *progress) {
      (*progress)(ScanProgress{
          .scanned = scanned, .total = total, .indexed = indexed, .current = std::move(current)});
    }
  };
  report(0, 0, 0, dir); // the directory listing phase: total not known yet
  std::unordered_set<std::string> indexed;
  for (const auto& asset : db.all_assets(user.id)) {
    indexed.insert(asset.original_path);
  }
  const auto paths = list_directory_recursive(dir);
  if (!paths.has_value()) {
    return tl::unexpected(paths.error());
  }
  const std::uint64_t total = paths->size();
  std::uint64_t added = 0;
  std::uint64_t scanned = 0;
  for (const auto& path : *paths) {
    scanned += 1;
    // Report the file before the (potentially slow) read and thumbnail pass.
    report(scanned, total, added, base_name(path));
    if (indexed.count(path) != 0) {
      continue;
    }
    const std::string mime = mime_type_for(path);
    if (!is_media(mime)) {
      continue;
    }
    const auto content = read_file(path);
    if (!content.has_value() || content->empty()) {
      continue;
    }
    if (const auto existing = db.asset_by_checksum(user.id, sha256_hex(*content));
        existing.has_value() && !existing->trashed()) {
      indexed.insert(path); // same content already indexed elsewhere
      continue;
    }
    const std::string filename = std::filesystem::path(path).filename().string();
    Asset asset = build_asset(config, db, user.id, path, filename, *content, mime, 0, user.data_dir);
    if (db.put_asset(asset).has_value()) {
      indexed.insert(path);
      added += 1;
    }
  }
  report(scanned, total, added, {});
  return added;
}

Result<std::uint64_t> sync_library(const Config& config, Database& db, const User& user, ScanProgressFn* progress) {
  if (user.media_dir.empty()) {
    return 0;
  }
  return sync_directory(config, db, user, user.media_dir, progress);
}

Result<std::uint64_t> import_directory(const Config& config, Database& db, const User& user, const std::string& dir,
                                       ScanProgressFn* progress) {
  return sync_directory(config, db, user, dir, progress);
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
  if (const auto indexed = sync_library(config, db, user, progress); !indexed.has_value()) {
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
    if (const auto indexed = sync_library(config, db, *user, progress); !indexed.has_value()) {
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
