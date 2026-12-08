#include "models.hpp"

#include <bit>
#include <cstring>
#include <limits>

namespace hyperpix {

namespace {

constexpr std::uint8_t k_schema_version = 6;

class Encoder {
public:
  void u8(std::uint8_t value) { data_.push_back(static_cast<char>(value)); }
  void u32(std::uint32_t value) {
    for (std::uint32_t i = 0; i < 4; i += 1) {
      data_.push_back(static_cast<char>((value >> (i * 8)) & 0xFF));
    }
  }
  void u64(std::uint64_t value) {
    for (std::uint32_t i = 0; i < 8; i += 1) {
      data_.push_back(static_cast<char>((value >> (i * 8)) & 0xFF));
    }
  }
  void i64(std::int64_t value) { u64(static_cast<std::uint64_t>(value)); }
  void f64(double value) { u64(std::bit_cast<std::uint64_t>(value)); }
  void i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
  void boolean(bool value) { u8(value ? 1 : 0); }
  void str(std::string_view value) {
    u32(static_cast<std::uint32_t>(value.size()));
    data_.append(value.data(), value.size());
  }
  void optional_str(const std::string& value) {
    boolean(!value.empty());
    if (!value.empty()) {
      str(value);
    }
  }
  void strings(const std::vector<std::string>& values) {
    u32(static_cast<std::uint32_t>(values.size()));
    for (const auto& value : values) {
      str(value);
    }
  }
  [[nodiscard]] std::string take() { return std::move(data_); }

private:
  std::string data_;
};

class Decoder {
public:
  explicit Decoder(std::string_view data) : data_(data) {}
  void u8(std::uint8_t& out) {
    if (!need(1)) {
      return;
    }
    out = static_cast<std::uint8_t>(data_[pos_]);
    pos_ += 1;
  }
  void u32(std::uint32_t& out) {
    if (!need(4)) {
      return;
    }
    out = 0;
    for (std::uint32_t i = 0; i < 4; i += 1) {
      out |= static_cast<std::uint32_t>(static_cast<unsigned char>(data_[pos_ + i])) << (i * 8);
    }
    pos_ += 4;
  }
  void u64(std::uint64_t& out) {
    if (!need(8)) {
      return;
    }
    out = 0;
    for (std::uint32_t i = 0; i < 8; i += 1) {
      out |= static_cast<std::uint64_t>(static_cast<unsigned char>(data_[pos_ + i])) << (i * 8);
    }
    pos_ += 8;
  }
  void i64(std::int64_t& out) {
    std::uint64_t raw = 0;
    u64(raw);
    out = static_cast<std::int64_t>(raw);
  }
  void f64(double& out) {
    std::uint64_t raw = 0;
    u64(raw);
    out = std::bit_cast<double>(raw);
  }
  void i32(std::int32_t& out) {
    std::uint32_t raw = 0;
    u32(raw);
    out = static_cast<std::int32_t>(raw);
  }
  void boolean(bool& out) {
    std::uint8_t raw = 0;
    u8(raw);
    out = raw != 0;
  }
  void str(std::string& out) {
    std::uint32_t size = 0;
    u32(size);
    if (!need(size)) {
      return;
    }
    out.assign(data_.substr(pos_, size));
    pos_ += size;
  }
  void optional_str(std::string& out) {
    bool present = false;
    boolean(present);
    if (present) {
      str(out);
    } else {
      out.clear();
    }
  }
  void strings(std::vector<std::string>& values) {
    std::uint32_t count = 0;
    u32(count);
    if (count > 65536) { // sanity bound against corrupt records
      failed_ = true;
      return;
    }
    values.clear();
    values.reserve(count);
    for (std::uint32_t i = 0; i < count && !failed_; i += 1) {
      std::string value;
      str(value);
      values.push_back(std::move(value));
    }
  }
  [[nodiscard]] bool failed() const { return failed_; }
  [[nodiscard]] bool at_end() const { return pos_ == data_.size(); }

private:
  bool need(std::uint64_t size) {
    if (failed_ || pos_ + size > data_.size()) {
      failed_ = true;
      return false;
    }
    return true;
  }
  std::string_view data_;
  std::uint64_t pos_ = 0;
  bool failed_ = false;
};

void encode_exif(Encoder& out, const Exif& exif) {
  out.str(exif.make);
  out.str(exif.model);
  out.str(exif.lens);
  out.str(exif.software);
  out.str(exif.exposure_time);
  out.f64(exif.f_number);
  out.f64(exif.focal_length);
  out.i32(exif.iso);
  out.f64(exif.latitude);
  out.f64(exif.longitude);
  out.str(exif.city);
  out.str(exif.country);
  out.str(exif.description);
  out.str(exif.date_time_original);
  out.boolean(exif.gps_valid);
}

void decode_exif(Decoder& in, Exif& exif, std::uint8_t version) {
  in.str(exif.make);
  in.str(exif.model);
  in.str(exif.lens);
  in.str(exif.software);
  in.str(exif.exposure_time);
  in.f64(exif.f_number);
  in.f64(exif.focal_length);
  in.i32(exif.iso);
  in.f64(exif.latitude);
  in.f64(exif.longitude);
  in.str(exif.city);
  in.str(exif.country);
  in.str(exif.description);
  in.str(exif.date_time_original);
  if (version >= 4) {
    in.boolean(exif.gps_valid);
  }
}

/// Reads the schema version byte and accepts any known version (older records
/// are still decoded so a running database survives a schema bump).
bool read_version(Decoder& in, std::uint8_t& version, const char* name) {
  in.u8(version);
  if (in.failed() || version < 1 || version > k_schema_version) {
    (void)name;
    return false;
  }
  return true;
}

} // namespace

std::string encode_user(const User& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.id);
  out.str(value.email);
  out.str(value.name);
  out.str(value.password_hash);
  out.u8(value.flags);
  out.i64(value.created_at);
  out.str(value.storage_label);
  out.str(value.media_dir);
  out.str(value.data_dir);
  return out.take();
}

