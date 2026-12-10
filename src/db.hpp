#pragma once

/// RocksDB persistence: users, sessions, assets with timeline indexes, albums,
/// shared links, activities, and aggregate counters. RocksDB itself is thread
/// safe; the compound read-modify-write helpers are serialized with a mutex.

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/write_batch.h>

#include "models.hpp"
#include "util.hpp"

namespace hyperpix {

enum class AssetView : std::uint8_t { Active = 0, Favorites = 1, Archived = 2, Trashed = 3 };

struct Stats {
  std::uint64_t assets = 0;
  std::uint64_t images = 0;
  std::uint64_t videos = 0;
  std::uint64_t trashed = 0;
  std::uint64_t bytes = 0;
  std::uint64_t albums = 0;
};

class Database {
public:
  explicit Database(std::string path);
  ~Database();
  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;

  [[nodiscard]] VoidResult open();
  void close();

  // ---- users -------------------------------------------------------------
  VoidResult put_user(const User& user);
  [[nodiscard]] std::optional<User> user(std::string_view id);
  [[nodiscard]] std::optional<User> user_by_email(std::string_view email);
  [[nodiscard]] std::vector<User> users();
  /// Removes the user's sessions, albums and shared links and the user record
  /// itself. Owned assets must be removed by the caller (which also unlinks the
  /// files) beforehand.
  VoidResult erase_user(const User& user);

  // ---- sessions ----------------------------------------------------------
  VoidResult put_session(const Session& session);
  [[nodiscard]] std::optional<Session> session(std::string_view token);
  void delete_session(std::string_view token);

  // ---- assets ------------------------------------------------------------
  VoidResult put_asset(const Asset& asset, const std::optional<Asset>& previous = std::nullopt);
  [[nodiscard]] std::optional<Asset> asset(std::string_view id);
  [[nodiscard]] std::vector<Asset> assets(std::string_view owner_id, AssetView view, std::string_view cursor,
                                          std::uint64_t limit);
  /// Number of assets of a view that share `taken_at`'s UTC day. Counts index
  /// keys only (no value reads), so it is cheap even for a very large day.
  [[nodiscard]] std::uint64_t day_asset_count(std::string_view owner_id, AssetView view, std::int64_t taken_at);
  [[nodiscard]] std::vector<Asset> all_assets(std::string_view owner_id);
  [[nodiscard]] std::vector<Asset> album_assets(std::string_view album_id);
  VoidResult update_asset(const Asset& asset);
  VoidResult remove_asset(const Asset& asset);
  [[nodiscard]] std::vector<Asset> duplicate_assets(std::string_view owner_id);

  // ---- albums ------------------------------------------------------------
  VoidResult put_album(const Album& album, const std::optional<Album>& previous = std::nullopt);
  [[nodiscard]] std::optional<Album> album(std::string_view id);
  [[nodiscard]] std::vector<Album> albums(std::string_view owner_id);
  VoidResult delete_album(std::string_view id);
  VoidResult add_to_album(std::string_view album_id, std::string_view asset_id);
  VoidResult remove_from_album(std::string_view album_id, std::string_view asset_id);
  [[nodiscard]] bool album_contains(std::string_view album_id, std::string_view asset_id);
  [[nodiscard]] std::optional<Asset> album_cover(const Album& album);

  // ---- shared links ------------------------------------------------------
  VoidResult put_share(const SharedLink& share);
  [[nodiscard]] std::optional<SharedLink> share(std::string_view id);
  [[nodiscard]] std::optional<SharedLink> share_by_key(std::string_view key);
  [[nodiscard]] std::vector<SharedLink> shares(std::string_view owner_id);
  void delete_share(std::string_view id);

  // ---- activities --------------------------------------------------------
  void log(const Activity& activity);
  [[nodiscard]] std::vector<Activity> activities(std::string_view owner_id, std::uint64_t limit);
  [[nodiscard]] std::vector<Activity> all_activities(std::uint64_t limit);

  // ---- aggregates --------------------------------------------------------
  [[nodiscard]] Stats stats(std::string_view owner_id);
  [[nodiscard]] std::vector<std::pair<std::string, Stats>> all_stats();

  // ---- maintenance -------------------------------------------------------
  [[nodiscard]] std::uint64_t expired_trash_count(std::int64_t older_than_ms);

private:
  VoidResult write(rocksdb::WriteBatch& batch);
  [[nodiscard]] std::optional<std::string> get(std::string_view key);
  void remove_index(rocksdb::WriteBatch& batch, const Asset& asset);
  void add_index(rocksdb::WriteBatch& batch, const Asset& asset);
  void apply_counters(rocksdb::WriteBatch& batch, const std::optional<Asset>& before,
                      const std::optional<Asset>& after);
  [[nodiscard]] std::uint64_t counter(std::string_view key);
  void set_counter(rocksdb::WriteBatch& batch, std::string_view key, std::uint64_t value);

  std::string path_;
  std::unique_ptr<rocksdb::DB> db_;
  std::mutex mutex_;
};

} // namespace hyperpix
