#include "config.hpp"

#include <cstdlib>

#include <fmt/format.h>

namespace hyperpix {

namespace {

std::string env_string(const char* name, std::string fallback) {
  const char* value = std::getenv(name); // C API boundary
  if (value == nullptr || *value == '\0') {
    return fallback;
  }
  return value;
}

std::int64_t env_int(const char* name, std::int64_t fallback) {
  const char* value = std::getenv(name); // C API boundary
  if (value == nullptr || *value == '\0') {
    return fallback;
  }
  char* end = nullptr;
  const long parsed = std::strtol(value, &end, 10); // C API boundary
  if (end == value || *end != '\0') {
    return fallback;
  }
  return static_cast<std::int64_t>(parsed);
}

bool env_bool(const char* name, bool fallback) {
  const std::string value = env_string(name, fallback ? "1" : "0");
  return value == "1" || value == "true" || value == "yes" || value == "on";
}

} // namespace

Config load_config() {
  Config config;
  config.data_dir = env_string("HYPERPIX_DATA_DIR", config.data_dir);
  config.db_path = config.data_dir + "/db"; // overridden by the mandatory --db option
  config.originals_dir = env_string("HYPERPIX_ORIGINALS_DIR", config.data_dir + "/originals");
  config.thumbs_dir = env_string("HYPERPIX_THUMBS_DIR", config.data_dir + "/thumbs");
  config.worker_threads = static_cast<std::uint32_t>(env_int("HYPERPIX_WORKER_THREADS", config.worker_threads));
  config.session_ttl_seconds = env_int("HYPERPIX_SESSION_TTL", config.session_ttl_seconds);
  config.max_upload_bytes = static_cast<std::uint64_t>(env_int("HYPERPIX_MAX_UPLOAD", static_cast<std::int64_t>(config.max_upload_bytes)));
  config.trash_retention_days = env_int("HYPERPIX_TRASH_DAYS", config.trash_retention_days);
  config.rescan_interval_seconds = env_int("HYPERPIX_RESCAN_INTERVAL", config.rescan_interval_seconds);
  config.set_seed_demo(env_bool("HYPERPIX_SEED_DEMO", config.seed_demo()));
  config.set_registration_enabled(env_bool("HYPERPIX_REGISTRATION", config.registration_enabled()));
  config.instance_name = env_string("HYPERPIX_INSTANCE_NAME", config.instance_name);
  config.map_tile_url = env_string("HYPERPIX_MAP_TILE_URL", config.map_tile_url);
  config.map_attribution = env_string("HYPERPIX_MAP_ATTRIBUTION", config.map_attribution);
  config.base_url = env_string("HYPERPIX_BASE_URL",
                               fmt::format("http://{}:{}", config.host == "0.0.0.0" ? "localhost" : config.host, config.port));
  if (config.worker_threads == 0) {
    config.worker_threads = 1;
  }
  return config;
}

void print_config(const Config& config) {
  fmt::print(stderr, "hyperpix {} on {}:{}\n", config.instance_name, config.host, config.port);
  fmt::print(stderr, "  data:       {}\n", config.data_dir);
  fmt::print(stderr, "  database:   {}\n", config.db_path);
  fmt::print(stderr, "  originals:  {}\n", config.originals_dir);
  fmt::print(stderr, "  thumbs:     {}\n", config.thumbs_dir);
  fmt::print(stderr, "  workers:    {}\n", config.worker_threads);
  fmt::print(stderr, "  base url:   {}\n", config.base_url);
  if (config.rescan_interval_seconds > 0) {
    fmt::print(stderr, "  rescan:     every {}s\n", config.rescan_interval_seconds);
  } else {
    fmt::print(stderr, "  rescan:     disabled\n");
  }
  fmt::print(stderr, "  map tiles:  {}\n", config.map_tile_url);
}

} // namespace hyperpix