tl::expected<User, DecodeError> decode_user(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "user")) {
    return tl::unexpected("unsupported user record");
  }
  User value;
  in.str(value.id);
  in.str(value.email);
  in.str(value.name);
  in.str(value.password_hash);
  in.u8(value.flags);
  in.i64(value.created_at);
  in.str(value.storage_label);
  if (version >= 2) {
    in.str(value.media_dir); // v2 called this field `library_dir`
  }
  if (version >= 3) {
    in.str(value.data_dir);
  }
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt user record");
  }
  return value;
}

std::string encode_asset(const Asset& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.id);
  out.str(value.owner_id);
  out.str(value.original_name);
  out.str(value.original_path);
  out.str(value.mime_type);
  out.str(value.thumbnail_path);
  out.str(value.preview_path);
  out.u64(value.file_size);
  out.i32(value.width);
  out.i32(value.height);
  out.i64(value.taken_at);
  out.i64(value.uploaded_at);
  out.i64(value.updated_at);
  out.u8(value.flags);
  out.u8(static_cast<std::uint8_t>(value.kind));
  encode_exif(out, value.exif);
  out.str(value.description);
  out.i32(value.rating);
  out.strings(value.tags);
  out.i64(value.source_mtime_ns);
  out.i64(value.source_created_ms);
  out.str(value.source_metadata_id);
  return out.take();
}

