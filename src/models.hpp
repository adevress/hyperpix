#pragma once

/// Persisted domain objects. Every value is serialized to a compact binary
/// record with a schema version byte, so RocksDB values stay small and the
/// format can evolve with an explicit migration point.

#include <bitset>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <tl/expected.hpp>

namespace hyperpix {

enum class AssetKind : std::uint8_t { Image = 0, Video = 1, Other = 2 };

/// Asset flag bit positions (one byte, no parallel booleans).
inline constexpr std::uint8_t k_asset_favorite = 0;
inline constexpr std::uint8_t k_asset_archived = 1;
inline constexpr std::uint8_t k_asset_trashed = 2;
inline constexpr std::uint8_t k_asset_live = 3;

inline constexpr std::uint8_t k_user_admin = 0;
/// Set while the account has no password: it cannot log in until an operator
/// sets one (`hyperpix user passwd`).
inline constexpr std::uint8_t k_user_password_pending = 1;

struct Exif {
  std::string make;
  std::string model;
  std::string lens;
  std::string software;
  std::string exposure_time;
  double f_number = 0.0;
  double focal_length = 0.0;
  std::int32_t iso = 0;
  double latitude = 0.0;
  double longitude = 0.0;
  std::string city;
  std::string country;
  std::string description;
  std::string date_time_original;
  /// True when the EXIF block carried a GPS position: (0, 0) is a real point
  /// in the Atlantic and must not be confused with "no location".
  bool gps_valid = false;
};

struct User {
  std::string id;
  std::string email;
  std::string name;
  std::string password_hash;
  std::uint8_t flags = 0;
  std::int64_t created_at = 0;
  std::string storage_label = "Local";
  /// Directory holding the account's photos and media (its collection).
  std::string media_dir;
  /// Directory holding Hyperpix-internal content for the account (thumbnails,
  /// previews, ...). Must be a different directory from `media_dir`.
  std::string data_dir;

  [[nodiscard]] bool is_admin() const { return (flags & (1U << k_user_admin)) != 0; }
  [[nodiscard]] bool password_pending() const { return (flags & (1U << k_user_password_pending)) != 0; }
  void set_flag(std::uint8_t bit, bool value) {
    flags = value ? static_cast<std::uint8_t>(flags | (1U << bit)) : static_cast<std::uint8_t>(flags & ~(1U << bit));
  }
};

struct Asset {
  std::string id;
  std::string owner_id;
  std::string original_name;
  std::string original_path;
  std::string mime_type;
  std::string thumbnail_path;
  std::string preview_path;
  std::uint64_t file_size = 0;
  /// Source-file tuple captured at the last indexing: size (`file_size`),
  /// modification time (ns since the epoch) and EXIF/metadata capture time
  /// (ms since the epoch). A rescan re-indexes a file only when one of them
  /// differs from the on-disk file, so an unchanged picture is never re-read.
  std::int64_t source_mtime_ns = 0;
  std::int64_t source_created_ms = 0;
  /// Optional camera-assigned unique id read from the picture metadata (EXIF
  /// ImageUniqueID). Empty when the picture carries none. Part of the identity
  /// tuple, hashes are never computed.
  std::string source_metadata_id;
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::int64_t taken_at = 0; // ms, used as the timeline sort key
  std::int64_t uploaded_at = 0;
  std::int64_t updated_at = 0;
  std::uint8_t flags = 0;
  AssetKind kind = AssetKind::Image;
  Exif exif;
  std::string description;
  std::int32_t rating = 0;
  std::vector<std::string> tags;

  [[nodiscard]] bool favorite() const { return (flags & (1U << k_asset_favorite)) != 0; }
  [[nodiscard]] bool archived() const { return (flags & (1U << k_asset_archived)) != 0; }
  [[nodiscard]] bool trashed() const { return (flags & (1U << k_asset_trashed)) != 0; }
  void set_flag(std::uint8_t bit, bool value) {
    flags = value ? static_cast<std::uint8_t>(flags | (1U << bit)) : static_cast<std::uint8_t>(flags & ~(1U << bit));
  }
};

struct Album {
  std::string id;
  std::string owner_id;
  std::string name;
  std::string description;
  std::string cover_asset_id;
  std::int64_t created_at = 0;
  std::int64_t updated_at = 0;
  bool shared = false;
};

enum class ShareType : std::uint8_t { Album = 0, Asset = 1 };

/// SharedLink boolean bit positions (one bitset, no parallel booleans).
inline constexpr std::uint8_t k_share_allow_upload = 0;
inline constexpr std::uint8_t k_share_show_exif = 1;

inline std::bitset<8> default_share_flags() {
  std::bitset<8> flags;
  flags.set(k_share_show_exif, true);
  return flags;
}

struct SharedLink {
  std::string id;
  std::string key;
  std::string owner_id;
  std::string target_id;
  std::string description;
  ShareType type = ShareType::Album;
  /// Boolean options, indexed by the k_share_* bit positions.
  std::bitset<8> flags = default_share_flags();
  std::int64_t created_at = 0;
  std::int64_t expires_at = 0; // 0 = never
  std::string password_hash;

  [[nodiscard]] bool allow_upload() const { return flags.test(k_share_allow_upload); }
  void set_allow_upload(bool value) { flags.set(k_share_allow_upload, value); }
  [[nodiscard]] bool show_exif() const { return flags.test(k_share_show_exif); }
  void set_show_exif(bool value) { flags.set(k_share_show_exif, value); }
};

struct Session {
  std::string token;
  std::string user_id;
  std::int64_t created_at = 0;
  std::int64_t expires_at = 0;
};

struct Activity {
  std::string id;
  std::string user_id;
  std::string action;
  std::string entity_type;
  std::string entity_id;
  std::string detail;
  std::int64_t created_at = 0;
};

using DecodeError = std::string;

[[nodiscard]] std::string encode_user(const User& value);
[[nodiscard]] tl::expected<User, DecodeError> decode_user(std::string_view data);

[[nodiscard]] std::string encode_asset(const Asset& value);
[[nodiscard]] tl::expected<Asset, DecodeError> decode_asset(std::string_view data);

[[nodiscard]] std::string encode_album(const Album& value);
[[nodiscard]] tl::expected<Album, DecodeError> decode_album(std::string_view data);

[[nodiscard]] std::string encode_share(const SharedLink& value);
[[nodiscard]] tl::expected<SharedLink, DecodeError> decode_share(std::string_view data);

[[nodiscard]] std::string encode_session(const Session& value);
[[nodiscard]] tl::expected<Session, DecodeError> decode_session(std::string_view data);

[[nodiscard]] std::string encode_activity(const Activity& value);
[[nodiscard]] tl::expected<Activity, DecodeError> decode_activity(std::string_view data);

} // namespace hyperpix
