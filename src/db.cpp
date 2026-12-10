#include "db.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <utility>

#include <fmt/format.h>

#include "file_io.hpp"

namespace hyperpix {

namespace {

std::string be_u64(std::uint64_t value) {
  std::string out(8, '\0');
  for (std::uint32_t i = 0; i < 8; i += 1) {
    out[i] = static_cast<char>((value >> ((7 - i) * 8)) & 0xFF);
  }
  return out;
}

std::string inverted_rank(std::int64_t taken_at) {
  return be_u64(~static_cast<std::uint64_t>(taken_at));
}

/// Inverse of `inverted_rank`, reading the 8 big-endian bytes at `bytes`.
std::int64_t decode_rank(const char* bytes) {
  std::uint64_t value = 0;
  for (std::uint32_t i = 0; i < 8; i += 1) {
    value = (value << 8) | static_cast<unsigned char>(bytes[i]);
  }
  return static_cast<std::int64_t>(~value);
}

std::string rank_key(std::string_view prefix, std::string_view owner, std::int64_t taken_at,
                     std::string_view id) {
  return fmt::format("{}:{}:{}:{}", prefix, owner, inverted_rank(taken_at), id);
}

std::string view_prefix(AssetView view) {
  switch (view) {
  case AssetView::Favorites:
    return "af";
  case AssetView::Archived:
    return "ag";
  case AssetView::Trashed:
    return "at";
  case AssetView::Active:
  default:
    return "ao";
  }
}

std::string key_tail_id(std::string_view key) {
  const auto pos = key.rfind(':');
  return pos == std::string_view::npos ? std::string{} : std::string{key.substr(pos + 1)};
}

std::string status_error(const rocksdb::Status& status) {
  return status.ToString();
}

} // namespace

Database::Database(std::string path) : path_(std::move(path)) {}

Database::~Database() { close(); }

VoidResult Database::open() {
  (void)create_directories(path_);
  rocksdb::Options options;
  options.create_if_missing = true;
  options.OptimizeForPointLookup(64);
  options.compression = rocksdb::kLZ4Compression;
  rocksdb::DB* raw = nullptr;
  const auto status = rocksdb::DB::Open(options, path_, &raw);
  if (!status.ok()) {
    return tl::unexpected(fmt::format("open database {}: {}", path_, status.ToString()));
  }
  db_.reset(raw);
  return {};
}

void Database::close() { db_.reset(); }

VoidResult Database::write(rocksdb::WriteBatch& batch) {
  const auto status = db_->Write(rocksdb::WriteOptions{}, &batch);
  if (!status.ok()) {
    return tl::unexpected(status_error(status));
  }
  return {};
}

std::optional<std::string> Database::get(std::string_view key) {
  std::string value;
  const auto status = db_->Get(rocksdb::ReadOptions{}, rocksdb::Slice{key.data(), key.size()}, &value);
  if (status.IsNotFound()) {
    return std::nullopt;
  }
  if (!status.ok()) {
    return std::nullopt;
  }
  return value;
}

std::uint64_t Database::counter(std::string_view key) {
  const auto value = get(key);
  if (!value.has_value()) {
    return 0;
  }
  std::uint64_t result = 0;
  std::memcpy(&result, value->data(), std::min<std::size_t>(sizeof(result), value->size()));
  return result;
}

void Database::set_counter(rocksdb::WriteBatch& batch, std::string_view key, std::uint64_t value) {
  batch.Put(rocksdb::Slice{key.data(), key.size()}, rocksdb::Slice{reinterpret_cast<const char*>(&value), sizeof(value)});
}

// ---- users -----------------------------------------------------------------

VoidResult Database::put_user(const User& user) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Put("u:" + user.id, encode_user(user));
  batch.Put("ue:" + to_lower(user.email), user.id);
  return write(batch);
}

std::optional<User> Database::user(std::string_view id) {
  const auto data = get("u:" + std::string{id});
  if (!data.has_value()) {
    return std::nullopt;
  }
  auto decoded = decode_user(*data);
  if (!decoded.has_value()) {
    return std::nullopt;
  }
  return std::move(*decoded);
}

std::optional<User> Database::user_by_email(std::string_view email) {
  const auto id = get("ue:" + to_lower(email));
  if (!id.has_value()) {
    return std::nullopt;
  }
  return user(*id);
}

