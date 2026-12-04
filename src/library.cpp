#include "library.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <system_error>
#include <unordered_set>

#include <fmt/format.h>

#include "crypto.hpp"
#include "file_io.hpp"
#include "imaging.hpp"

namespace hyperpix {

namespace {

std::int64_t parse_exif_time(std::string_view value) {
  if (value.size() < 19) {
    return 0;
  }
  std::tm tm{};
  if (std::sscanf(std::string{value}.c_str(), "%d:%d:%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
                  &tm.tm_min, &tm.tm_sec) != 6) {
    return 0;
  }
  tm.tm_year -= 1900;
  tm.tm_mon -= 1;
  const std::time_t seconds = timegm(&tm);
  return static_cast<std::int64_t>(seconds) * 1000;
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

/// Writes the derived thumbnail/preview for an asset (into the cache folder).
void write_derived(const Config& config, Asset& asset, const DerivedImages& derived) {
  if (derived.thumbnail_jpeg.empty()) {
    return;
  }
  asset.thumbnail_path = fmt::format("{}/{}_thumb.jpg", config.thumbs_dir, asset.id);
  asset.preview_path = fmt::format("{}/{}_preview.jpg", config.thumbs_dir, asset.id);
  if (!write_file(asset.thumbnail_path, derived.thumbnail_jpeg).has_value() ||
      !write_file(asset.preview_path, derived.preview_jpeg).has_value()) {
    asset.thumbnail_path.clear();
    asset.preview_path.clear();
  }
}

/// Fills the common asset fields from raw bytes and the source path.
Asset build_asset(const Config& config, Database& db, const std::string& owner_id, const std::string& path,
                  const std::string& filename, std::string_view bytes, std::string_view mime,
                  std::int64_t fallback_taken) {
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
  asset.taken_at = fallback_taken > 0 ? fallback_taken : now_ms();
  asset.uploaded_at = now_ms();
  asset.updated_at = asset.uploaded_at;
  asset.exif = read_exif(bytes);
  if (!asset.exif.date_time_original.empty()) {
    if (const auto parsed = parse_exif_time(asset.exif.date_time_original); parsed > 0) {
      asset.taken_at = parsed;
    }
  }
  write_derived(config, asset, derived);
  (void)db;
  return asset;
}

bool is_media(std::string_view mime) { return starts_with(mime, "image/") || starts_with(mime, "video/"); }

} // namespace

Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                      const std::string& library_dir, const std::string& filename,
                                      std::string_view bytes, std::string_view mime_type, std::int64_t fallback_taken) {
  if (bytes.empty()) {
    return tl::unexpected("empty file");
  }
  const std::string checksum = sha256_hex(bytes);
  if (const auto existing = db.asset_by_checksum(owner_id, checksum);
      existing.has_value() && !existing->trashed()) {
    return StoredAsset{.asset = *existing, .duplicate = true};
  }
  const std::string dir = library_dir.empty() ? config.originals_dir : library_dir;
  std::error_code ignored;
  std::filesystem::create_directories(dir, ignored);
  std::filesystem::create_directories(config.thumbs_dir, ignored);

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
  Asset asset = build_asset(config, db, owner_id, target, base_name(target), bytes, mime_type, fallback_taken);
  if (const auto saved = db.put_asset(asset); !saved.has_value()) {
    return tl::unexpected(saved.error());
  }
  return StoredAsset{.asset = std::move(asset), .duplicate = false};
}

Result<std::uint64_t> sync_directory(const Config& config, Database& db, const User& user, const std::string& dir) {
  if (dir.empty()) {
    return 0;
  }
  std::error_code error;
  if (!std::filesystem::exists(dir, error) || !std::filesystem::is_directory(dir, error)) {
    return tl::unexpected(fmt::format("{} is not a directory", dir));
  }
  std::unordered_set<std::string> indexed;
  for (const auto& asset : db.all_assets(user.id)) {
    indexed.insert(asset.original_path);
  }
  std::error_code ignored;
  std::filesystem::create_directories(config.thumbs_dir, ignored);

  std::uint64_t added = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, error)) {
    if (error) {
      break;
    }
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string path = entry.path().string();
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
    std::int64_t mtime = 0;
    if (const auto write_time = std::filesystem::last_write_time(entry.path(), error); !error) {
      mtime = std::chrono::duration_cast<std::chrono::milliseconds>(write_time.time_since_epoch()).count();
    }
    Asset asset = build_asset(config, db, user.id, path, entry.path().filename().string(), *content, mime, mtime);
    if (db.put_asset(asset).has_value()) {
      indexed.insert(path);
      added += 1;
    }
  }
  return added;
}

Result<std::uint64_t> sync_library(const Config& config, Database& db, const User& user) {
  if (user.library_dir.empty()) {
    return 0;
  }
  return sync_directory(config, db, user, user.library_dir);
}

Result<std::uint64_t> import_directory(const Config& config, Database& db, const User& user, const std::string& dir) {
  return sync_directory(config, db, user, dir);
}

Result<User> create_user(const Config& config, Database& db, std::string_view email, std::string_view folder,
                         bool admin) {
  if (!is_valid_email(email)) {
    return tl::unexpected(fmt::format("'{}' is not a valid email address", email));
  }
  if (db.user_by_email(email).has_value()) {
    return tl::unexpected(fmt::format("user {} already exists", email));
  }
  if (folder.empty()) {
    return tl::unexpected("a collection folder is required (--folder)");
  }
  std::error_code error;
  if (!std::filesystem::exists(folder, error) || !std::filesystem::is_directory(folder, error)) {
    return tl::unexpected(fmt::format("{} is not a directory", folder));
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
  user.library_dir = std::string{folder};
  if (const auto stored = db.put_user(user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  if (const auto indexed = sync_library(config, db, user); !indexed.has_value()) {
    return tl::unexpected(indexed.error());
  }
  return user;
}

Result<User> modify_user(const Config& config, Database& db, std::string_view email, std::string_view folder) {
  auto user = db.user_by_email(email);
  if (!user.has_value()) {
    return tl::unexpected(fmt::format("user {} not found", email));
  }
  if (folder.empty()) {
    return tl::unexpected("a collection folder is required (--folder)");
  }
  std::error_code error;
  if (!std::filesystem::exists(folder, error) || !std::filesystem::is_directory(folder, error)) {
    return tl::unexpected(fmt::format("{} is not a directory", folder));
  }
  const bool folder_changed = folder != user->library_dir;
  user->library_dir = std::string{folder};
  user->name = user->email; // account names are email addresses
  if (const auto stored = db.put_user(*user); !stored.has_value()) {
    return tl::unexpected(stored.error());
  }
  if (folder_changed) {
    if (const auto indexed = sync_library(config, db, *user); !indexed.has_value()) {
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
