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
  config.host = env_string("HYPERPIX_HOST", config.host);
  config.port = static_cast<std::uint16_t>(env_int("HYPERPIX_PORT", config.port));
  config.data_dir = env_string("HYPERPIX_DATA_DIR", config.data_dir);
  config.db_path = env_string("HYPERPIX_DB_PATH", config.data_dir + "/db");
  config.originals_dir = env_string("HYPERPIX_ORIGINALS_DIR", config.data_dir + "/originals");
  config.thumbs_dir = env_string("HYPERPIX_THUMBS_DIR", config.data_dir + "/thumbs");
  config.admin_email = env_string("HYPERPIX_ADMIN_EMAIL", config.admin_email);
  config.admin_password = env_string("HYPERPIX_ADMIN_PASSWORD", config.admin_password);
  config.admin_name = env_string("HYPERPIX_ADMIN_NAME", config.admin_name);
  config.worker_threads = static_cast<std::uint32_t>(env_int("HYPERPIX_WORKER_THREADS", config.worker_threads));
  config.session_ttl_seconds = env_int("HYPERPIX_SESSION_TTL", config.session_ttl_seconds);
  config.max_upload_bytes = static_cast<std::uint64_t>(env_int("HYPERPIX_MAX_UPLOAD", static_cast<std::int64_t>(config.max_upload_bytes)));
  config.trash_retention_days = env_int("HYPERPIX_TRASH_DAYS", config.trash_retention_days);
  config.seed_demo = env_bool("HYPERPIX_SEED_DEMO", config.seed_demo);
  config.registration_enabled = env_bool("HYPERPIX_REGISTRATION", config.registration_enabled);
  config.instance_name = env_string("HYPERPIX_INSTANCE_NAME", config.instance_name);
  config.map_tile_url = env_string("HYPERPIX_MAP_TILE_URL", config.map_tile_url);
  config.map_attribution = env_string("HYPERPIX_MAP_ATTRIBUTION", config.map_attribution);
  config.base_url = env_string("HYPERPIX_BASE_URL",
                               fmt::format("http://{}:{}", config.host == "0.0.0.0" ? "localhost" : config.host, config.port));
  config.oidc.issuer = env_string("HYPERPIX_OIDC_ISSUER", "");
  config.oidc.client_id = env_string("HYPERPIX_OIDC_CLIENT_ID", "");
  config.oidc.client_secret = env_string("HYPERPIX_OIDC_CLIENT_SECRET", "");
  config.oidc.redirect_uri = env_string("HYPERPIX_OIDC_REDIRECT_URI", config.base_url + "/auth/oidc/callback");
  config.oidc.scopes = env_string("HYPERPIX_OIDC_SCOPES", config.oidc.scopes);
  config.oidc.enabled = !config.oidc.issuer.empty() && !config.oidc.client_id.empty();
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
  fmt::print(stderr, "  admin:      {}\n", config.admin_email);
  fmt::print(stderr, "  oidc:       {}\n", config.oidc.enabled ? config.oidc.issuer : "disabled");
  fmt::print(stderr, "  map tiles:  {}\n", config.map_tile_url);
}

} // namespace hyperpix