std::vector<User> Database::users() {
  std::vector<User> result;
  const auto prefix = std::string{"u:"};
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    auto decoded = decode_user(it->value().ToString());
    if (decoded.has_value()) {
      result.push_back(std::move(*decoded));
    }
  }
  return result;
}

VoidResult Database::erase_user(const User& user) {
  // Owned assets (and their files) must already be gone; clean up the rest.
  for (const auto& album : albums(user.id)) {
    (void)delete_album(album.id);
  }
  for (const auto& share : shares(user.id)) {
    delete_share(share.id);
  }
  {
    std::lock_guard lock{mutex_};
    rocksdb::WriteBatch batch;
    const std::string prefix = "se:";
    std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
    for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
      auto decoded = decode_session(it->value().ToString());
      if (decoded.has_value() && decoded->user_id == user.id) {
        batch.Delete(it->key());
      }
    }
    batch.Delete("u:" + user.id);
    batch.Delete("ue:" + to_lower(user.email));
    if (const auto result = write(batch); !result.has_value()) {
      return result;
    }
  }
  return {};
}

// ---- sessions --------------------------------------------------------------

VoidResult Database::put_session(const Session& session) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Put("se:" + session.token, encode_session(session));
  return write(batch);
}

std::optional<Session> Database::session(std::string_view token) {
  const auto data = get("se:" + std::string{token});
  if (!data.has_value()) {
    return std::nullopt;
  }
  auto decoded = decode_session(*data);
  if (!decoded.has_value()) {
    return std::nullopt;
  }
  return std::move(*decoded);
}

void Database::delete_session(std::string_view token) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Delete("se:" + std::string{token});
  (void)write(batch);
}

// ---- assets ----------------------------------------------------------------

void Database::remove_index(rocksdb::WriteBatch& batch, const Asset& asset) {
  batch.Delete(rank_key("ao", asset.owner_id, asset.taken_at, asset.id));
  batch.Delete(rank_key("af", asset.owner_id, asset.taken_at, asset.id));
  batch.Delete(rank_key("ag", asset.owner_id, asset.taken_at, asset.id));
  batch.Delete(rank_key("at", asset.owner_id, asset.taken_at, asset.id));
}

void Database::add_index(rocksdb::WriteBatch& batch, const Asset& asset) {
  AssetView view = AssetView::Active;
  if (asset.trashed()) {
    view = AssetView::Trashed;
  } else if (asset.archived()) {
    view = AssetView::Archived;
  }
  batch.Put(rank_key(view_prefix(view), asset.owner_id, asset.taken_at, asset.id), "");
  // favorites stay in the main timeline as well as in the favorites page
  if (!asset.trashed() && !asset.archived() && asset.favorite()) {
    batch.Put(rank_key(view_prefix(AssetView::Favorites), asset.owner_id, asset.taken_at, asset.id), "");
  }
}

void Database::apply_counters(rocksdb::WriteBatch& batch, const std::optional<Asset>& before,
                              const std::optional<Asset>& after) {
  struct Delta {
    std::int64_t assets = 0;
    std::int64_t bytes = 0;
    std::int64_t images = 0;
    std::int64_t videos = 0;
    std::int64_t trashed = 0;
  } delta;
  const auto accumulate = [&](const std::optional<Asset>& asset, std::int64_t sign) {
    if (!asset.has_value()) {
      return;
    }
    delta.assets += sign;
    delta.bytes += sign * static_cast<std::int64_t>(asset->file_size);
    if (asset->kind == AssetKind::Image) {
      delta.images += sign;
    } else if (asset->kind == AssetKind::Video) {
      delta.videos += sign;
    }
    if (asset->trashed()) {
      delta.trashed += sign;
    }
  };
  accumulate(before, -1);
  accumulate(after, 1);
  const std::string owner = after.has_value() ? after->owner_id : before->owner_id;
  const auto bump = [&](const std::string& key, std::int64_t change) {
    if (change == 0) {
      return;
    }
    const std::uint64_t current = counter(key);
    std::uint64_t next = 0;
    if (change > 0) {
      next = current + static_cast<std::uint64_t>(change);
    } else {
      const auto decrease = static_cast<std::uint64_t>(-change);
      next = current > decrease ? current - decrease : 0; // clamp: counters never underflow
    }
    set_counter(batch, key, next);
  };
  bump("ct:" + owner + ":assets", delta.assets);
  bump("cg:assets", delta.assets);
  bump("cb:" + owner + ":bytes", delta.bytes);
  bump("cg:bytes", delta.bytes);
  bump("ci:" + owner, delta.images);
  bump("cgi", delta.images);
  bump("cv:" + owner, delta.videos);
  bump("cgv", delta.videos);
  bump("cr:" + owner, delta.trashed);
  bump("cgr", delta.trashed);
}

