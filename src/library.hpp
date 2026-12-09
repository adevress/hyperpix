#pragma once

/// Library operations shared by the CLI and the HTTP layer.
///
/// A user is bound to a folder on the server (their collection): pictures that
/// already exist there are indexed in place, and every upload is written into
/// that folder. Users without a folder fall back to the managed originals
/// directory. Thumbnails/previews are always generated into the cache folder.
///
/// Scanning is fully asynchronous: `scan_directory` / `scan_library` are
/// continuation-passing-style over a single dojio engine, single-threaded and
/// queue-free. Two asynchronous wait wrappers (`*_wait`) drive a private engine
/// to completion for callers that are synchronous by nature (the CLI, tests).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "config.hpp"
#include "db.hpp"
#include "models.hpp"
#include "unique_function.hpp"
#include "util.hpp"

namespace dojio {
class RingEngine;
} // namespace dojio

namespace hyperpix {

struct StoredAsset {
  Asset asset;
  bool duplicate = false;
};

/// Outcome of a media-directory scan. `added` counts files newly indexed,
/// `updated` files that were already indexed but whose (mtime, size) tuple
/// changed on disk, and `skipped` files already indexed with an unchanged tuple
/// (they are not even opened).
struct ScanReport {
  std::uint64_t added = 0;
  std::uint64_t updated = 0;
  std::uint64_t skipped = 0;
};

/// Stores one uploaded file. When media_dir is not empty the file is written
/// there, otherwise into the managed originals directory. Derived images go
/// into data_dir (the account's internal directory). The capture time always
/// comes from the picture metadata, or is 0 (the "Time unknown" bucket).
[[nodiscard]] Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                                    const std::string& media_dir, const std::string& data_dir,
                                                    const std::string& filename, std::string_view bytes,
                                                    std::string_view mime_type = {}, std::int64_t fallback_taken = 0);

/// One step of a media-directory scan. `total` is 0 while the first,
/// counting listing is still running; afterwards it is the number of media
/// files to inspect. `scanned` counts inspected files and `indexed` counts the
/// assets added or updated so far; `current` names the file being processed.
struct ScanProgress {
  std::uint64_t scanned = 0;
  std::uint64_t total = 0;
  std::uint64_t indexed = 0;
  std::string current;
};

/// Optional sink for scan progress (the CLI wires it to a terminal progress
/// bar). A null argument disables reporting entirely. It must outlive the scan.
using ScanProgressFn = UniqueFunction<void(const ScanProgress&)>;

/// Completion of an asynchronous scan: the report, or the error that stopped it.
/// Always invoked exactly once, on the engine thread.
using ScanDoneFn = UniqueFunction<void(Result<ScanReport>)>;

/// Asynchronously indexes in place every media file below `dir`, on `engine`.
///
/// The scan is one single-threaded continuation-passing pipeline: a first
/// recursive listing counts the media files (the progress total), then a second
/// interruptible listing drives the scan. At most 64 files are in flight at any
/// time, bounded by a dojio limiter; when all slots are busy the listing pauses
/// (the RecursiveDirHandle is moved out) and resumes when a slot frees, so no
/// path queue is ever built. Each picture is read in 256 KiB chunks through
/// dojio and fed to an imagekit DecodeSession, so no whole image is ever held in
/// memory. Files already indexed with the same (mtime, size) tuple are skipped
/// without being opened.
///
/// `config` and `db` must outlive the scan. `progress` (when non-null) must
/// outlive the scan. `on_done` is invoked once with the added/updated/skipped
/// counts, or the error that stopped the scan. `user` is copied into the scan.
void scan_directory(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                    std::string dir, ScanProgressFn* progress, ScanDoneFn on_done);

/// Asynchronous scan of the user's media directory (an empty report when none is
/// set).
void scan_library(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                  ScanProgressFn* progress, ScanDoneFn on_done);

/// Drives a private engine until the scan completes and returns its report.
/// Convenience for synchronous callers (the CLI, tests); the scanning itself is
/// the exact same asynchronous pipeline as scan_directory.
[[nodiscard]] Result<ScanReport> scan_directory_wait(const Config& config, Database& db, const User& user,
                                                     const std::string& dir, ScanProgressFn* progress = nullptr);
[[nodiscard]] Result<ScanReport> scan_library_wait(const Config& config, Database& db, const User& user,
                                                   ScanProgressFn* progress = nullptr);

/// Creates a user with no password and indexes its media directory as the
/// collection. The account cannot log in until a password is set with
/// set_user_password (the `hyperpix user passwd` command). The email must be a
/// valid email address;
/// media_dir (photos and media) and data_dir (internal content, e.g.
/// thumbnails) are both mandatory, must exist with read/write/search rights and
/// must be different, non-overlapping directories. The user's name is the email
/// address itself.
[[nodiscard]] Result<User> create_user(const Config& config, Database& db, std::string_view email,
                                       std::string_view media_dir, std::string_view data_dir,
                                       bool admin = false, ScanProgressFn* progress = nullptr);

/// Changes a user's media and data directories (both mandatory, validated with
/// dojio) and re-indexes the media directory. Existing assets keep their file
/// paths.
[[nodiscard]] Result<User> modify_user(const Config& config, Database& db, std::string_view email,
                                       std::string_view media_dir, std::string_view data_dir,
                                       ScanProgressFn* progress = nullptr);

/// Makes every account name equal to its email (the naming rule), persisting
/// the fix-ups. Returns the number of records updated.
[[nodiscard]] std::uint64_t normalize_user_names(Database& db);

/// Sets (or changes) a user's password. The password must be at least 6
/// characters. Clears the password-pending flag, so the account can log in.
[[nodiscard]] Result<User> set_user_password(Database& db, std::string_view email, std::string_view password);

/// Clears a user's password, so the account can no longer log in until an
/// operator sets a new one with set_user_password (`hyperpix user passwd`).
[[nodiscard]] Result<User> reset_user_password(Database& db, std::string_view email);

/// Deletes a user and their database records. Files under the user's collection
/// folder are left untouched; only managed originals are unlinked. Returns the
/// number of removed assets.
[[nodiscard]] Result<std::uint64_t> delete_user(const Config& config, Database& db, std::string_view email);

} // namespace hyperpix
