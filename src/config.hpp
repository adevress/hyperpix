#pragma once

/// Environment-driven configuration. Every knob is read once at startup from
/// the process environment (`HYPERPIX_*`).

#include <bitset>
#include <cstdint>
#include <string>

namespace hyperpix {

/// Config boolean bit positions (one bitset, no parallel booleans).
inline constexpr std::uint8_t k_config_seed_demo = 0;
inline constexpr std::uint8_t k_config_registration_enabled = 1;

inline std::bitset<8> default_config_flags() {
  std::bitset<8> flags;
  flags.set(k_config_seed_demo, true);
  return flags;
}

struct Config {
  std::string host = "0.0.0.0";
  std::uint16_t port = 2283;
  std::string base_url = "http://localhost:2283";
  std::string data_dir = "./data";
  std::string db_path;
  std::string originals_dir;
  std::string thumbs_dir;
  std::int64_t session_ttl_seconds = 30LL * 24 * 60 * 60;
  std::uint64_t max_upload_bytes = 512ULL * 1024 * 1024;
  std::int64_t trash_retention_days = 30;
  /// How often every account's media directory is re-scanned for new files, in
  /// seconds (0 disables the periodic scan). The scan runs inline on the event
  /// loop, like every other blocking task.
  std::int64_t rescan_interval_seconds = 10 * 60;
  /// Boolean options, indexed by the k_config_* bit positions.
  std::bitset<8> flags = default_config_flags();
  std::string instance_name = "Hyperpix";
  std::string map_tile_url = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
  std::string map_attribution = "&copy; OpenStreetMap contributors";

  [[nodiscard]] bool seed_demo() const { return flags.test(k_config_seed_demo); }
  void set_seed_demo(bool value) { flags.set(k_config_seed_demo, value); }
  [[nodiscard]] bool registration_enabled() const { return flags.test(k_config_registration_enabled); }
  void set_registration_enabled(bool value) { flags.set(k_config_registration_enabled, value); }
};

/// Loads the configuration from the environment and fills the derived paths.
[[nodiscard]] Config load_config();
/// Logs the effective configuration (secrets redacted).
void print_config(const Config& config);

} // namespace hyperpix