VoidResult Database::put_asset(const Asset& asset, const std::optional<Asset>& previous) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  const auto existing = get("a:" + asset.id);
  std::optional<Asset> old;
  if (previous.has_value()) {
    old = *previous;
  } else if (existing.has_value()) {
    auto decoded = decode_asset(*existing);
    if (decoded.has_value()) {
      old = std::move(*decoded);
    }
  }
  if (old.has_value()) {
    remove_index(batch, *old);
  }
  batch.Put("a:" + asset.id, encode_asset(asset));
  add_index(batch, asset);
  apply_counters(batch, old, asset);
  return write(batch);
}

std::optional<Asset> Database::asset(std::string_view id) {
  const auto data = get("a:" + std::string{id});
  if (!data.has_value()) {
    return std::nullopt;
  }
  auto decoded = decode_asset(*data);
  if (!decoded.has_value()) {
    return std::nullopt;
  }
  return std::move(*decoded);
}

std::vector<Asset> Database::assets(std::string_view owner_id, AssetView view, std::string_view cursor,
                                    std::uint64_t limit) {
  std::vector<Asset> result;
  const std::string base = view_prefix(view) + ":" + std::string{owner_id} + ":";
  std::string start = base;
  std::string cursor_key;
  if (!cursor.empty()) {
    if (const auto cursor_asset = asset(cursor); cursor_asset.has_value()) {
      cursor_key = base + inverted_rank(cursor_asset->taken_at) + ":" + cursor_asset->id;
      start = cursor_key;
    }
  }
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  it->Seek(start);
  if (!cursor_key.empty() && it->Valid() && it->key().ToString() == cursor_key) {
    it->Next();
  }
  for (; it->Valid() && it->key().starts_with(base) && result.size() < limit; it->Next()) {
    const auto id = key_tail_id(it->key().ToString());
    if (const auto value = asset(id); value.has_value()) {
      result.push_back(std::move(*value));
    }
  }
  return result;
}

std::uint64_t Database::day_asset_count(std::string_view owner_id, AssetView view, std::int64_t taken_at) {
  const std::string base = view_prefix(view) + ":" + std::string{owner_id} + ":";
  const std::int64_t day_start = day_number(taken_at) * 86'400'000;
  const std::int64_t day_end = day_start + 86'400'000; // exclusive
  // The index is descending by taken_at, so the newest item of the day has the
  // smallest rank key: seek there and count down to the day boundary.
  const std::string start = base + inverted_rank(day_end - 1);
  std::uint64_t count = 0;
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(start); it->Valid() && it->key().starts_with(base); it->Next()) {
    const std::string key = it->key().ToString();
    if (decode_rank(key.data() + base.size()) < day_start) {
      break;
    }
    count += 1;
  }
  return count;
}

std::vector<Asset> Database::all_assets(std::string_view owner_id) {
  std::vector<Asset> result;
  const std::string prefix = "a:";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    auto decoded = decode_asset(it->value().ToString());
    if (decoded.has_value() && decoded->owner_id == owner_id) {
      result.push_back(std::move(*decoded));
    }
  }
  std::sort(result.begin(), result.end(),
            [](const Asset& a, const Asset& b) { return a.taken_at > b.taken_at; });
  return result;
}

VoidResult Database::update_asset(const Asset& asset) {
  const auto previous = this->asset(asset.id);
  return put_asset(asset, previous);
}

VoidResult Database::remove_asset(const Asset& asset) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  remove_index(batch, asset);
  batch.Delete("a:" + asset.id);
  apply_counters(batch, asset, std::nullopt);
  std::vector<std::string> album_ids;
  const std::string album_prefix = "ax:" + asset.id + ":";
  {
    std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
    for (it->Seek(album_prefix); it->Valid() && it->key().starts_with(album_prefix); it->Next()) {
      album_ids.push_back(it->key().ToString().substr(album_prefix.size()));
    }
  }
  for (const auto& album_id : album_ids) {
    batch.Delete("ax:" + asset.id + ":" + album_id);
    batch.Delete("aa:" + album_id + ":" + inverted_rank(asset.taken_at) + ":" + asset.id);
  }
  return write(batch);
}