tl::expected<Asset, DecodeError> decode_asset(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "asset")) {
    return tl::unexpected("unsupported asset record");
  }
  Asset value;
  in.str(value.id);
  in.str(value.owner_id);
  in.str(value.original_name);
  in.str(value.original_path);
  in.str(value.mime_type);
  if (version < 6) {
    std::string legacy_checksum; // pre-v6 records carried a BLAKE2s checksum here
    in.str(legacy_checksum);
  }
  in.str(value.thumbnail_path);
  in.str(value.preview_path);
  in.u64(value.file_size);
  in.i32(value.width);
  in.i32(value.height);
  in.i64(value.taken_at);
  in.i64(value.uploaded_at);
  in.i64(value.updated_at);
  in.u8(value.flags);
  std::uint8_t kind = 0;
  in.u8(kind);
  value.kind = static_cast<AssetKind>(kind);
  decode_exif(in, value.exif, version);
  in.str(value.description);
  in.i32(value.rating);
  in.strings(value.tags);
  if (version >= 5) {
    in.i64(value.source_mtime_ns);
    in.i64(value.source_created_ms);
  }
  if (version >= 6) {
    in.str(value.source_metadata_id);
  }
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt asset record");
  }
  return value;
}

std::string encode_album(const Album& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.id);
  out.str(value.owner_id);
  out.str(value.name);
  out.str(value.description);
  out.str(value.cover_asset_id);
  out.i64(value.created_at);
  out.i64(value.updated_at);
  out.boolean(value.shared);
  return out.take();
}

tl::expected<Album, DecodeError> decode_album(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "album")) {
    return tl::unexpected("unsupported album record");
  }
  (void)version;
  Album value;
  in.str(value.id);
  in.str(value.owner_id);
  in.str(value.name);
  in.str(value.description);
  in.str(value.cover_asset_id);
  in.i64(value.created_at);
  in.i64(value.updated_at);
  in.boolean(value.shared);
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt album record");
  }
  return value;
}

std::string encode_share(const SharedLink& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.id);
  out.str(value.key);
  out.str(value.owner_id);
  out.str(value.target_id);
  out.str(value.description);
  out.u8(static_cast<std::uint8_t>(value.type));
  out.boolean(value.allow_upload());
  out.boolean(value.show_exif());
  out.i64(value.created_at);
  out.i64(value.expires_at);
  out.str(value.password_hash);
  return out.take();
}

tl::expected<SharedLink, DecodeError> decode_share(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "share")) {
    return tl::unexpected("unsupported share record");
  }
  (void)version;
  SharedLink value;
  in.str(value.id);
  in.str(value.key);
  in.str(value.owner_id);
  in.str(value.target_id);
  in.str(value.description);
  std::uint8_t type = 0;
  in.u8(type);
  value.type = static_cast<ShareType>(type);
  bool allow_upload = false;
  in.boolean(allow_upload);
  value.set_allow_upload(allow_upload);
  bool show_exif = true;
  in.boolean(show_exif);
  value.set_show_exif(show_exif);
  in.i64(value.created_at);
  in.i64(value.expires_at);
  in.str(value.password_hash);
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt share record");
  }
  return value;
}

std::string encode_session(const Session& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.token);
  out.str(value.user_id);
  out.i64(value.created_at);
  out.i64(value.expires_at);
  return out.take();
}

tl::expected<Session, DecodeError> decode_session(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "session")) {
    return tl::unexpected("unsupported session record");
  }
  (void)version;
  Session value;
  in.str(value.token);
  in.str(value.user_id);
  in.i64(value.created_at);
  in.i64(value.expires_at);
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt session record");
  }
  return value;
}

std::string encode_activity(const Activity& value) {
  Encoder out;
  out.u8(k_schema_version);
  out.str(value.id);
  out.str(value.user_id);
  out.str(value.action);
  out.str(value.entity_type);
  out.str(value.entity_id);
  out.str(value.detail);
  out.i64(value.created_at);
  return out.take();
}

tl::expected<Activity, DecodeError> decode_activity(std::string_view data) {
  Decoder in(data);
  std::uint8_t version = 0;
  if (!read_version(in, version, "activity")) {
    return tl::unexpected("unsupported activity record");
  }
  (void)version;
  Activity value;
  in.str(value.id);
  in.str(value.user_id);
  in.str(value.action);
  in.str(value.entity_type);
  in.str(value.entity_id);
  in.str(value.detail);
  in.i64(value.created_at);
  if (in.failed() || !in.at_end()) {
    return tl::unexpected("corrupt activity record");
  }
  return value;
}

} // namespace hyperpix
