#pragma once

/// Library operations shared by the CLI and the HTTP layer.
///
/// A user is bound to a folder on the server (their collection): pictures that
/// already exist there are indexed in place, and every upload is written into
/// that folder. Users without a folder fall back to the managed originals
/// directory. Thumbnails/previews are always generated into the cache folder.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "config.hpp"
#include "db.hpp"
#include "models.hpp"
#include "util.hpp"

namespace hyperpix {

struct StoredAsset {
  Asset asset;
  bool duplicate = false;
};

/// Stores one uploaded file. When library_dir is not empty the file is written
/// there, otherwise into the managed originals directory. `fallback_taken` is
/// used when the payload carries no EXIF date (0 means "now").
[[nodiscard]] Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                                    const std::string& library_dir, const std::string& filename,
                                                    std::string_view bytes, std::string_view mime_type = {},
                                                    std::int64_t fallback_taken = 0);

/// Indexes in place every media file below dir that is not already part of the
/// user's library (matching on the absolute path). Returns the number of newly
/// indexed files.
[[nodiscard]] Result<std::uint64_t> sync_directory(const Config& config, Database& db, const User& user,
                                                   const std::string& dir);

/// Indexes the user's configured folder (a no-op when none is set).
[[nodiscard]] Result<std::uint64_t> sync_library(const Config& config, Database& db, const User& user);

/// Alias of sync_directory, kept for callers that import a specific folder.
[[nodiscard]] Result<std::uint64_t> import_directory(const Config& config, Database& db, const User& user,
                                                     const std::string& dir);

/// Creates a user with no password (chosen on first login) and indexes the
/// folder as their collection. The email is mandatory and must be a valid
/// email address; the folder is mandatory and must exist. The user's name is
/// the email address itself.
[[nodiscard]] Result<User> create_user(const Config& config, Database& db, std::string_view email,
                                       std::string_view folder, bool admin = false);

/// Changes a user's collection folder (mandatory) and re-indexes it. Existing
/// assets keep their file paths.
[[nodiscard]] Result<User> modify_user(const Config& config, Database& db, std::string_view email,
                                       std::string_view folder);

/// Makes every account name equal to its email (the naming rule), persisting
/// the fix-ups. Returns the number of records updated.
[[nodiscard]] std::uint64_t normalize_user_names(Database& db);

/// Clears a user's password and re-arms the first-login welcome page, so the
/// password is chosen again through the GUI.
[[nodiscard]] Result<User> reset_user_password(Database& db, std::string_view email);

/// Deletes a user and their database records. Files under the user's collection
/// folder are left untouched; only managed originals are unlinked. Returns the
/// number of removed assets.
[[nodiscard]] Result<std::uint64_t> delete_user(const Config& config, Database& db, std::string_view email);

} // namespace hyperpix
