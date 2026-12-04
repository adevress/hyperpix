#pragma once

/// Environment-driven configuration. Every knob is read once at startup from
/// the process environment (`HYPERPIX_*`).

#include <cstdint>
#include <string>

namespace hyperpix {

struct OidcConfig {
  bool enabled = false;
  std::string issuer;
  std::string client_id;
  std::string client_secret;
  std::string redirect_uri;
  std::string scopes = "openid profile email";
};

struct Config {
  std::string host = "0.0.0.0";
  std::uint16_t port = 2283;
  std::string base_url = "http://localhost:2283";
  std::string data_dir = "./data";
  std::string db_path;
  std::string originals_dir;
  std::string thumbs_dir;
  std::string admin_email = "admin@hyperpix.local";
  std::string admin_password = "admin";
  std::string admin_name = "Administrator";
  std::uint32_t worker_threads = 4;
  std::int64_t session_ttl_seconds = 30LL * 24 * 60 * 60;
  std::uint64_t max_upload_bytes = 512ULL * 1024 * 1024;
  std::int64_t trash_retention_days = 30;
  bool seed_demo = true;
  bool registration_enabled = false;
  std::string instance_name = "Hyperpix";
  std::string map_tile_url = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
  std::string map_attribution = "&copy; OpenStreetMap contributors";
  OidcConfig oidc;
};

/// Loads the configuration from the environment and fills the derived paths.
[[nodiscard]] Config load_config();
/// Logs the effective configuration (secrets redacted).
void print_config(const Config& config);

} // namespace hyperpix
