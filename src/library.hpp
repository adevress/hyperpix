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
/// `updated` files that were already indexed but whose (path, mtime, size,
/// capture time) tuple changed on disk, and `skipped` files already indexed
/// with an unchanged tuple (they are not even re-read).
struct ScanReport {
  std::uint64_t added = 0;
  std::uint64_t updated = 0;
  std::uint64_t skipped = 0;
};

/// Stores one uploaded file. When media_dir is not empty the file is written
/// there, otherwise into the managed originals directory. Derived images go
/// into data_dir (the account's internal directory). `fallback_taken` is kept
/// for API compatibility and ignored: the capture time always comes from the
/// picture metadata, or is 0 (the "Time unknown" bucket).
[[nodiscard]] Result<StoredAsset> store_asset_bytes(const Config& config, Database& db, const std::string& owner_id,
                                                    const std::string& media_dir, const std::string& data_dir,
                                                    const std::string& filename, std::string_view bytes,
                                                    std::string_view mime_type = {}, std::int64_t fallback_taken = 0);

/// One step of a media-directory scan. `total` is 0 while the directory is
/// still being listed; afterwards it is the number of files to inspect.
/// `indexed` counts the assets newly added so far and `current` names the file
/// being processed.
struct ScanProgress {
  std::uint64_t scanned = 0;
  std::uint64_t total = 0;
  std::uint64_t indexed = 0;
  std::string current;
};

/// Optional sink for scan progress (the CLI wires it to a terminal progress
/// bar). A null argument disables reporting entirely.
using ScanProgressFn = UniqueFunction<void(const ScanProgress&)>;

/// Completion of an asynchronous scan: the report, or the error that stopped it.
using ScanDoneFn = UniqueFunction<void(Result<ScanReport>)>;

/// Asynchronous, continuation-passing-style scan of one media directory.
///
/// Every I/O runs on `engine` as dojio continuations (a recursive directory
/// listing, stat lanes and read lanes, all issued in parallel), so the call
/// never blocks. The CPU-bound part (decode, thumbnail, EXIF, checksum, RocksDB)
/// runs on a small thread pool and reports back through a dojio MPMC queue.
///
/// Identification is read-free: a file already indexed with the same
/// `(path, mtime, size)` tuple is skipped without ever being opened. A file
/// that changed is re-indexed in place (same asset id, album/tag/favorite kept);
/// a new file is added. New files do not compute a checksum for identification
/// (only the CPU stage checksums them, for the `ac:` index and upload naming).
/// `on_done` is invoked once, on the engine thread, with the added/updated/
/// skipped counts. `progress`, when non-null, must outlive the scan.
void scan_directory_async(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                         std::string dir, ScanProgressFn* progress, ScanDoneFn on_done);

/// Asynchronous scan of the user's media directory (completes with an empty
/// report when none is set).
void scan_library_async(dojio::RingEngine& engine, const Config& config, Database& db, const User& user,
                        ScanProgressFn* progress, ScanDoneFn on_done);

/// Creates a user with no password (chosen on first login) and indexes its
/// media directory as the collection. The email must be a valid email address;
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

/// Clears a user's password and re-arms the first-login welcome page, so the
/// password is chosen again through the GUI.
[[nodiscard]] Result<User> reset_user_password(Database& db, std::string_view email);

/// Deletes a user and their database records. Files under the user's collection
/// folder are left untouched; only managed originals are unlinked. Returns the
/// number of removed assets.
[[nodiscard]] Result<std::uint64_t> delete_user(const Config& config, Database& db, std::string_view email);

} // namespace hyperpix