std::vector<Asset> Database::duplicate_assets(std::string_view owner_id) {
  // Hash-free duplicate detection: two assets are considered the same picture
  // when their content identity matches (resolution, capture time, optional
  // camera unique id and byte size). Name and mtime are deliberately excluded,
  // so a re-imported or copied picture is reported as a duplicate.
  std::vector<Asset> result;
  std::unordered_map<std::string, std::string> seen;
  for (auto& asset : all_assets(owner_id)) {
    if (asset.trashed()) {
      continue;
    }
    const std::string key =
        fmt::format("{}|{}x{}|{}|{}|{}", asset.file_size, asset.width, asset.height, asset.source_created_ms,
                    asset.source_metadata_id, static_cast<std::int32_t>(asset.kind));
    const auto [it, inserted] = seen.emplace(key, asset.id);
    if (!inserted) {
      result.push_back(asset);
    }
  }
  return result;
}

// ---- albums ----------------------------------------------------------------

VoidResult Database::put_album(const Album& album, const std::optional<Album>& previous) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  if (previous.has_value()) {
    batch.Delete("alo:" + previous->owner_id + ":" + inverted_rank(previous->created_at) + ":" + previous->id);
  }
  batch.Put("al:" + album.id, encode_album(album));
  batch.Put("alo:" + album.owner_id + ":" + inverted_rank(album.created_at) + ":" + album.id, "");
  return write(batch);
}

std::optional<Album> Database::album(std::string_view id) {
  const auto data = get("al:" + std::string{id});
  if (!data.has_value()) {
    return std::nullopt;
  }
  auto decoded = decode_album(*data);
  if (!decoded.has_value()) {
    return std::nullopt;
  }
  return std::move(*decoded);
}

std::vector<Album> Database::albums(std::string_view owner_id) {
  std::vector<Album> result;
  const std::string prefix = "alo:" + std::string{owner_id} + ":";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    const auto id = key_tail_id(it->key().ToString());
    if (const auto value = album(id); value.has_value()) {
      result.push_back(std::move(*value));
    }
  }
  return result;
}

VoidResult Database::delete_album(std::string_view id) {
  std::lock_guard lock{mutex_};
  const auto value = album(id);
  if (!value.has_value()) {
    return {};
  }
  rocksdb::WriteBatch batch;
  batch.Delete("al:" + std::string{id});
  batch.Delete("alo:" + value->owner_id + ":" + inverted_rank(value->created_at) + ":" + std::string{id});
  const std::string prefix = "aa:" + std::string{id} + ":";
  std::vector<std::string> asset_keys;
  {
    std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
    for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
      const auto key = it->key().ToString();
      asset_keys.push_back(key_tail_id(key));
      batch.Delete(key);
    }
  }
  for (const auto& asset_id : asset_keys) {
    batch.Delete("ax:" + asset_id + ":" + std::string{id});
  }
  return write(batch);
}

VoidResult Database::add_to_album(std::string_view album_id, std::string_view asset_id) {
  const auto value = asset(asset_id);
  if (!value.has_value()) {
    return tl::unexpected("unknown asset");
  }
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Put("aa:" + std::string{album_id} + ":" + inverted_rank(value->taken_at) + ":" + std::string{asset_id}, "");
  batch.Put("ax:" + std::string{asset_id} + ":" + std::string{album_id}, "");
  return write(batch);
}

VoidResult Database::remove_from_album(std::string_view album_id, std::string_view asset_id) {
  const auto value = asset(asset_id);
  if (!value.has_value()) {
    return tl::unexpected("unknown asset");
  }
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Delete("aa:" + std::string{album_id} + ":" + inverted_rank(value->taken_at) + ":" + std::string{asset_id});
  batch.Delete("ax:" + std::string{asset_id} + ":" + std::string{album_id});
  return write(batch);
}

bool Database::album_contains(std::string_view album_id, std::string_view asset_id) {
  return get("ax:" + std::string{asset_id} + ":" + std::string{album_id}).has_value();
}

std::vector<Asset> Database::album_assets(std::string_view album_id) {
  std::vector<Asset> result;
  const std::string prefix = "aa:" + std::string{album_id} + ":";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    const auto id = key_tail_id(it->key().ToString());
    if (const auto value = asset(id); value.has_value()) {
      result.push_back(std::move(*value));
    }
  }
  return result;
}

