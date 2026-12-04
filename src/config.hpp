#pragma once

/// Environment-driven configuration. Every knob is read once at startup from
/// the process environment (`HYPERPIX_*`).

#include <cstdint>
#include <string>

namespace hyperpix {

struct Config {
  std::string host = "0.0.0.0";
  std::uint16_t port = 2283;
  std::string base_url = "http://localhost:2283";
  std::string data_dir = "./data";
  std::string db_path;
  std::string originals_dir;
  std::string thumbs_dir;
  std::uint32_t worker_threads = 4;
  std::int64_t session_ttl_seconds = 30LL * 24 * 60 * 60;
  std::uint64_t max_upload_bytes = 512ULL * 1024 * 1024;
  std::int64_t trash_retention_days = 30;
  /// How often every account's media directory is re-scanned for new files, in
  /// seconds (0 disables the periodic scan). The scan runs on the worker pool.
  std::int64_t rescan_interval_seconds = 10 * 60;
  bool seed_demo = true;
  bool registration_enabled = false;
  std::string instance_name = "Hyperpix";
  std::string map_tile_url = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
  std::string map_attribution = "&copy; OpenStreetMap contributors";
};

/// Loads the configuration from the environment and fills the derived paths.
[[nodiscard]] Config load_config();
/// Logs the effective configuration (secrets redacted).
void print_config(const Config& config);

} // namespace hyperpix
