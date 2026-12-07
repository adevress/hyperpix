#pragma once

/// HTTP application: copies each kiwaii request out of the reactor arena,
/// dispatches it to the worker pool, and posts the completed response back to
/// the event loop. Routes cover the Immich user surface (timeline, upload,
/// albums, favorites/archive/trash, sharing, search/explore, admin, API).

#include <atomic>
#include <cstdint>
#include <string>

#include <kiwaii/http/server.hpp>

#include "config.hpp"
#include "db.hpp"
#include "runtime.hpp"
#include "util.hpp"

namespace hyperpix {

/// Result of resolving a media request (which file answers it, and whether the
/// caller is allowed to read it). Exposed so access control can be unit tested
/// without the dojio read step.
struct MediaResolution {
  std::uint16_t status = 404;
  bool ok = false;
  std::string path;
  std::string mime;
  std::string disposition;
  /// The requested preview is not cached yet: `path` is the cache target, and
  /// the picture must be rendered from `source_path` before it is served.
  bool needs_preview = false;
  std::string source_path;
  std::string source_mime;
};

class App {
public:
  App(Config config, Database& db, Runtime& runtime);
  /// Synchronous construction for tests; handle() must not be used.
  App(Config config, Database& db);

  /// Called on the event-loop thread for every complete request.
  void handle(const kiwaii::http::Request& request, kiwaii::http::RequestResponder respond);

  /// Routes a request synchronously (test seam; no worker pool involved).
  [[nodiscard]] HttpResponse dispatch(const HttpRequest& request) { return route(request); }

  /// Resolves a media request synchronously (test seam for access control).
  [[nodiscard]] MediaResolution resolve_media(const HttpRequest& request) const;

  /// Generates a small synthetic library on first start (demo mode).
  void seed_demo();

  struct Jobs {
    std::atomic<std::uint64_t> uploads{0};
    std::atomic<std::uint64_t> thumbnails{0};
    std::atomic<std::uint64_t> duplicates{0};
    std::atomic<std::uint64_t> errors{0};
  };

  [[nodiscard]] const Jobs& jobs() const { return jobs_; }
  [[nodiscard]] const Config& config() const { return config_; }
  [[nodiscard]] std::int64_t started_at() const { return started_at_; }

private:
  [[nodiscard]] HttpResponse route(const HttpRequest& request);

  Config config_;
  Database& db_;
  Runtime* runtime_ = nullptr;
  Jobs jobs_;
  std::int64_t started_at_ = 0;
};

} // namespace hyperpix
