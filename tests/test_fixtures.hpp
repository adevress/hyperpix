#pragma once

/// Shared test fixtures: temporary data directories, deterministic database
/// and user/asset/session builders, and a helper to build HttpRequest values
/// for the synchronous App::dispatch seam. No network or background services.

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app.hpp"
#include "config.hpp"
#include "crypto.hpp"
#include "db.hpp"
#include "file_io.hpp"
#include "imaging.hpp"
#include "library.hpp"
#include "util.hpp"

namespace hyperpix::test {

/// RAII unique temporary directory, removed on destruction.
struct TempDir {
  std::string path;

  TempDir() : path("/tmp/hyperpix_test_" + random_hex(6)) {
    std::error_code error;
    std::filesystem::create_directories(path, error);
  }
  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

/// Configuration rooted entirely inside dir, with demo seeding disabled.
inline Config config_for(const TempDir& dir) {
  Config config;
  config.data_dir = dir.path;
  config.db_path = dir.path + "/db";
  config.originals_dir = dir.path + "/originals";
  config.thumbs_dir = dir.path + "/thumbs";
  config.set_seed_demo(false);
  std::error_code error;
  std::filesystem::create_directories(config.originals_dir, error);
  std::filesystem::create_directories(config.thumbs_dir, error);
  return config;
}

/// Opens a database and fails the test (exception) if it cannot be created.
inline std::unique_ptr<Database> open_db(const Config& config) {
  auto db = std::make_unique<Database>(config.db_path);
  const auto opened = db->open();
  if (!opened.has_value()) {
    throw std::runtime_error("test database open failed: " + opened.error());
  }
  return db;
}

inline User make_user(Database& db, const std::string& email, bool admin = false,
                      const std::string& password = "secret") {
  User user;
  user.id = random_uuid();
  user.email = email;
  user.name = email.substr(0, email.find('@'));
  user.password_hash = hash_password(password);
  user.flags = admin ? static_cast<std::uint8_t>(1U << k_user_admin) : 0;
  user.created_at = now_ms();
  (void)db.put_user(user);
  return user;
}

inline std::string make_session(Database& db, const std::string& user_id, std::int64_t ttl_seconds = 3600) {
  Session session;
  session.token = random_hex(16);
  session.user_id = user_id;
  session.created_at = now_ms();
  session.expires_at = session.created_at + ttl_seconds * 1000;
  (void)db.put_session(session);
  return session.token;
}

/// A realistic asset record. When bytes are requested, a tiny real JPEG is
/// written so media endpoints can be exercised (falls back to the original).
inline Asset make_asset(const Config& config, Database& db, const std::string& owner_id,
                        const std::string& name = "photo.jpg", std::int64_t taken_at = 1'700'000'000'000,
                        AssetKind kind = AssetKind::Image, bool write_bytes = false) {
  Asset asset;
  asset.id = random_uuid();
  asset.owner_id = owner_id;
  asset.original_name = name;
  asset.original_path = config.originals_dir + "/" + asset.id + ".jpg";
  asset.mime_type = kind == AssetKind::Video ? "video/mp4" : "image/jpeg";
  asset.file_size = 128;
  asset.width = 32;
  asset.height = 32;
  asset.taken_at = taken_at;
  asset.uploaded_at = now_ms();
  asset.updated_at = asset.uploaded_at;
  asset.kind = kind;
  asset.checksum = blake2s_hex(asset.id);
  if (write_bytes && kind == AssetKind::Image) {
    const std::string jpeg = render_demo_jpeg(16, 16, static_cast<std::uint32_t>(taken_at % 97));
    asset.file_size = jpeg.size();
    asset.checksum = blake2s_hex(jpeg);
    (void)write_file(asset.original_path, jpeg);
  }
  (void)db.put_asset(asset);
  return asset;
}

/// Synchronous test seam over the asynchronous scanner: creates a throwaway
/// engine, starts an asynchronous scan of the user's media directory and drives
/// it to completion.
inline Result<ScanReport> scan_blocking(const Config& config, Database& db, const User& user,
                                        ScanProgressFn* progress = nullptr) {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 2048});
  if (!engine.has_value()) {
    return tl::unexpected(std::string{"io_uring unavailable: "} + engine.error().message);
  }
  dojio::RingEngine* engine_ptr = engine->get();
  Result<ScanReport> report = tl::unexpected(std::string{"scan did not complete"});
  bool completed = false;
  scan_library_async(*engine_ptr, config, db, user, progress,
                     ScanDoneFn{[&report, &completed, engine_ptr](Result<ScanReport> outcome) {
                       report = std::move(outcome);
                       completed = true;
                       engine_ptr->request_stop();
                     }});
  (*engine)->process(dojio::RingEngine::ProcessMode::Forever);
  if (!completed) {
    return tl::unexpected(std::string{"scan did not complete"});
  }
  return report;
}

inline HttpRequest make_request(const std::string& method, const std::string& path, std::string body = {},
                                const std::string& session_token = {}) {
  HttpRequest request;
  request.method = method;
  const auto question = path.find('?');
  request.path = question == std::string::npos ? path : path.substr(0, question);
  request.query = question == std::string::npos ? std::string{} : path.substr(question + 1);
  request.body = std::move(body);
  request.query_params = parse_form(request.query);
  if (!session_token.empty()) {
    request.cookies["hyperpix_session"] = session_token;
  }
  return request;
}

inline std::optional<std::string> header_of(const HttpResponse& response, std::string_view name) {
  for (const auto& [key, value] : response.headers) {
    if (to_lower(key) == to_lower(name)) {
      return value;
    }
  }
  return std::nullopt;
}

} // namespace hyperpix::test
