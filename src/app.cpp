#include "app.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include <fmt/format.h>
#include <kiwaii/http/multipart.hpp>

#include "crypto.hpp"
#include "file_io.hpp"
#include "imaging.hpp"
#include "library.hpp"
#include "render.hpp"

namespace hyperpix {

namespace {

constexpr std::string_view k_session_cookie = "hyperpix_session";
constexpr std::string_view k_theme_cookie = "hyperpix_theme";
constexpr std::uint64_t k_page_size = 60;

bool is_htmx(const HttpRequest& request);
HttpResponse redirect_for(const HttpRequest& request, std::string location, std::string cookie = {});

struct Auth {
  std::optional<User> user;
  std::string token;
};

Auth authenticate(Database& db, const HttpRequest& request) {
  const std::string token = request.cookie(k_session_cookie);
  if (token.empty()) {
    return {};
  }
  const auto session = db.session(token);
  if (!session.has_value() || session->expires_at < now_ms()) {
    return {};
  }
  return Auth{.user = db.user(session->user_id), .token = token};
}

std::string display_date(std::int64_t ms) { return format_compact_date(ms); }

/// Per-account failed-login throttle (single process): N failures within a
/// window lock the account for a cooldown. Combined with a dummy PBKDF2 for
/// unknown users to avoid a user-enumeration timing side channel.
class LoginThrottle {
public:
  [[nodiscard]] bool allow(const std::string& key, std::int64_t now) {
    std::lock_guard lock{mutex_};
    auto& entry = entries_[key];
    if (entry.locked_until > now) {
      return false;
    }
    if (now - entry.window_start > k_window_ms) {
      entry.count = 0;
      entry.window_start = now;
    }
    return entry.count < k_max_failures;
  }
  void fail(const std::string& key, std::int64_t now) {
    std::lock_guard lock{mutex_};
    auto& entry = entries_[key];
    if (now - entry.window_start > k_window_ms) {
      entry.count = 0;
      entry.window_start = now;
    }
    entry.count += 1;
    if (entry.count >= k_max_failures) {
      entry.locked_until = now + k_window_ms;
    }
  }
  void success(const std::string& key) {
    std::lock_guard lock{mutex_};
    entries_.erase(key);
  }

private:
  struct Entry {
    std::int32_t count = 0;
    std::int64_t window_start = 0;
    std::int64_t locked_until = 0;
  };
  static constexpr std::int32_t k_max_failures = 8;
  static constexpr std::int64_t k_window_ms = 15 * 60 * 1000;
  std::mutex mutex_;
  std::unordered_map<std::string, Entry> entries_;
};

LoginThrottle& login_throttle() {
  static LoginThrottle throttle;
  return throttle;
}

/// A real PBKDF2 hash verified against unknown accounts so the response time
/// does not reveal whether the email exists.
const std::string& dummy_password_hash() {
  static const std::string hash = hash_password("hyperpix-unknown-account-timing");
  return hash;
}

/// Only allows local, single-slash paths as post-login redirect targets.
std::string safe_next(std::string_view value, std::string_view fallback) {
  if (value.empty() || value.front() != '/' || (value.size() > 1 && value[1] == '/')) {
    return std::string{fallback};
  }
  // reject control chars and backslashes: browsers normalize '\\' to '/' in the
  // Location header, so "/\\evil.com" would become a protocol-relative redirect
  if (value.find('\r') != std::string_view::npos || value.find('\n') != std::string_view::npos ||
      value.find('\\') != std::string_view::npos) {
    return std::string{fallback};
  }
  return std::string{value};
}

std::string theme_for(const HttpRequest& request) {
  return request.cookie(k_theme_cookie) == "light" ? "light" : "dark";
}

std::string page_head(std::string_view title, std::string_view subtitle, std::string actions = {}) {
  return fmt::format(
      R"(<div class="page-head"><div><h1>{}</h1><p>{}</p></div><div class="page-actions">{}</div></div>)",
      html_escape(title), html_escape(subtitle), actions);
}

std::string timeline_page(Database& db, const User& user, AssetView view, std::string_view cursor) {
  auto assets = db.assets(user.id, view, cursor, k_page_size + 1);
  bool more = assets.size() > k_page_size;
  if (more) {
    assets.resize(k_page_size);
  }
  const std::string next = assets.empty() ? std::string{} : assets.back().id;
  return timeline(assets, next, more);
}

/// The HTMX infinite-scroll response: new groups + the replacement sentinel,
/// without the outer <div id="timeline"> wrapper.
std::string timeline_fragment_page(Database& db, const User& user, AssetView view, std::string_view cursor) {
  auto assets = db.assets(user.id, view, cursor, k_page_size + 1);
  bool more = assets.size() > k_page_size;
  if (more) {
    assets.resize(k_page_size);
  }
  const std::string next = assets.empty() ? std::string{} : assets.back().id;
  return timeline_fragment(assets, next, more);
}

std::string shell_for(App& app, Database& db, const User& user, std::string active, std::string title, std::string body,
                      const HttpRequest& request, bool viewer = false) {
  Shell sh;
  sh.config = &app.config();
  sh.user = user;
  sh.active = std::move(active);
  sh.title = std::move(title);
  sh.theme = theme_for(request);
  sh.stats = db.stats(user.id);
  auto albums = db.albums(user.id);
  if (albums.size() > 4) {
    albums.resize(4);
  }
  sh.recent_albums = std::move(albums);
  sh.viewer = viewer;
  return shell(sh, std::move(body));
}

std::string referer_or(const HttpRequest& request, std::string fallback) {
  const auto referer = request.header("referer");
  if (referer.has_value() && starts_with(*referer, "http")) {
    const auto parsed = *referer;
    const auto scheme_end = parsed.find("://");
    const auto path_start = scheme_end == std::string::npos ? std::string::npos : parsed.find('/', scheme_end + 3);
    if (path_start != std::string::npos) {
      return parsed.substr(path_start);
    }
  }
  return fallback;
}

std::string asset_json(const Asset& asset) {
  return fmt::format(
      R"({{"id":"{}","ownerId":"{}","deviceAssetId":"{}","type":"{}","originalFileName":"{}","fileCreatedAt":"{}","fileModifiedAt":"{}","isFavorite":{},"isArchived":{},"isTrashed":{},"width":{},"height":{},"thumbnailPath":"{}","previewPath":"{}","exifInfo":{{"make":"{}","model":"{}","lensModel":"{}","exposureTime":"{}","fNumber":{},"iso":{},"focalLength":{},"latitude":{},"longitude":{},"city":"{}","country":"{}"}}}})",
      asset.id, asset.owner_id, asset.original_name, asset.kind == AssetKind::Video ? "VIDEO" : "IMAGE",
      json_escape(asset.original_name), format_iso_date(asset.taken_at), format_iso_date(asset.uploaded_at),
      asset.favorite() ? "true" : "false", asset.archived() ? "true" : "false", asset.trashed() ? "true" : "false",
      asset.width, asset.height, asset.thumbnail_path, asset.preview_path, json_escape(asset.exif.make),
      json_escape(asset.exif.model), json_escape(asset.exif.lens), json_escape(asset.exif.exposure_time),
      asset.exif.f_number, asset.exif.iso, asset.exif.focal_length, asset.exif.latitude, asset.exif.longitude,
      json_escape(asset.exif.city), json_escape(asset.exif.country));
}

/// JSON array of geotagged (non-trashed) assets for the Leaflet map.
std::string map_markers_json(Database& db, const User& user) {
  std::string out = "[";
  bool first = true;
  for (const auto& asset : db.all_assets(user.id)) {
    if (asset.trashed() || (!asset.exif.gps_valid && asset.exif.latitude == 0.0 && asset.exif.longitude == 0.0)) {
      continue;
    }
    if (!first) {
      out += ",";
    }
    first = false;
    out += fmt::format(
        R"({{{{"id":"{}","lat":{:.6f},"lon":{:.6f},"name":"{}","city":"{}","country":"{}","thumb":"/api/assets/{}/thumbnail"}}}})",
        asset.id, asset.exif.latitude, asset.exif.longitude, json_escape(asset.original_name),
        json_escape(asset.exif.city), json_escape(asset.exif.country), asset.id);
  }
  out += "]";
  return out;
}

std::string asset_id_from(const std::string& path, std::string_view prefix, std::string_view suffix) {
  if (!starts_with(path, prefix) || !ends_with(path, suffix)) {
    return {};
  }
  if (path.size() <= prefix.size() + suffix.size()) {
    return {};
  }
  return path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
}

std::string url_asset(const Asset& asset) { return fmt::format("/photos/{}", asset.id); }

std::string render_error_page(App& app, Database& db, const std::optional<User>& user, const HttpRequest& request,
                              std::uint16_t status, std::string message) {
  const std::string body = fmt::format(
      R"(<div class="empty-state">{0}<h2>{1}</h2><p>{2}</p><a class="btn primary" href="/photos">Back to photos</a></div>)",
      icon("info", 48), static_cast<std::int32_t>(status), html_escape(message));
  if (!user.has_value()) {
    return fmt::format(R"(<!doctype html><html class="dark"><head><meta charset="utf-8"><title>{0}</title><link rel="stylesheet" href="/static/app.css?v=0.2.0"></head><body class="auth-page"><main class="auth-card">{1}<h2>{0}</h2><p>{2}</p><a class="btn full" href="/auth/login">Login</a></main></body></html>)",
                       static_cast<std::int32_t>(status), html_escape(message), logo(40));
  }
  return shell_for(app, db, *user, "", fmt::format("Error {}", status), body, request);
}

HttpResponse upload_assets(const Config& config, Database& db, App::Jobs& jobs, const HttpRequest& request,
                           const User& user) {
  const auto content_type = request.header("content-type").value_or("");
  if (!starts_with(to_lower(content_type), "multipart/form-data")) {
    return HttpResponse::text(400, "expected multipart/form-data\n");
  }
  auto form = kiwaii::http::parse_multipart_body(content_type, request.body);
  if (!form.has_value()) {
    return HttpResponse::text(400, "invalid multipart body\n");
  }
  std::vector<std::string> results;
  (void)create_directories(config.originals_dir);
  (void)create_directories(config.thumbs_dir);
  for (const auto& part : form->parts) {
    const auto filename = part.filename();
    if (!filename.has_value() || part.data.empty()) {
      continue;
    }
    if (part.data.size() > config.max_upload_bytes) {
      jobs.errors += 1;
      continue;
    }
    const auto part_content_type = part.content_type();
    const auto stored = store_asset_bytes(config, db, user.id, user.media_dir, user.data_dir, *filename, part.data,
                                          part_content_type.value_or(std::string_view{}), 0);
    if (!stored.has_value()) {
      jobs.errors += 1;
      continue;
    }
    if (stored->duplicate) {
      jobs.duplicates += 1;
      results.push_back(fmt::format(R"({{"id":"{}","status":"duplicate"}})", stored->asset.id));
      continue;
    }
    jobs.uploads += 1;
    if (!stored->asset.thumbnail_path.empty()) {
      jobs.thumbnails += 1;
    }
    Activity activity;
    activity.id = random_uuid();
    activity.user_id = user.id;
    activity.action = "asset.upload";
    activity.entity_type = "asset";
    activity.entity_id = stored->asset.id;
    activity.detail = stored->asset.original_name;
    activity.created_at = now_ms();
    db.log(activity);
    results.push_back(fmt::format(R"({{"id":"{}","status":"created"}})", stored->asset.id));
  }
  const std::string body = fmt::format("[{}]", join(results, ","));
  if (is_htmx(request)) {
    return redirect_for(request, "/photos"); // HTMX upload: reload the timeline
  }
  if (request.wants_json() || request.header("x-requested-with").has_value()) {
    return HttpResponse::json(200, body);
  }
  return redirect_for(request, "/photos");
}

std::string asset_id_from(const std::string& path, std::string_view prefix, std::string_view suffix);

MediaResolution pick_media(const Asset& asset, std::string_view variant, bool download) {
  MediaResolution resolution;
  resolution.ok = true;
  resolution.status = 200;
  resolution.mime = asset.mime_type;
  if (variant == "thumbnail") {
    resolution.path = asset.thumbnail_path.empty() ? asset.original_path : asset.thumbnail_path;
    if (resolution.path == asset.thumbnail_path) {
      resolution.mime = "image/jpeg";
    }
  } else if (variant == "preview") {
    resolution.path = asset.preview_path.empty() ? asset.original_path : asset.preview_path;
    if (resolution.path == asset.preview_path) {
      resolution.mime = "image/jpeg";
      // The scan only reserves the cache path: the preview is rendered now.
      resolution.needs_preview = true;
    }
    resolution.source_path = asset.original_path;
    resolution.source_mime = asset.mime_type;
  } else {
    resolution.path = asset.original_path;
  }
  // Only serve formats the browser can render safely inline. Anything else
  // (HTML, SVG, ...) is forced to a download so an uploaded file can never
  // execute scripts in the application origin.
  const bool safe_inline = resolution.mime == "image/jpeg" || resolution.mime == "image/png" ||
                           resolution.mime == "image/gif" || resolution.mime == "image/webp" ||
                           resolution.mime == "image/avif" || resolution.mime == "image/bmp" ||
                           starts_with(resolution.mime, "video/") || starts_with(resolution.mime, "audio/");
  if (!safe_inline) {
    resolution.mime = "application/octet-stream";
    resolution.disposition = fmt::format(R"(attachment; filename="{}")", asset.original_name);
  } else if (download) {
    resolution.disposition = fmt::format(R"(attachment; filename="{}")", asset.original_name);
  }
  return resolution;
}

bool is_media_path(std::string_view path) {
  if (starts_with(path, "/api/assets/")) {
    // /api/assets/<id>/{thumbnail,preview,original}
    return ends_with(path, "/thumbnail") || ends_with(path, "/preview") || ends_with(path, "/original");
  }
  if (starts_with(path, "/api/share/")) {
    // /api/share/<key>/{thumbnail,preview,original}/<asset-id>
    return path.find("/thumbnail/") != std::string_view::npos || path.find("/preview/") != std::string_view::npos ||
           path.find("/original/") != std::string_view::npos;
  }
  return false;
}

/// Validates access and resolves the on-disk file for a media request. Public
/// share paths are validated against the share; everything else requires a
/// session and asset ownership.
MediaResolution resolve_media_request(Database& db, const HttpRequest& request) {
  const std::string& path = request.path;

  if (starts_with(path, "/api/assets/")) {
    const bool thumbnail = ends_with(path, "/thumbnail");
    const bool preview = ends_with(path, "/preview");
    const std::string variant = thumbnail ? "thumbnail" : (preview ? "preview" : "original");
    const std::string id = asset_id_from(path, "/api/assets/", "/" + variant);
    if (id.empty()) {
      return {};
    }
    const Auth auth = authenticate(db, request);
    if (!auth.user.has_value()) {
      MediaResolution denied;
      denied.status = 401;
      return denied;
    }
    const auto asset = db.asset(id);
    if (!asset.has_value() || asset->owner_id != auth.user->id) {
      return {}; // do not leak another user's asset
    }
    return pick_media(*asset, variant, request.param("download") == "1");
  }

  // /api/share/<key>/<variant>/<asset-id>
  const std::string rest = path.substr(11);
  const auto first = rest.find('/');
  const auto second = first == std::string::npos ? std::string::npos : rest.find('/', first + 1);
  if (first == std::string::npos || second == std::string::npos) {
    return {};
  }
  const std::string key = rest.substr(0, first);
  const std::string variant = rest.substr(first + 1, second - first - 1);
  const std::string id = rest.substr(second + 1);
  const auto share = db.share_by_key(key);
  if (!share.has_value() || (share->expires_at != 0 && share->expires_at < now_ms())) {
    return {};
  }
  const bool member = share->type == ShareType::Asset ? share->target_id == id : db.album_contains(share->target_id, id);
  if (!member) {
    return {};
  }
  const auto asset = db.asset(id);
  if (!asset.has_value()) {
    return {};
  }
  return pick_media(*asset, variant, request.param("download") == "1");
}

bool is_htmx(const HttpRequest& request) { return request.header("hx-request").value_or("") == "true"; }

/// HTMX expects a 2xx with HX-Redirect instead of a 3xx Location.
HttpResponse redirect_for(const HttpRequest& request, std::string location, std::string cookie) {
  if (!is_htmx(request)) {
    return HttpResponse::redirect(std::move(location), std::move(cookie));
  }
  HttpResponse response = HttpResponse::text(200, "");
  response.headers.emplace_back("hx-redirect", std::move(location));
  if (!cookie.empty()) {
    response.headers.emplace_back("set-cookie", std::move(cookie));
  }
  return response;
}

void complete_response(kiwaii::http::RequestResponder respond, HttpResponse response) {
  kiwaii::http::Response out;
  out.status = static_cast<kiwaii::http::Status>(response.status);
  for (const auto& [name, value] : response.headers) {
    if (name == "set-cookie") {
      out.headers.add(name, value);
    } else {
      out.headers.set(name, value);
    }
  }
  out.headers.set("content-type", response.content_type);
  out.headers.set("x-content-type-options", "nosniff");
  if (starts_with(response.content_type, "text/html")) {
    out.headers.set("content-security-policy",
                    "default-src 'self'; img-src 'self' data: https://tile.openstreetmap.org https://*.tile.openstreetmap.org; "
                    "style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'; base-uri 'self'; "
                    "form-action 'self'; frame-ancestors 'none'");
  }
  out.body = std::move(response.body);
  respond(std::move(out));
}

std::string render_album_grid(Database& db, const User& user, const std::vector<Album>& albums) {
  std::string grid = R"(<div class="album-grid">)";
  for (const auto& album : albums) {
    grid += album_card(album, db.album_cover(album), static_cast<std::uint64_t>(db.album_assets(album.id).size()));
  }
  grid += "</div>";
  if (albums.empty()) {
    grid += fmt::format(R"(<div class="empty-state">{}<h2>No albums yet</h2><p>Group your favorite photos into albums.</p></div>)", icon("album", 48));
  }
  (void)user;
  return grid;
}

std::string render_modal(std::string title, std::string body) {
  return fmt::format(R"(<div class="modal"><div class="modal-card"><div class="modal-head"><h3>{}</h3><button class="icon-button" type="button" data-close-modal>{}</button></div>{}</div></div>)",
                     html_escape(title), icon("close", 18), body);
}

std::string render_place_cards(const std::unordered_map<std::string, std::uint64_t>& places) {
  std::string html = R"(<div class="cards">)";
  for (const auto& [name, count] : places) {
    html += fmt::format(R"(<a class="card" href="/search?q={}"><div class="stat">{}</div><h3>{}</h3><p>assets</p></a>)",
                        url_encode(name), human_count(count), html_escape(name));
  }
  html += "</div>";
  return html;
}

} // namespace

App::App(Config config, Database& db, Runtime& runtime)
    : config_(std::move(config)), db_(db), runtime_(&runtime) {}

App::App(Config config, Database& db) : config_(std::move(config)), db_(db) {}

void App::handle(const kiwaii::http::Request& request, kiwaii::http::RequestResponder respond) {
  HttpRequest copy;
  copy.method = std::string{kiwaii::http::to_string(request.method)};
  copy.path = std::string{request.path()};
  copy.query = std::string{request.query()};
  copy.body = std::string{request.body};
  for (const auto& entry : request.headers) {
    copy.headers.emplace_back(std::string{std::get<0>(entry)}, std::string{std::get<1>(entry)});
  }
  copy.cookies = parse_cookies(request.header("cookie").value_or(""));
  copy.query_params = parse_form(copy.query);

  // Media is served through dojio async reads: resolve access on a worker, then
  // open/fstat/pread the picture on the event loop and complete the response.
  if (request.method == kiwaii::http::Method::Get && is_media_path(copy.path)) {
    runtime_->submit([this, request = std::move(copy), respond = std::move(respond)]() mutable {
      MediaResolution resolution = resolve_media_request(db_, request);
      if (!resolution.ok) {
        HttpResponse response = resolution.status == 401 ? HttpResponse::text(401, "unauthorized\n")
                                                         : HttpResponse::text(404, "not found\n");
        runtime_->post([respond = std::move(respond), response = std::move(response)]() mutable {
          complete_response(std::move(respond), std::move(response));
        });
        return;
      }
      if (resolution.needs_preview) {
        std::error_code ignored;
        if (std::filesystem::exists(resolution.path, ignored)) {
          resolution.needs_preview = false; // already cached on a previous request
        }
      }
      if (resolution.needs_preview) {
        // Lazy preview: read the original asynchronously, render the large JPEG
        // on a worker, cache it next to the thumbnail, then serve the bytes.
        runtime_->read_file_async(
            resolution.source_path,
            [this, respond = std::move(respond), resolution](Result<std::string> data) mutable {
              if (!data.has_value()) {
                runtime_->post([respond = std::move(respond)]() mutable {
                  complete_response(std::move(respond), HttpResponse::text(404, "file not found\n"));
                });
                return;
              }
              runtime_->submit([this, respond = std::move(respond), resolution,
                                bytes = std::move(*data)]() mutable {
                std::string preview = derive_preview(bytes, resolution.source_mime);
                if (!preview.empty()) {
                  (void)write_file(resolution.path, preview);
                }
                runtime_->post([respond = std::move(respond), resolution,
                                preview = std::move(preview)]() mutable {
                  HttpResponse response =
                      preview.empty()
                          ? HttpResponse::text(404, "preview unavailable\n")
                          : HttpResponse::bytes(200, std::move(preview), resolution.mime, resolution.disposition);
                  complete_response(std::move(respond), std::move(response));
                });
              });
            });
        return;
      }
      runtime_->read_file_async(
          resolution.path,
          [this, respond = std::move(respond), resolution](Result<std::string> data) mutable {
            HttpResponse response = data.has_value()
                                        ? HttpResponse::bytes(200, std::move(*data), resolution.mime,
                                                              resolution.disposition)
                                        : HttpResponse::text(404, "file not found\n");
            runtime_->post([respond = std::move(respond), response = std::move(response)]() mutable {
              complete_response(std::move(respond), std::move(response));
            });
          });
    });
    return;
  }

  runtime_->submit([this, request = std::move(copy), respond = std::move(respond)]() mutable {
    HttpResponse response;
    try {
      response = route(request);
    } catch (const std::exception& error) {
      response = HttpResponse::text(500, fmt::format("internal error: {}\n", error.what()));
    } catch (...) {
      response = HttpResponse::text(500, "internal error\n");
    }
    runtime_->post([respond = std::move(respond), response = std::move(response)]() mutable {
      complete_response(std::move(respond), std::move(response));
    });
  });
}

MediaResolution App::resolve_media(const HttpRequest& request) const { return resolve_media_request(db_, request); }

void App::seed_demo() {
  if (!config_.seed_demo()) {
    return;
  }
  // Demo data is owned by an existing account: hyperpix never creates a
  // default administrator, so an operator has to add one first with
  // `hyperpix user add --admin`.
  const auto users = db_.users();
  if (users.empty()) {
    return;
  }
  const auto admin_it = std::find_if(users.begin(), users.end(), [](const User& user) { return user.is_admin(); });
  const User& admin = admin_it != users.end() ? *admin_it : users.front();
  if (db_.stats(admin.id).assets != 0) {
    return;
  }
  // Demo files live in the account's own directories, falling back to the
  // instance-wide ones for legacy accounts that predate the two-directory model.
  const std::string media_dir = admin.media_dir.empty() ? config_.originals_dir : admin.media_dir;
  const std::string data_root = admin.data_dir.empty() ? config_.thumbs_dir : fmt::format("{}/thumbs", admin.data_dir);
  (void)create_directories(media_dir);
  (void)create_directories(data_root);
  struct DemoSpec {
    std::string_view make;
    std::string_view model;
    std::string_view city;
    std::string_view country;
    double lat;
    double lon;
  };
  const std::array<DemoSpec, 8> specs = {{
      {"Apple", "iPhone 15 Pro", "Zermatt", "Switzerland", 46.0207, 7.7491},
      {"Sony", "ILCE-7M4", "Reykjavík", "Iceland", 64.1466, -21.9426},
      {"Canon", "EOS R5", "Kyoto", "Japan", 35.0116, 135.7681},
      {"Fujifilm", "X-T5", "Lisbon", "Portugal", 38.7223, -9.1393},
      {"Apple", "iPhone 14 Pro", "Paris", "France", 48.8566, 2.3522},
      {"Nikon", "Z8", "Banff", "Canada", 51.1784, -115.5708},
      {"Google", "Pixel 9 Pro", "Sydney", "Australia", -33.8688, 151.2093},
      {"Panasonic", "DC-S5", "Oslo", "Norway", 59.9139, 10.7522},
  }};
  std::vector<Asset> created;
  const std::int64_t now = now_ms();
  for (std::uint32_t i = 0; i < 24; i += 1) {
    const auto& spec = specs[i % specs.size()];
    const std::int64_t days_ago = static_cast<std::int64_t>(i) * 4 + 1;
    const std::int64_t taken = now - days_ago * 86'400'000 - static_cast<std::int64_t>(i) * 3'600'000;
    const std::uint32_t width = 1600;
    const std::uint32_t height = i % 3 == 0 ? 1600 : (i % 3 == 1 ? 1067 : 1200);
    const std::string jpeg = render_demo_jpeg(width, height, i * 13 + 7);
    if (jpeg.empty()) {
      continue;
    }
    const std::string id = random_uuid();
    const std::string original = fmt::format("{}/{}.jpg", media_dir, id);
    if (!write_file(original, jpeg).has_value()) {
      continue;
    }
    const DerivedThumbnail derived = derive_thumbnail(jpeg, "image/jpeg");
    Asset asset;
    asset.id = id;
    asset.owner_id = admin.id;
    asset.original_name = fmt::format("IMG_{:04}.jpg", 1000 + i);
    asset.original_path = original;
    asset.mime_type = "image/jpeg";
    asset.checksum = blake2s_hex(jpeg);
    asset.file_size = jpeg.size();
    asset.width = derived.info.width;
    asset.height = derived.info.height;
    asset.kind = AssetKind::Image;
    asset.taken_at = taken;
    asset.uploaded_at = now;
    asset.updated_at = now;
    asset.exif.make = spec.make;
    asset.exif.model = spec.model;
    asset.exif.city = spec.city;
    asset.exif.country = spec.country;
    asset.exif.latitude = spec.lat;
    asset.exif.longitude = spec.lon;
    asset.exif.gps_valid = true;
    asset.exif.lens = "24-70mm F2.8";
    asset.exif.f_number = 2.8 + static_cast<double>(i % 5) * 0.4;
    asset.exif.iso = 100 + static_cast<std::int32_t>(i % 6) * 100;
    asset.exif.focal_length = 24.0 + static_cast<double>(i % 4) * 12.0;
    asset.exif.exposure_time = i % 2 == 0 ? "1/500" : "1/125";
    if (!derived.thumbnail_jpeg.empty()) {
      asset.thumbnail_path = fmt::format("{}/{}_thumb.jpg", data_root, id);
      (void)write_file(asset.thumbnail_path, derived.thumbnail_jpeg);
    }
    if (i < 4) {
      asset.set_flag(k_asset_favorite, true);
    }
    if (i == 5 || i == 17) {
      asset.set_flag(k_asset_archived, true);
    }
    if (db_.put_asset(asset).has_value()) {
      created.push_back(asset);
    }
  }
  // A few photos from previous years so the Memories page is populated.
  for (std::uint32_t i = 0; i < 6 && !created.empty(); i += 1) {
    Asset asset = created[i];
    asset.id = random_uuid();
    asset.original_path = fmt::format("{}/{}.jpg", media_dir, asset.id);
    (void)write_file(asset.original_path, render_demo_jpeg(1200, 800, 100 + i));
    asset.thumbnail_path = fmt::format("{}/{}_thumb.jpg", data_root, asset.id);
    const std::string jpeg = render_demo_jpeg(1200, 800, 100 + i);
    const DerivedThumbnail derived = derive_thumbnail(jpeg, "image/jpeg");
    (void)write_file(asset.thumbnail_path, derived.thumbnail_jpeg);
    asset.checksum = blake2s_hex(jpeg);
    asset.taken_at = now - static_cast<std::int64_t>(1 + i % 2) * 365 * 86'400'000;
    asset.original_name = fmt::format("MEMORY_{:02}.jpg", i);
    if (db_.put_asset(asset).has_value()) {
      created.push_back(asset);
    }
  }
  if (created.size() >= 6) {
    for (const auto& [name, indices] : std::vector<std::pair<std::string, std::vector<std::uint64_t>>>{
             {"Iceland 2024", {1, 2, 3}}, {"Everyday", {0, 4, 5, 6}}}) {
      Album album;
      album.id = random_uuid();
      album.owner_id = admin.id;
      album.name = name;
      album.created_at = now;
      album.updated_at = now;
      if (db_.put_album(album).has_value()) {
        for (const auto index : indices) {
          if (index < created.size()) {
            (void)db_.add_to_album(album.id, created[index].id);
          }
        }
        album.cover_asset_id = created[indices.front() % created.size()].id;
        (void)db_.put_album(album, db_.album(album.id));
      }
    }
  }
}

HttpResponse App::route(const HttpRequest& request) {
  const std::string& path = request.path;
  const std::string method = request.method;

  if (method == "GET" && starts_with(path, "/static/")) {
    std::string_view body;
    std::string content_type = "text/javascript; charset=utf-8";
    if (path == "/static/app.css") {
      body = app_css();
      content_type = "text/css; charset=utf-8";
    } else if (path == "/static/app.js") {
      body = app_js();
    } else if (path == "/static/htmx.min.js") {
      body = htmx_js();
    } else if (path == "/static/leaflet.js") {
      body = leaflet_js();
    } else if (path == "/static/leaflet.css") {
      body = leaflet_css();
      content_type = "text/css; charset=utf-8";
    } else if (path == "/static/leaflet.markercluster.js") {
      body = markercluster_js();
    } else if (path == "/static/markercluster.css") {
      body = markercluster_css();
      content_type = "text/css; charset=utf-8";
    } else if (path == "/static/map.js") {
      body = map_js();
    } else {
      return HttpResponse::text(404, "not found\n");
    }
    HttpResponse response;
    response.status = 200;
    response.content_type = std::move(content_type);
    response.body = std::string{body};
    // embedded bundles change every build: never let a browser cache a stale copy
    response.headers.emplace_back("cache-control", "no-store");
    return response;
  }
  // The application logo is the real embed/hyperpix.svg asset. /icon.svg is
  // kept as an alias so existing bookmarks and favicon caches keep working.
  if (method == "GET" && (path == "/hyperpix.svg" || path == "/icon.svg")) {
    HttpResponse response;
    response.status = 200;
    response.content_type = "image/svg+xml";
    response.body = std::string{icon_svg()};
    response.headers.emplace_back("cache-control", "no-store");
    return response;
  }
  if (method == "GET" && path == "/favicon.ico") {
    return HttpResponse::bytes(200, std::string{icon_svg()}, "image/svg+xml");
  }
  if (method == "GET" && path == "/api/health") {
    return HttpResponse::json(200, R"({"status":"ok"})");
  }
  if (method == "GET" && path == "/api/server-info") {
    return HttpResponse::json(200, fmt::format(R"({{"version":"{}","build":"release","instanceName":"{}","trashDays":{}}})",
                                                HYPERPIX_VERSION, json_escape(config_.instance_name),
                                                config_.trash_retention_days));
  }
  if (method == "GET" && path == "/api/server-version") {
    return HttpResponse::json(200, fmt::format(R"({{"major":{},"minor":{},"patch":{}}})",
                                                HYPERPIX_VERSION_MAJOR, HYPERPIX_VERSION_MINOR,
                                                HYPERPIX_VERSION_PATCH));
  }
  // API login is public: handled before the authenticated /api gate below.
  if (method == "POST" && path == "/api/auth/login") {
    std::string email;
    std::string password;
    const auto content_type = to_lower(request.header("content-type").value_or(""));
    if (content_type.find("application/json") != std::string::npos) {
      const auto extract = [&](std::string_view field) -> std::string {
        const auto key = fmt::format("\"{}\"", field);
        const auto start = request.body.find(key);
        if (start == std::string::npos) return {};
        const auto colon = request.body.find(':', start + key.size());
        if (colon == std::string::npos) return {};
        const auto quote = request.body.find('\"', colon);
        if (quote == std::string::npos) return {};
        const auto end = request.body.find('\"', quote + 1);
        return end == std::string::npos ? std::string{} : request.body.substr(quote + 1, end - quote - 1);
      };
      email = extract("email");
      password = extract("password");
    } else {
      const auto form = parse_form(request.body);
      email = form.count("email") != 0 ? form.at("email") : "";
      password = form.count("password") != 0 ? form.at("password") : "";
    }
    const std::string throttle_key = to_lower(email);
    if (!login_throttle().allow(throttle_key, now_ms())) {
      return HttpResponse::json(429, R"({"message":"too many attempts"})");
    }
    const auto account = db_.user_by_email(email);
    const bool valid = account.has_value() && verify_password(password, account->password_hash);
    if (!account.has_value()) {
      (void)verify_password(password, dummy_password_hash());
    }
    if (!valid) {
      login_throttle().fail(throttle_key, now_ms());
      return HttpResponse::json(401, R"({"message":"incorrect email or password"})");
    }
    login_throttle().success(throttle_key);
    Session session;
    session.token = random_hex(32);
    session.user_id = account->id;
    session.created_at = now_ms();
    session.expires_at = session.created_at + config_.session_ttl_seconds * 1000;
    (void)db_.put_session(session);
    return HttpResponse::json(200, fmt::format(R"({{"accessToken":"{}","userId":"{}","userEmail":"{}","name":"{}","isAdmin":{},"shouldChangePassword":false}})",
                                               session.token, account->id, json_escape(account->email),
                                               json_escape(account->name), account->is_admin() ? "true" : "false"));
  }
  // Public shared-link media (/api/share/...) is served by the dojio async
  // media path in App::handle().

  const Auth auth = authenticate(db_, request);
  if (method == "GET" && path == "/auth/login") {
    const std::string next = safe_next(request.param("next"), "/photos");
    if (auth.user.has_value()) {
      return redirect_for(request, next);
    }
    return HttpResponse::html(200, login_page(config_, "", "", next));
  }
  // The root is the login-first page for visitors who are not signed in.
  if (method == "GET" && path == "/" && !auth.user.has_value()) {
    return HttpResponse::html(200, login_page(config_, "", "", "/photos"));
  }
  if (method == "POST" && path == "/auth/login") {
    const auto form = parse_form(request.body);
    const auto email = form.find("email");
    const auto password = form.find("password");
    const std::string next = safe_next(form.count("next") != 0 ? form.at("next") : request.param("next"), "/photos");
    if (email == form.end() || password == form.end()) {
      return HttpResponse::html(400, login_page(config_, "Email and password are required", "", next));
    }
    const std::string throttle_key = to_lower(email->second);
    if (!login_throttle().allow(throttle_key, now_ms())) {
      return HttpResponse::html(429, login_page(config_, "Too many attempts. Try again later.", email->second, next));
    }
    const auto user = db_.user_by_email(email->second);
    if (user.has_value() && user->password_pending()) {
      // created by `hyperpix user add`: choose a password on first login
      return redirect_for(request, 
          fmt::format("/auth/welcome?email={}&next={}", url_encode(user->email), url_encode(next)));
    }
    const bool valid = user.has_value() && verify_password(password->second, user->password_hash);
    if (!user.has_value()) {
      (void)verify_password(password->second, dummy_password_hash()); // constant-time-ish unknown user
    }
    if (!valid) {
      login_throttle().fail(throttle_key, now_ms());
      return HttpResponse::html(401, login_page(config_, "Incorrect email or password", email->second, next));
    }
    login_throttle().success(throttle_key);
    Session session;
    session.token = random_hex(32);
    session.user_id = user->id;
    session.created_at = now_ms();
    session.expires_at = session.created_at + config_.session_ttl_seconds * 1000;
    (void)db_.put_session(session);
    Activity activity;
    activity.id = random_uuid();
    activity.user_id = user->id;
    activity.action = "auth.login";
    activity.created_at = now_ms();
    db_.log(activity);
    return redirect_for(request, next, make_cookie(k_session_cookie, session.token, "/", config_.session_ttl_seconds));
  }
  if (method == "POST" && path == "/auth/logout") {
    if (!auth.token.empty()) {
      db_.delete_session(auth.token);
    }
    return redirect_for(request, "/auth/login", make_cookie(k_session_cookie, "", "/", -1));
  }
  if (method == "GET" && path == "/auth/welcome") {
    const std::string email = request.param("email");
    const std::string next = safe_next(request.param("next"), "/photos");
    const auto user = db_.user_by_email(email);
    if (!user.has_value() || !user->password_pending()) {
      return redirect_for(request, "/auth/login");
    }
    return HttpResponse::html(200, welcome_page(config_, email, "", next));
  }
  if (method == "POST" && path == "/auth/welcome") {
    const auto form = parse_form(request.body);
    const std::string email = form.count("email") != 0 ? form.at("email") : "";
    const std::string password = form.count("password") != 0 ? form.at("password") : "";
    const std::string confirm = form.count("confirm") != 0 ? form.at("confirm") : "";
    const std::string next = safe_next(form.count("next") != 0 ? form.at("next") : request.param("next"), "/photos");
    const auto user = db_.user_by_email(email);
    if (!user.has_value() || !user->password_pending()) {
      return redirect_for(request, "/auth/login");
    }
    if (password.size() < 6) {
      return HttpResponse::html(400, welcome_page(config_, email, "Password must be at least 6 characters", next));
    }
    if (password != confirm) {
      return HttpResponse::html(400, welcome_page(config_, email, "Passwords do not match", next));
    }
    User updated = *user;
    updated.password_hash = hash_password(password);
    updated.set_flag(k_user_password_pending, false);
    (void)db_.put_user(updated);
    Session session;
    session.token = random_hex(32);
    session.user_id = updated.id;
    session.created_at = now_ms();
    session.expires_at = session.created_at + config_.session_ttl_seconds * 1000;
    (void)db_.put_session(session);
    return redirect_for(request, next,
                                  make_cookie(k_session_cookie, session.token, "/", config_.session_ttl_seconds));
  }

  if (!auth.user.has_value()) {
    if (starts_with(path, "/api/") && !starts_with(path, "/api/share/")) {
      return HttpResponse::json(401, R"({"error":"unauthorized"})");
    }
    if (method == "GET" && !starts_with(path, "/share/")) {
      return redirect_for(request, fmt::format("/auth/login?next={}", url_encode(path)));
    }
  }

  if (method == "GET" && path == "/") {
    return redirect_for(request, "/photos");
  }

  // ---- public share ------------------------------------------------------
  if (method == "GET" && starts_with(path, "/share/")) {
    const std::string key = path.substr(7);
    const auto share = db_.share_by_key(key);
    if (!share.has_value()) {
      return HttpResponse::html(404, render_error_page(*this, db_, std::nullopt, request, 404, "This shared link does not exist"));
    }
    if (share->expires_at != 0 && share->expires_at < now_ms()) {
      return HttpResponse::html(410, render_error_page(*this, db_, std::nullopt, request, 410, "This shared link has expired"));
    }
    std::vector<Asset> assets;
    std::string title = share->description;
    if (share->type == ShareType::Album) {
      if (const auto album = db_.album(share->target_id); album.has_value()) {
        assets = db_.album_assets(album->id);
        if (title.empty()) {
          title = album->name;
        }
      }
    } else if (const auto asset = db_.asset(share->target_id); asset.has_value()) {
      assets.push_back(*asset);
      if (title.empty()) {
        title = asset->original_name;
      }
    }
    std::string body = fmt::format(R"(<div class="page-head"><div><h1>{}</h1><p>{} items · Shared with you</p></div></div>)",
                                   html_escape(title), human_count(assets.size()));
    if (share->type == ShareType::Asset && !assets.empty()) {
      const auto& asset = assets.front();
      // Browsers cannot render HEIC/HEIF/JXL/TIFF; serve the JPEG preview (which
      // libvips generated at import) instead of the raw original. Videos keep
      // the original stream.
      const std::string variant = asset.kind == AssetKind::Video ? "original" : "preview";
      body += fmt::format(R"(<div class="viewer" style="position:relative;height:calc(100dvh - 150px);border-radius:16px;overflow:hidden"><div class="viewer-stage"><img class="viewer-media" src="/api/share/{}/{}/{}" alt=""></div></div>)", share->key, variant, asset.id);
    } else {
      body += shared_asset_grid(assets, share->key);
    }
    const std::string html = fmt::format(
        R"(<!doctype html><html lang="en" class="dark"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>{} · {}</title><link rel="stylesheet" href="/static/app.css?v=0.2.0"></head><body><main class="content" style="height:100dvh"><div class="brand" style="padding:8px 6px 18px">{}<span class="brand-name">{}</span></div>{}<div class="auth-footer">Shared with Hyperpix</div></main></body></html>)",
        html_escape(title), html_escape(config_.instance_name), logo(30), html_escape(config_.instance_name), body);
    return HttpResponse::html(200, std::move(html));
  }

  if (!auth.user.has_value()) {
    return redirect_for(request, "/auth/login");
  }
  const User& user = *auth.user;

  // ---- assets API --------------------------------------------------------
  if (method == "POST" && (path == "/api/assets" || path == "/upload")) {
    return upload_assets(config_, db_, jobs_, request, user);
  }
  if (method == "GET" && path == "/api/assets") {
    auto assets = db_.assets(user.id, AssetView::Active, request.param("cursor"), 100);
    std::string array = "[";
    for (std::uint64_t i = 0; i < assets.size(); i += 1) {
      if (i != 0) {
        array += ",";
      }
      array += asset_json(assets[i]);
    }
    array += "]";
    return HttpResponse::json(200, std::move(array));
  }
  if (starts_with(path, "/api/assets/")) {
    // thumbnail/preview/original are handled by the async media path in handle()
    if (path.size() > 12) {
      const std::string plain_id = path.substr(12);
      if (method == "GET" && plain_id.find('/') == std::string::npos) {
        const auto asset = db_.asset(plain_id);
        if (!asset.has_value() || asset->owner_id != user.id) {
          return HttpResponse::json(404, R"({"error":"not found"})");
        }
        return HttpResponse::json(200, asset_json(*asset));
      }
      if (method == "DELETE" && plain_id.find('/') == std::string::npos) {
        const auto asset = db_.asset(plain_id);
        if (asset.has_value() && asset->owner_id == user.id) {
          (void)db_.remove_asset(*asset);
          std::error_code ignored;
          std::filesystem::remove(asset->original_path, ignored);
          if (!asset->thumbnail_path.empty()) {
            std::filesystem::remove(asset->thumbnail_path, ignored);
          }
          if (!asset->preview_path.empty()) {
            std::filesystem::remove(asset->preview_path, ignored);
          }
        }
        return HttpResponse::json(200, R"({"status":"deleted"})");
      }
    }
  }
  if (method == "GET" && path == "/api/map/markers") {
    return HttpResponse::json(200, map_markers_json(db_, user));
  }
  if (method == "GET" && path == "/api/server-stats") {
    const Stats stats = db_.stats(user.id);
    return HttpResponse::json(200, fmt::format(R"({{"assets":{},"images":{},"videos":{},"trashed":{},"bytes":{},"albums":{}}})",
                                               stats.assets, stats.images, stats.videos, stats.trashed, stats.bytes, stats.albums));
  }

  // ---- asset location (EXIF + manual editing) ----------------------------
  if (method == "GET" && starts_with(path, "/assets/") && ends_with(path, "/location")) {
    const std::string id = path.substr(8, path.size() - 8 - 9);
    const auto asset = db_.asset(id);
    if (!asset.has_value() || asset->owner_id != user.id) {
      return HttpResponse::text(404, "asset not found\n");
    }
    const bool has_location =
        asset->exif.gps_valid || asset->exif.latitude != 0.0 || asset->exif.longitude != 0.0;
    const std::string clear_button =
        has_location ? R"(<button class="btn danger" type="submit" name="clear" value="1">Remove location</button>)" : std::string{};
    const std::string form = fmt::format(
        R"(<form method="post" action="/assets/{0}/location" hx-post="/assets/{0}/location"><input type="hidden" name="back" value="viewer"><p class="muted">Click the map or drag the marker to set the photo location.</p><div class="location-picker" data-tiles="{1}" data-attribution="{2}" data-lat="{3:.6f}" data-lon="{4:.6f}"></div><div class="field-row"><div class="field"><label>Latitude</label><input id="loc-lat" name="lat" value="{3:.6f}"></div><div class="field"><label>Longitude</label><input id="loc-lon" name="lon" value="{4:.6f}"></div></div><div class="field-row"><div class="field"><label>City</label><input name="city" value="{5}"></div><div class="field"><label>Country</label><input name="country" value="{6}"></div></div><div class="modal-actions">{7}<button class="btn primary" type="submit">Save location</button></div></form>)",
        id, html_escape(config_.map_tile_url), html_escape(config_.map_attribution), asset->exif.latitude,
        asset->exif.longitude, html_escape(asset->exif.city), html_escape(asset->exif.country), clear_button);
    return HttpResponse::html(200, render_modal("Set location", form));
  }
  if (method == "POST" && starts_with(path, "/assets/") && ends_with(path, "/location")) {
    const std::string id = path.substr(8, path.size() - 8 - 9);
    const auto asset = db_.asset(id);
    if (!asset.has_value() || asset->owner_id != user.id) {
      return HttpResponse::text(404, "asset not found\n");
    }
    const auto form = parse_form(request.body);
    Asset updated = *asset;
    if (form.count("clear") != 0) {
      updated.exif.latitude = 0.0;
      updated.exif.longitude = 0.0;
      updated.exif.gps_valid = false;
      updated.exif.city.clear();
      updated.exif.country.clear();
    } else {
      const std::string lat_text = form.count("lat") != 0 ? form.at("lat") : "";
      const std::string lon_text = form.count("lon") != 0 ? form.at("lon") : "";
      char* end = nullptr;
      const double lat = std::strtod(lat_text.c_str(), &end); // C API boundary
      const bool lat_ok = end != lat_text.c_str() && *end == '\0';
      end = nullptr;
      const double lon = std::strtod(lon_text.c_str(), &end); // C API boundary
      const bool lon_ok = end != lon_text.c_str() && *end == '\0';
      if (!lat_ok || !lon_ok || lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) {
        return HttpResponse::text(400, "invalid coordinates\n");
      }
      updated.exif.latitude = lat;
      updated.exif.longitude = lon;
      updated.exif.gps_valid = true;
      if (form.count("city") != 0) {
        updated.exif.city = form.at("city");
      }
      if (form.count("country") != 0) {
        updated.exif.country = form.at("country");
      }
    }
    updated.updated_at = now_ms();
    (void)db_.put_asset(updated, *asset);
    return redirect_for(request, fmt::format("/photos/{}", id));
  }

  // ---- asset actions -----------------------------------------------------
  for (const auto& [suffix, action] : std::vector<std::pair<std::string, std::string>>{
           {"/favorite", "favorite"}, {"/archive", "archive"}, {"/unarchive", "unarchive"}, {"/trash", "trash"},
           {"/restore", "restore"}, {"/delete", "delete"}}) {
    const std::string id = asset_id_from(path, "/assets/", suffix);
    if (method == "POST" && !id.empty()) {
      const auto asset = db_.asset(id);
      if (!asset.has_value() || asset->owner_id != user.id) {
        return HttpResponse::text(404, "asset not found\n");
      }
      Asset updated = *asset;
      updated.updated_at = now_ms();
      if (action == "favorite") {
        updated.set_flag(k_asset_favorite, !updated.favorite());
      }
      if (action == "archive") {
        updated.set_flag(k_asset_archived, true);
      }
      if (action == "unarchive") {
        updated.set_flag(k_asset_archived, false);
      }
      if (action == "trash") {
        updated.set_flag(k_asset_trashed, true);
        updated.set_flag(k_asset_archived, false);
      }
      if (action == "restore") {
        updated.set_flag(k_asset_trashed, false);
      }
      if (action == "delete") {
        (void)db_.remove_asset(updated);
        std::error_code ignored;
        std::filesystem::remove(updated.original_path, ignored);
        if (!updated.thumbnail_path.empty()) {
          std::filesystem::remove(updated.thumbnail_path, ignored);
        }
        if (!updated.preview_path.empty()) {
          std::filesystem::remove(updated.preview_path, ignored);
        }
        return redirect_for(request, "/trash"); // the viewer URL no longer exists
      }
      (void)db_.put_asset(updated, *asset);
      Activity activity;
      activity.id = random_uuid();
      activity.user_id = user.id;
      activity.action = "asset." + action;
      activity.entity_type = "asset";
      activity.entity_id = id;
      activity.created_at = now_ms();
      db_.log(activity);
      const auto action_form = parse_form(request.body);
      const bool back_viewer = request.param("back") == "viewer" ||
                               (action_form.count("back") != 0 && action_form.at("back") == "viewer");
      if (back_viewer) {
        return redirect_for(request, fmt::format("/photos/{}", id));
      }
      return redirect_for(request, referer_or(request, "/photos"));
    }
  }

  // ---- photos ------------------------------------------------------------
  if (method == "GET" && (path == "/photos" || path == "/recent")) {
    // Upload lives in the top navbar only; keep the page header free of it.
    const std::string body = page_head(path == "/recent" ? "Recently Added" : "Photos",
                                       fmt::format("{} items in your library", human_count(db_.stats(user.id).assets))) +
                             timeline_page(db_, user, AssetView::Active, "");
    return HttpResponse::html(200, shell_for(*this, db_, user, path == "/recent" ? "recent" : "photos", "Photos", body, request));
  }
  if (method == "GET" && path == "/photos/timeline") {
    return HttpResponse::html(200, timeline_fragment_page(db_, user, AssetView::Active, request.param("cursor")));
  }
  if (method == "GET" && starts_with(path, "/photos/") && path.size() > 8) {
    const std::string id = path.substr(8);
    const auto asset = db_.asset(id);
    if (!asset.has_value() || asset->owner_id != user.id) {
      return HttpResponse::html(404, render_error_page(*this, db_, user, request, 404, "Photo not found"));
    }
    const auto all = db_.assets(user.id, AssetView::Active, "", 100000);
    std::string previous;
    std::string next;
    for (std::uint64_t i = 0; i < all.size(); i += 1) {
      if (all[i].id == id) {
        if (i > 0) {
          previous = all[i - 1].id;
        }
        if (i + 1 < all.size()) {
          next = all[i + 1].id;
        }
        break;
      }
    }
    const bool info = request.param("info") == "1";
    const std::string body = asset_viewer(config_, user, *asset, previous, next, info, false);
    Shell sh;
    sh.config = &config_;
    sh.user = user;
    sh.title = asset->original_name;
    sh.theme = theme_for(request);
    sh.stats = db_.stats(user.id);
    sh.viewer = true;
    return HttpResponse::html(200, shell(sh, body));
  }

  // ---- favorites / archive / trash --------------------------------------
  const auto simple_view = [&](AssetView view, std::string_view active, std::string_view title, std::string subtitle,
                               std::string actions) -> HttpResponse {
    auto assets = db_.assets(user.id, view, request.param("cursor"), k_page_size + 1);
    bool more = assets.size() > k_page_size;
    if (more) {
      assets.resize(k_page_size);
    }
    std::string body = page_head(title, subtitle, std::move(actions));
    body += timeline(assets, assets.empty() ? std::string{} : assets.back().id, more);
    return HttpResponse::html(200, shell_for(*this, db_, user, std::string{active}, std::string{title}, std::move(body), request));
  };
  if (method == "GET" && path == "/favorites") {
    return simple_view(AssetView::Favorites, "favorites", "Favorites", "Your favorite photos and videos", "");
  }
  if (method == "GET" && path == "/archive") {
    return simple_view(AssetView::Archived, "archive", "Archive", "Items hidden from your timeline", "");
  }
  if (method == "GET" && path == "/trash") {
    return simple_view(AssetView::Trashed, "trash", "Trash",
                       fmt::format("Items are permanently removed after {} days", config_.trash_retention_days),
                       fmt::format(R"(<form method="post" action="/admin/trash/empty" hx-post="/admin/trash/empty" hx-confirm="Permanently delete all trashed items?"><button class="btn danger" type="submit">{}</button></form>)", "Empty trash"));
  }

  // ---- albums ------------------------------------------------------------
  if (method == "GET" && path == "/albums") {
    const auto albums = db_.albums(user.id);
    const std::string body = page_head("Albums", fmt::format("{} albums", albums.size()),
                                       fmt::format(R"(<a class="btn primary" href="/albums/new" hx-get="/albums/new" hx-target="#modal-root" hx-swap="innerHTML">{}<span>Create album</span></a>)", icon("plus", 18))) +
                             render_album_grid(db_, user, albums);
    return HttpResponse::html(200, shell_for(*this, db_, user, "albums", "Albums", body, request));
  }
  if (method == "GET" && path == "/albums/new") {
    return HttpResponse::html(200, render_modal("Create album", R"(<form method="post" action="/albums" hx-post="/albums"><div class="field"><label>Album name</label><input name="name" required autofocus maxlength="120"></div><div class="field"><label>Description</label><textarea name="description" rows="3"></textarea></div><div class="modal-actions"><button class="btn" type="button" data-close-modal>Cancel</button><button class="btn primary" type="submit">Create</button></div></form>)"));
  }
  if (method == "POST" && path == "/albums") {
    const auto form = parse_form(request.body);
    const auto name = form.find("name");
    if (name == form.end() || trim(name->second).empty()) {
      return HttpResponse::text(400, "album name required\n");
    }
    Album album;
    album.id = random_uuid();
    album.owner_id = user.id;
    album.name = trim(name->second);
    const auto description = form.find("description");
    album.description = description == form.end() ? "" : description->second;
    album.created_at = now_ms();
    album.updated_at = now_ms();
    (void)db_.put_album(album);
    return redirect_for(request, fmt::format("/albums/{}", album.id));
  }
  // Note: the generic detail route must not swallow /albums/{id}/add, /share or
  // /delete sub-paths (the "Add photos" modal fetches /albums/{id}/add).
  if (method == "GET" && starts_with(path, "/albums/") && path.size() > 8 &&
      path.find('/', 8) == std::string::npos) {
    const std::string album_id = path.substr(8);
    if (album_id == "new") {
      return HttpResponse::text(404, "not found\n");
    }
    const auto album = db_.album(album_id);
    if (!album.has_value() || album->owner_id != user.id) {
      return HttpResponse::html(404, render_error_page(*this, db_, user, request, 404, "Album not found"));
    }
    const auto assets = db_.album_assets(album->id);
    const std::string body = page_head(album->name, fmt::format("{} items · {}", human_count(assets.size()), album->description),
                                       fmt::format(R"(<a class="btn" href="/albums/{0}/add" hx-get="/albums/{0}/add" hx-target="#modal-root" hx-swap="innerHTML">{1}<span>Add photos</span></a><a class="btn" href="/sharing/new?album={0}" hx-get="/sharing/new?album={0}" hx-target="#modal-root" hx-swap="innerHTML">{2}<span>Share</span></a><form method="post" action="/albums/{0}/delete" hx-post="/albums/{0}/delete" hx-confirm="Delete this album?"><button class="btn danger" type="submit">{3}</button></form>)",
                                                   album->id, icon("plus", 18), icon("sharing", 18), icon("trash", 18))) +
                             asset_grid(assets);
    return HttpResponse::html(200, shell_for(*this, db_, user, "albums", album->name, body, request));
  }
  if (method == "GET" && path.ends_with("/add") && starts_with(path, "/albums/")) {
    const std::string album_id = path.substr(8, path.size() - 8 - 4);
    const auto album = db_.album(album_id);
    if (!album.has_value() || album->owner_id != user.id) {
      return HttpResponse::text(404, "album not found\n");
    }
    auto assets = db_.assets(user.id, AssetView::Active, "", 300);
    std::string options;
    for (const auto& asset : assets) {
      if (!db_.album_contains(album->id, asset.id)) {
        options += fmt::format(R"(<label class="pick-row"><input type="checkbox" name="asset_id" value="{}"><img src="/api/assets/{}/thumbnail" alt=""><span>{}</span></label>)", asset.id, asset.id, html_escape(asset.original_name));
      }
    }
    if (options.empty()) {
      options = R"(<p class="muted">Every photo is already in this album.</p>)";
    }
    return HttpResponse::html(200, render_modal(fmt::format("Add to {}", album->name),
                                                fmt::format(R"(<form method="post" action="/albums/{}/add" hx-post="/albums/{}/add"><div class="pick-list">{}</div><div class="modal-actions"><button class="btn" type="button" data-close-modal>Cancel</button><button class="btn primary" type="submit">Add selected</button></div></form>)", album->id, album->id, options)));
  }
  if (method == "POST" && path.ends_with("/add") && starts_with(path, "/albums/")) {
    const std::string album_id = path.substr(8, path.size() - 8 - 4);
    const auto album = db_.album(album_id);
    if (!album.has_value() || album->owner_id != user.id) {
      return HttpResponse::text(404, "album not found\n");
    }
    // parse_pairs preserves repeated keys so every checked photo is added
    for (const auto& [key, value] : parse_pairs(request.body)) {
      if (key == "asset_id") {
        (void)db_.add_to_album(album->id, value);
      }
    }
    return redirect_for(request, fmt::format("/albums/{}", album->id));
  }
  if (method == "POST" && path.ends_with("/delete") && starts_with(path, "/albums/")) {
    const std::string album_id = path.substr(8, path.size() - 8 - 7);
    const auto album = db_.album(album_id);
    if (album.has_value() && album->owner_id == user.id) {
      (void)db_.delete_album(album->id);
    }
    return redirect_for(request, "/albums");
  }
  if (method == "POST" && path.ends_with("/share") && starts_with(path, "/albums/")) {
    const std::string album_id = path.substr(8, path.size() - 8 - 6);
    const auto album = db_.album(album_id);
    if (!album.has_value() || album->owner_id != user.id) {
      return HttpResponse::text(404, "album not found\n");
    }
    SharedLink share;
    share.id = random_uuid();
    share.key = random_hex(12);
    share.owner_id = user.id;
    share.target_id = album->id;
    share.description = album->name;
    share.type = ShareType::Album;
    share.created_at = now_ms();
    (void)db_.put_share(share);
    return redirect_for(request, "/sharing/links");
  }

  // ---- sharing -----------------------------------------------------------
  if (method == "GET" && path == "/sharing/new") {
    const std::string album_id = request.param("album");
    const std::string asset_id = request.param("asset");
    std::string target_type;
    std::string target_id;
    std::string title;
    if (!album_id.empty()) {
      const auto album = db_.album(album_id);
      if (!album.has_value() || album->owner_id != user.id) {
        return HttpResponse::text(404, "album not found\n");
      }
      target_type = "album";
      target_id = album->id;
      title = album->name;
    } else if (!asset_id.empty()) {
      const auto asset = db_.asset(asset_id);
      if (!asset.has_value() || asset->owner_id != user.id) {
        return HttpResponse::text(404, "asset not found\n");
      }
      target_type = "asset";
      target_id = asset->id;
      title = asset->original_name;
    } else {
      return HttpResponse::text(400, "missing share target\n");
    }
    const std::string form = fmt::format(
        R"(<form method="post" action="/sharing/links" hx-post="/sharing/links"><input type="hidden" name="target_type" value="{}"><input type="hidden" name="target_id" value="{}"><p class="muted">Anyone with the link can view <b>{}</b> without an account.</p><div class="field"><label>Description (optional)</label><input name="description" maxlength="120" value="{}"></div><div class="field"><label>Expires after</label><select name="expires_days"><option value="0">Never</option><option value="1">1 day</option><option value="7">7 days</option><option value="30">30 days</option></select></div><div class="modal-actions"><button class="btn" type="button" data-close-modal>Cancel</button><button class="btn primary" type="submit">Create link</button></div></form>)",
        target_type, target_id, html_escape(title), html_escape(title));
    return HttpResponse::html(200, render_modal("Share", form));
  }
  if (method == "GET" && path == "/sharing") {
    return redirect_for(request, "/sharing/links"); // "Sharing" is an alias of "Shared Links"
  }
  if (method == "GET" && path == "/sharing/links") {
    // Never build public links from the raw Host header (host-header injection,
    // wrong scheme behind TLS): use the configured base URL.
    std::string base = config_.base_url;
    while (!base.empty() && base.back() == '/') {
      base.pop_back();
    }
    const auto links = db_.shares(user.id);
    const auto albums = db_.albums(user.id);
    std::string rows;
    for (const auto& share : links) {
      std::string target = "Photo";
      if (share.type == ShareType::Album) {
        if (const auto album = db_.album(share.target_id); album.has_value()) {
          target = album->name;
        }
      } else if (const auto asset = db_.asset(share.target_id); asset.has_value()) {
        target = asset->original_name;
      }
      const std::string url = base + "/share/" + share.key;
      const std::string expires = share.expires_at == 0 ? "Never" : format_compact_date(share.expires_at);
      rows += fmt::format(
          R"(<tr><td><a href="/share/{}">{}</a><div class="share-url"><input readonly value="{}"><button class="btn small" type="button" data-copy="{}">Copy</button></div></td><td>{}</td><td>{}</td><td>{}</td><td><form method="post" action="/sharing/links/{}/delete" hx-post="/sharing/links/{}/delete"><button class="btn small danger" type="submit">Delete</button></form></td></tr>)",
          share.key, html_escape(share.description.empty() ? target : share.description), html_escape(url), html_escape(url),
          share.type == ShareType::Album ? "Album" : "Photo", html_escape(target), expires, share.id, share.id);
    }
    if (rows.empty()) {
      rows = R"(<tr><td colspan="5" class="muted">No shared links yet. Share a photo from the viewer or an album from its page.</td></tr>)";
    }
    std::string album_options;
    for (const auto& album : albums) {
      album_options += fmt::format(R"(<option value="{}">{}</option>)", album.id, html_escape(album.name));
    }
    const std::string body = page_head("Shared Links", "Public links to photos and albums", "") +
                             fmt::format(R"(<div class="card" style="margin-bottom:18px"><h3>Create a shared link</h3><p class="muted">Share a whole album, or open a photo and use the share button for a single image.</p><form method="post" action="/sharing/links" hx-post="/sharing/links" class="hstack"><input type="hidden" name="target_type" value="album"><select name="album_id" class="btn">{}</select><button class="btn primary" type="submit">Create album link</button></form></div><div class="card"><table class="table"><thead><tr><th>Link</th><th>Type</th><th>Target</th><th>Expires</th><th></th></tr></thead><tbody>{}</tbody></table></div>)",
                                                album_options, rows);
    return HttpResponse::html(200, shell_for(*this, db_, user, "shared-links", "Shared Links", body, request));
  }
  if (method == "POST" && path == "/sharing/links") {
    const auto form = parse_form(request.body);
    std::string target_type = form.count("target_type") != 0 ? form.at("target_type") : "";
    std::string target_id = form.count("target_id") != 0 ? form.at("target_id") : "";
    if (target_type.empty() && form.count("album_id") != 0) {
      target_type = "album";
      target_id = form.at("album_id");
    }
    if (target_id.empty()) {
      return HttpResponse::text(400, "share target required\n");
    }
    SharedLink share;
    share.id = random_uuid();
    share.key = random_hex(12);
    share.owner_id = user.id;
    share.target_id = target_id;
    share.created_at = now_ms();
    if (target_type == "asset") {
      const auto asset = db_.asset(target_id);
      if (!asset.has_value() || asset->owner_id != user.id) {
        return HttpResponse::text(404, "asset not found\n");
      }
      share.type = ShareType::Asset;
      share.description = form.count("description") != 0 && !form.at("description").empty() ? form.at("description") : asset->original_name;
    } else {
      const auto album = db_.album(target_id);
      if (!album.has_value() || album->owner_id != user.id) {
        return HttpResponse::text(404, "album not found\n");
      }
      share.type = ShareType::Album;
      share.description = form.count("description") != 0 && !form.at("description").empty() ? form.at("description") : album->name;
    }
    if (form.count("expires_days") != 0) {
      const std::int64_t days = std::strtoll(form.at("expires_days").c_str(), nullptr, 10); // C API boundary
      if (days > 0) {
        share.expires_at = share.created_at + days * 86'400'000;
      }
    }
    (void)db_.put_share(share);
    return redirect_for(request, "/sharing/links");
  }
  if (method == "POST" && starts_with(path, "/sharing/links/") && path.ends_with("/delete")) {
    const std::string id = path.substr(15, path.size() - 15 - 7);
    const auto share = db_.share(id);
    if (share.has_value() && share->owner_id == user.id) {
      db_.delete_share(share->id);
    }
    return redirect_for(request, "/sharing/links");
  }

  // ---- explore / search / map / memories ---------------------------------
  if (method == "GET" && path == "/explore") {
    const auto assets = db_.all_assets(user.id);
    std::unordered_map<std::string, std::uint64_t> cameras;
    std::unordered_map<std::string, std::uint64_t> places;
    for (const auto& asset : assets) {
      if (!asset.exif.model.empty()) {
        cameras[asset.exif.make + " " + asset.exif.model] += 1;
      }
      if (!asset.exif.city.empty()) {
        places[asset.exif.city] += 1;
      } else if (!asset.exif.country.empty()) {
        places[asset.exif.country] += 1;
      }
    }
    std::string body = page_head("Explore", "Browse your library by camera and place");
    body += R"(<h2 class="section-title">Places</h2>)" + render_place_cards(places);
    body += R"(<h2 class="section-title">Cameras</h2>)" + render_place_cards(cameras);
    const auto recent = assets.size() > 18 ? std::vector<Asset>(assets.begin(), assets.begin() + 18) : assets;
    body += R"(<h2 class="section-title">Recently taken</h2>)" + asset_grid(recent);
    return HttpResponse::html(200, shell_for(*this, db_, user, "explore", "Explore", body, request));
  }
  if (method == "GET" && path == "/search") {
    const std::string query = to_lower(request.param("q"));
    const auto assets = db_.all_assets(user.id);
    std::vector<Asset> matches;
    for (const auto& asset : assets) {
      const std::string haystack = to_lower(asset.original_name + " " + asset.description + " " + asset.exif.city + " " +
                                            asset.exif.country + " " + asset.exif.make + " " + asset.exif.model);
      if (query.empty() || haystack.find(query) != std::string::npos) {
        matches.push_back(asset);
      }
      if (matches.size() >= 200) {
        break;
      }
    }
    std::string body = page_head("Search", fmt::format("{} results for \"{}\"", matches.size(), request.param("q")));
    body += asset_grid(matches);
    return HttpResponse::html(200, shell_for(*this, db_, user, "explore", "Search", body, request));
  }
  if (method == "GET" && path == "/map") {
    const auto assets = db_.all_assets(user.id);
    std::unordered_map<std::string, std::uint64_t> places;
    std::uint64_t located = 0;
    for (const auto& asset : assets) {
      if (asset.trashed() || (!asset.exif.gps_valid && asset.exif.latitude == 0.0 && asset.exif.longitude == 0.0)) {
        continue;
      }
      located += 1;
      const std::string name = !asset.exif.city.empty() ? asset.exif.city
                                                          : (!asset.exif.country.empty() ? asset.exif.country : "Unknown");
      places[name] += 1;
    }
    std::string body = page_head("Map", fmt::format("{} of {} photos have a location", human_count(located),
                                                    human_count(assets.size())));
    body += fmt::format(
        R"(<div id="map" class="map" data-tiles="{}" data-attribution="{}"></div><script type="application/json" id="map-data">{}</script>)",
        html_escape(config_.map_tile_url), html_escape(config_.map_attribution), map_markers_json(db_, user));
    body += R"(<h2 class="section-title">Places</h2>)" + render_place_cards(places);
    if (located == 0) {
      body += fmt::format(
          R"(<div class="empty-state">{}<h2>No located photos yet</h2><p>Add GPS EXIF, or open a photo and set its location from the info panel.</p></div>)",
          icon("map", 48));
    }
    return HttpResponse::html(200, shell_for(*this, db_, user, "map", "Map", body, request));
  }
  if (method == "GET" && path == "/memories") {
    const auto now = to_datetime(now_ms());
    const auto assets = db_.all_assets(user.id);
    std::map<std::int32_t, std::vector<Asset>> by_year;
    for (const auto& asset : assets) {
      if (asset.taken_at <= 0) {
        continue; // the "Time unknown" bucket has no place in memories
      }
      const auto dt = to_datetime(asset.taken_at);
      if (dt.month == now.month && dt.day == now.day) {
        by_year[dt.year].push_back(asset);
      }
    }
    std::string body = page_head("Memories", "Photos from this day in previous years");
    if (by_year.empty()) {
      body += fmt::format(R"(<div class="empty-state">{}<h2>No memories yet</h2><p>Photos taken on this day in past years will appear here.</p></div>)", icon("memories", 48));
    }
    for (auto it = by_year.rbegin(); it != by_year.rend(); ++it) {
      body += fmt::format(R"(<h2 class="section-title">{} · {} years ago</h2>)", it->first, now.year - it->first);
      body += asset_grid(it->second);
    }
    return HttpResponse::html(200, shell_for(*this, db_, user, "memories", "Memories", body, request));
  }
  if (method == "GET" && path == "/people") {
    const std::string body = page_head("People", "People found in your library") +
                             fmt::format(R"(<div class="empty-state">{}<h2>No people yet</h2><p>Face recognition requires the machine-learning service, which is not part of this single-binary build.</p></div>)", icon("people", 48));
    return HttpResponse::html(200, shell_for(*this, db_, user, "people", "People", body, request));
  }
  if (method == "GET" && path == "/tags") {
    std::unordered_map<std::string, std::uint64_t> tags;
    for (const auto& asset : db_.all_assets(user.id)) {
      for (const auto& tag : asset.tags) {
        tags[tag] += 1;
      }
    }
    const std::string body = page_head("Tags", "Tags across your library") + render_place_cards(tags);
    return HttpResponse::html(200, shell_for(*this, db_, user, "tags", "Tags", body, request));
  }
  if (method == "GET" && path == "/locked") {
    const std::string body = page_head("Locked Folder", "A private area for sensitive photos") +
                             fmt::format(R"(<div class="empty-state">{}<h2>Locked folder</h2><p>The locked folder is not available in this build.</p></div>)", icon("lock", 48));
    return HttpResponse::html(200, shell_for(*this, db_, user, "locked", "Locked Folder", body, request));
  }

  // ---- utilities / settings ---------------------------------------------
  if (method == "GET" && path == "/utilities") {
    const auto duplicates = db_.duplicate_assets(user.id);
    const Stats stats = db_.stats(user.id);
    std::string body = page_head("Utilities", "Maintenance tools for your library");
    body += fmt::format(R"(<div class="cards"><div class="card"><div class="stat">{}</div><h3>Assets</h3><p>{}</p></div><div class="card"><div class="stat">{}</div><h3>Storage used</h3><p>{}</p></div><div class="card"><div class="stat">{}</div><h3>Duplicates</h3><p>same checksum</p></div><div class="card"><div class="stat">{}</div><h3>In trash</h3><p>{} day retention</p></div></div>)",
                      human_count(stats.assets), human_size(stats.bytes), human_size(stats.bytes), human_size(stats.bytes), duplicates.size(), stats.trashed, config_.trash_retention_days);
    if (!duplicates.empty()) {
      body += R"(<h2 class="section-title">Duplicate photos</h2>)" + asset_grid(duplicates);
    }
    body += fmt::format(R"(<div class="card" style="margin-top:18px"><h3>Find & remove duplicates</h3><p>Removes every asset whose checksum already exists in your library.</p><form method="post" action="/admin/dedupe" hx-post="/admin/dedupe"><button class="btn danger" type="submit">Remove duplicates</button></form></div>)");
    return HttpResponse::html(200, shell_for(*this, db_, user, "utilities", "Utilities", body, request));
  }
  if (method == "GET" && path == "/settings") {
    std::string body = page_head("Settings", "Account and instance preferences");
    body += fmt::format(R"(<div class="cards"><div class="card"><h3>Account</h3><p>{} · {}</p><form method="post" action="/settings" hx-post="/settings"><div class="field"><label>Display name</label><input name="name" value="{}"></div><div class="field"><label>New password</label><input type="password" name="password" placeholder="Leave empty to keep current"></div><button class="btn primary" type="submit">Save</button></form></div><div class="card"><h3>Appearance</h3><p>Theme is stored in your browser.</p><button class="btn" type="button" data-theme-toggle>Toggle theme</button></div><div class="card"><h3>Instance</h3><p>{} · {}</p><p>Workers: {}</p></div></div>)",
                      html_escape(user.email), html_escape(user.name), html_escape(user.name), html_escape(config_.instance_name), config_.base_url, config_.worker_threads);
    return HttpResponse::html(200, shell_for(*this, db_, user, "", "Settings", body, request));
  }
  if (method == "POST" && path == "/settings") {
    const auto form = parse_form(request.body);
    User updated = user;
    if (const auto name = form.find("name"); name != form.end() && !trim(name->second).empty()) {
      updated.name = trim(name->second);
    }
    if (const auto password = form.find("password"); password != form.end() && !password->second.empty()) {
      updated.password_hash = hash_password(password->second);
    }
    (void)db_.put_user(updated);
    return redirect_for(request, "/settings");
  }

  // ---- admin -------------------------------------------------------------
  if (method == "GET" && path == "/admin" && user.is_admin()) {
    const auto users = db_.users();
    std::string rows;
    for (const auto& account : users) {
      const auto stats = db_.stats(account.id);
      rows += fmt::format(R"(<tr><td>{}</td><td>{}</td><td>{}</td><td>{}</td><td>{}</td></tr>)", html_escape(account.email), html_escape(account.name), account.is_admin() ? "Admin" : "User", human_count(stats.assets), human_size(stats.bytes));
    }
    const auto activities = db_.all_activities(20);
    std::string activity_rows;
    for (const auto& activity : activities) {
      activity_rows += fmt::format(R"(<tr><td>{}</td><td>{}</td><td>{}</td></tr>)", format_compact_date(activity.created_at), html_escape(activity.action), html_escape(activity.detail));
    }
    std::string body = page_head("Administration", "Instance overview and user management");
    body += fmt::format(R"(<div class="cards"><div class="card"><div class="stat">{}</div><h3>Users</h3></div><div class="card"><div class="stat">{}</div><h3>Uploads</h3></div><div class="card"><div class="stat">{}</div><h3>Thumbnails</h3></div><div class="card"><div class="stat">{}</div><h3>Errors</h3></div></div>)",
                        users.size(), jobs_.uploads.load(), jobs_.thumbnails.load(), jobs_.errors.load());
    body += fmt::format(R"(<h2 class="section-title">Users</h2><div class="card"><table class="table"><thead><tr><th>Email</th><th>Name</th><th>Role</th><th>Assets</th><th>Storage</th></tr></thead><tbody>{}</tbody></table></div>)", rows);
    body += R"(<h2 class="section-title">Create user</h2><div class="card"><form method="post" action="/admin/users" hx-post="/admin/users"><div class="field"><label>Email</label><input type="email" name="email" required></div><div class="field"><label>Name</label><input name="name" required></div><div class="field"><label>Password</label><input type="password" name="password" required></div><div class="field"><label><input type="checkbox" name="admin" value="1"> Administrator</label></div><button class="btn primary" type="submit">Create user</button></form></div>)";
    body += fmt::format(R"(<h2 class="section-title">Recent activity</h2><div class="card"><table class="table"><thead><tr><th>When</th><th>Action</th><th>Detail</th></tr></thead><tbody>{}</tbody></table></div>)", activity_rows);
    return HttpResponse::html(200, shell_for(*this, db_, user, "admin", "Administration", body, request));
  }
  if (method == "POST" && path == "/admin/users" && user.is_admin()) {
    const auto form = parse_form(request.body);
    const auto email = form.find("email");
    const auto password = form.find("password");
    if (email == form.end() || password == form.end()) {
      return HttpResponse::text(400, "email and password required\n");
    }
    if (db_.user_by_email(email->second).has_value()) {
      return redirect_for(request, "/admin");
    }
    User created;
    created.id = random_uuid();
    created.email = email->second;
    created.name = form.count("name") != 0 ? form.at("name") : email->second;
    created.password_hash = hash_password(password->second);
    if (form.count("admin") != 0) {
      created.flags = static_cast<std::uint8_t>(1U << k_user_admin);
    }
    created.created_at = now_ms();
    (void)db_.put_user(created);
    return redirect_for(request, "/admin");
  }
  if (method == "POST" && path == "/admin/trash/empty") {
    const std::int64_t threshold = now_ms() - (user.is_admin() ? 0 : config_.trash_retention_days * 86'400'000LL);
    for (const auto& asset : db_.all_assets(user.id)) {
      if (!asset.trashed() || asset.updated_at > threshold) {
        continue;
      }
      (void)db_.remove_asset(asset);
      std::error_code ignored;
      std::filesystem::remove(asset.original_path, ignored);
      if (!asset.thumbnail_path.empty()) {
        std::filesystem::remove(asset.thumbnail_path, ignored);
      }
      if (!asset.preview_path.empty()) {
        std::filesystem::remove(asset.preview_path, ignored);
      }
    }
    return redirect_for(request, "/trash");
  }
  if (method == "POST" && path == "/admin/dedupe") {
    for (const auto& asset : db_.duplicate_assets(user.id)) {
      (void)db_.remove_asset(asset);
      std::error_code ignored;
      std::filesystem::remove(asset.original_path, ignored);
      if (!asset.thumbnail_path.empty()) {
        std::filesystem::remove(asset.thumbnail_path, ignored);
      }
      if (!asset.preview_path.empty()) {
        std::filesystem::remove(asset.preview_path, ignored);
      }
    }
    return redirect_for(request, "/utilities");
  }

  return HttpResponse::html(404, render_error_page(*this, db_, user, request, 404, fmt::format("No route for {} {}", method, path)));
}

} // namespace hyperpix