std::optional<Asset> Database::album_cover(const Album& album) {
  if (!album.cover_asset_id.empty()) {
    if (const auto cover = asset(album.cover_asset_id); cover.has_value()) {
      return cover;
    }
  }
  const auto assets_in_album = album_assets(album.id);
  if (assets_in_album.empty()) {
    return std::nullopt;
  }
  return assets_in_album.front();
}

// ---- shares ----------------------------------------------------------------

VoidResult Database::put_share(const SharedLink& share) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Put("sl:" + share.id, encode_share(share));
  batch.Put("slk:" + share.key, share.id);
  batch.Put("slo:" + share.owner_id + ":" + inverted_rank(share.created_at) + ":" + share.id, "");
  return write(batch);
}

std::optional<SharedLink> Database::share(std::string_view id) {
  const auto data = get("sl:" + std::string{id});
  if (!data.has_value()) {
    return std::nullopt;
  }
  auto decoded = decode_share(*data);
  if (!decoded.has_value()) {
    return std::nullopt;
  }
  return std::move(*decoded);
}

std::optional<SharedLink> Database::share_by_key(std::string_view key) {
  const auto id = get("slk:" + std::string{key});
  if (!id.has_value()) {
    return std::nullopt;
  }
  return share(*id);
}

std::vector<SharedLink> Database::shares(std::string_view owner_id) {
  std::vector<SharedLink> result;
  const std::string prefix = "slo:" + std::string{owner_id} + ":";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    const auto id = key_tail_id(it->key().ToString());
    if (auto value = share(id); value.has_value()) {
      result.push_back(std::move(*value));
    }
  }
  return result;
}

void Database::delete_share(std::string_view id) {
  std::lock_guard lock{mutex_};
  const auto value = share(id);
  if (!value.has_value()) {
    return;
  }
  rocksdb::WriteBatch batch;
  batch.Delete("sl:" + std::string{id});
  batch.Delete("slk:" + value->key);
  batch.Delete("slo:" + value->owner_id + ":" + inverted_rank(value->created_at) + ":" + std::string{id});
  (void)write(batch);
}

// ---- activities ------------------------------------------------------------

void Database::log(const Activity& activity) {
  std::lock_guard lock{mutex_};
  rocksdb::WriteBatch batch;
  batch.Put("act:" + activity.user_id + ":" + inverted_rank(activity.created_at) + ":" + activity.id,
            encode_activity(activity));
  (void)write(batch);
}

std::vector<Activity> Database::activities(std::string_view owner_id, std::uint64_t limit) {
  std::vector<Activity> result;
  const std::string prefix = "act:" + std::string{owner_id} + ":";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix) && result.size() < limit; it->Next()) {
    auto decoded = decode_activity(it->value().ToString());
    if (decoded.has_value()) {
      result.push_back(std::move(*decoded));
    }
  }
  return result;
}

std::vector<Activity> Database::all_activities(std::uint64_t limit) {
  std::vector<Activity> result;
  const std::string prefix = "act:";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix) && result.size() < limit; it->Next()) {
    auto decoded = decode_activity(it->value().ToString());
    if (decoded.has_value()) {
      result.push_back(std::move(*decoded));
    }
  }
  return result;
}

// ---- aggregates ------------------------------------------------------------

Stats Database::stats(std::string_view owner_id) {
  Stats value;
  value.assets = counter("ct:" + std::string{owner_id} + ":assets");
  value.images = counter("ci:" + std::string{owner_id});
  value.videos = counter("cv:" + std::string{owner_id});
  value.trashed = counter("cr:" + std::string{owner_id});
  value.bytes = counter("cb:" + std::string{owner_id} + ":bytes");
  value.albums = static_cast<std::uint64_t>(albums(owner_id).size());
  return value;
}

std::vector<std::pair<std::string, Stats>> Database::all_stats() {
  std::vector<std::pair<std::string, Stats>> result;
  for (const auto& user : users()) {
    result.emplace_back(user.email, stats(user.id));
  }
  return result;
}

std::uint64_t Database::expired_trash_count(std::int64_t older_than_ms) {
  std::uint64_t count = 0;
  const std::string prefix = "at:";
  std::unique_ptr<rocksdb::Iterator> it{db_->NewIterator(rocksdb::ReadOptions{})};
  for (it->Seek(prefix); it->Valid() && it->key().starts_with(prefix); it->Next()) {
    const auto id = key_tail_id(it->key().ToString());
    if (const auto value = asset(id); value.has_value() && value->updated_at < older_than_ms) {
      count += 1;
    }
  }
  return count;
}

} // namespace hyperpix
