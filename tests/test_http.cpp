#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include <webp/encode.h>

#include <kiwaii/http/multipart.hpp>

#include "app.hpp"
#include "file_io.hpp"
#include "library.hpp"
#include "test_fixtures.hpp"

using hyperpix::App;
using hyperpix::Asset;
using hyperpix::HttpRequest;
using hyperpix::HttpResponse;

namespace {

HttpResponse dispatch_route(App& app, const HttpRequest& request) { return app.dispatch(request); }

/// The `cursor` query value of the first timeline sentinel in an HTML page, or
/// an empty string when the response has no sentinel (the last page).
std::string sentinel_cursor(const std::string& html, std::string_view view = "active") {
  const std::string marker = "hx-get=\"/photos/timeline?view=" + std::string{view} + "&cursor=";
  const auto start = html.find(marker);
  if (start == std::string::npos) {
    return {};
  }
  const auto from = start + marker.size();
  const auto end = html.find('"', from);
  return end == std::string::npos ? std::string{} : html.substr(from, end - from);
}

/// The asset ids of every rendered timeline tile, in document order.
std::vector<std::string> tile_ids(const std::string& html) {
  std::vector<std::string> ids;
  const std::string marker = "data-asset-id=\"";
  std::size_t pos = 0;
  while ((pos = html.find(marker, pos)) != std::string::npos) {
    const auto from = pos + marker.size();
    const auto end = html.find('"', from);
    if (end == std::string::npos) {
      break;
    }
    ids.push_back(html.substr(from, end - from));
    pos = end;
  }
  return ids;
}

} // namespace

TEST_CASE("http: API login is reachable without a session") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "api@test.local", false, "hunter2");
  App app(config, *db);

  const auto response = dispatch_route(app, hyperpix::test::make_request(
                                                "POST", "/api/auth/login", "email=api%40test.local&password=hunter2"));
  CHECK(response.status == 200);
  CHECK(response.body.find("accessToken") != std::string::npos);
}

TEST_CASE("http: authentication gate for pages and API") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "user@test.local");
  App app(config, *db);

  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/photos"));
  CHECK(page.status == 303);
  CHECK(hyperpix::test::header_of(page, "location").value_or("") == "/auth/login?next=%2Fphotos");

  const auto api = dispatch_route(app, hyperpix::test::make_request("GET", "/api/assets"));
  CHECK(api.status == 401);
}

TEST_CASE("http: unauthenticated visitors get a login-first page and no media") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "secret.jpg", 1'700'000'000'000,
                                                hyperpix::AssetKind::Image, true);
  App app(config, *db);

  // The root is a real login page, not a redirect.
  const auto root = dispatch_route(app, hyperpix::test::make_request("GET", "/"));
  REQUIRE(root.status == 200);
  CHECK(root.body.find("action=\"/auth/login\"") != std::string::npos);
  CHECK(root.body.find("name=\"password\"") != std::string::npos);

  // Pages redirect to the login page and remember where to go back.
  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/photos/" + asset.id));
  CHECK(page.status == 303);
  CHECK(hyperpix::test::header_of(page, "location").value_or("") == "/auth/login?next=%2Fphotos%2F" + asset.id);

  // No non-shared media or library API is reachable without a session.
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/assets")).status == 401);
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/assets/" + asset.id)).status == 401);
  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/thumbnail")).status == 401);
  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/preview")).status == 401);
  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/original")).status == 401);
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/server-stats")).status == 401);
}

TEST_CASE("http: login honors a local next target and rejects external ones") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "user@test.local", false, "secret");
  App app(config, *db);

  const auto redirect_in = dispatch_route(app, hyperpix::test::make_request("POST", "/auth/login", "email=user%40test.local&password=secret&next=%2Ffavorites"));
  CHECK(redirect_in.status == 303);
  CHECK(hyperpix::test::header_of(redirect_in, "location").value_or("") == "/favorites");

  const auto redirect_out = dispatch_route(app, hyperpix::test::make_request("POST", "/auth/login", "email=user%40test.local&password=secret&next=%2F%2Fevil.example"));
  CHECK(redirect_out.status == 303);
  CHECK(hyperpix::test::header_of(redirect_out, "location").value_or("") == "/photos");

  // a backslash is normalized to '/' by browsers: reject it too
  const auto redirect_backslash = dispatch_route(app, hyperpix::test::make_request(
                                                            "POST", "/auth/login",
                                                            "email=user%40test.local&password=secret&next=%2F%5Cevil.example"));
  CHECK(redirect_backslash.status == 303);
  CHECK(hyperpix::test::header_of(redirect_backslash, "location").value_or("") == "/photos");
}

TEST_CASE("http: non-inline content types are forced to a download") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  auto svg = hyperpix::test::make_asset(config, *db, user.id, "evil.svg", 1'700'000'000'000);
  svg.mime_type = "image/svg+xml";
  REQUIRE(db->put_asset(svg, svg).has_value());
  auto html = hyperpix::test::make_asset(config, *db, user.id, "evil.html", 1'700'000'001'000);
  html.mime_type = "text/html";
  REQUIRE(db->put_asset(html, html).has_value());
  const auto jpeg = hyperpix::test::make_asset(config, *db, user.id, "ok.jpg", 1'700'000'002'000);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto svg_media = app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + svg.id + "/original", {}, token));
  CHECK(svg_media.ok);
  CHECK(svg_media.mime == "application/octet-stream");
  CHECK(svg_media.disposition.rfind("attachment", 0) == 0);
  const auto html_media = app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + html.id + "/original", {}, token));
  CHECK(html_media.mime == "application/octet-stream");
  // a real image is still served inline
  const auto jpeg_media = app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + jpeg.id + "/original", {}, token));
  CHECK(jpeg_media.mime == "image/jpeg");
  CHECK(jpeg_media.disposition.empty());
}

TEST_CASE("http: repeated failed logins are throttled") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "throttle@test.local", false, "secret");
  App app(config, *db);

  for (std::int32_t i = 0; i < 8; i += 1) {
    const auto failed = dispatch_route(app, hyperpix::test::make_request(
                                                 "POST", "/auth/login", "email=throttle%40test.local&password=wrong"));
    CHECK(failed.status == 401);
  }
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                   "POST", "/auth/login", "email=throttle%40test.local&password=wrong")).status == 429);
  // locked for the cooldown even with the right password
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                   "POST", "/auth/login", "email=throttle%40test.local&password=secret")).status == 429);
}

TEST_CASE("http: login sets an HttpOnly session cookie and authorizes pages") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "user@test.local", false, "secret");
  App app(config, *db);

  const auto login = dispatch_route(
      app, hyperpix::test::make_request("POST", "/auth/login", "email=user%40test.local&password=secret"));
  REQUIRE(login.status == 303);
  const auto cookie = hyperpix::test::header_of(login, "set-cookie");
  REQUIRE(cookie.has_value());
  CHECK(cookie->find("hyperpix_session=") != std::string::npos);
  CHECK(cookie->find("HttpOnly") != std::string::npos);

  const auto token = db->users().front().id;
  const auto session_token = hyperpix::test::make_session(*db, token);
  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/photos", {}, session_token));
  CHECK(page.status == 200);
  CHECK(page.body.find("upload-overlay") != std::string::npos);
}

TEST_CASE("http: uploads are written into the user's collection folder") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const std::string folder = dir.path + "/collection";
  const std::string data = dir.path + "/collector-data";
  std::filesystem::create_directories(folder);
  std::filesystem::create_directories(data);
  const auto user = hyperpix::create_user(config, *db, "collector@test.local", folder, data, false);
  REQUIRE(user.has_value());
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user->id);

  std::vector<std::uint8_t> rgb(8 * 8 * 3, 128);
  std::uint8_t* encoded = nullptr;
  const std::size_t size = WebPEncodeRGB(rgb.data(), 8, 8, 8 * 3, 80.0f, &encoded);
  REQUIRE(size > 0);
  const std::string bytes(reinterpret_cast<const char*>(encoded), size);
  WebPFree(encoded);

  const std::string boundary = "hyperpixcollection";
  kiwaii::http::MultipartPart part;
  part.headers.set("content-disposition", "form-data; name=\"file\"; filename=\"holiday.webp\"");
  part.headers.set("content-type", "image/webp");
  part.data = bytes;
  std::vector<kiwaii::http::MultipartPart> parts;
  parts.push_back(std::move(part));
  auto request = hyperpix::test::make_request("POST", "/api/assets",
                                              kiwaii::http::build_multipart_body(boundary, parts), token);
  request.headers.emplace_back("content-type", "multipart/form-data; boundary=" + boundary);
  request.headers.emplace_back("accept", "application/json");
  const auto response = dispatch_route(app, request);
  REQUIRE(response.status == 200);

  const auto marker = response.body.find("\"id\":\"");
  REQUIRE(marker != std::string::npos);
  const std::string asset_id = response.body.substr(marker + 6, 36);
  const auto asset = db->asset(asset_id);
  REQUIRE(asset.has_value());
  CHECK(asset->owner_id == user->id);
  CHECK(asset->original_path.rfind(folder, 0) == 0); // stored in the user's collection
  CHECK(std::filesystem::exists(asset->original_path));
  CHECK(asset->original_name == "holiday.webp");
}

TEST_CASE("http: an account without a password cannot log in until one is set") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const std::string media = dir.path + "/new-media";
  const std::string data = dir.path + "/new-data";
  std::filesystem::create_directories(media);
  std::filesystem::create_directories(data);
  const auto created = hyperpix::create_user(config, *db, "new@test.local", media, data, false);
  REQUIRE(created.has_value());
  CHECK(created->password_pending());
  App app(config, *db);

  // No password is set: the login form is rejected and nothing redirects to a
  // first-login setup page.
  const auto login =
      dispatch_route(app, hyperpix::test::make_request("POST", "/auth/login", "email=new%40test.local&password=whatever"));
  CHECK(login.status == 401);
  CHECK(login.body.find("Incorrect email or password") != std::string::npos);
  CHECK_FALSE(hyperpix::test::header_of(login, "location").has_value());

  // The former welcome route no longer exists.
  const auto welcome =
      dispatch_route(app, hyperpix::test::make_request("GET", "/auth/welcome?email=new%40test.local"));
  CHECK(welcome.status == 303);
  CHECK(hyperpix::test::header_of(welcome, "location").value_or("").rfind("/auth/login", 0) == 0);

  // The same is true for the JSON API.
  const auto api = dispatch_route(app, hyperpix::test::make_request(
                                            "POST", "/api/auth/login", R"({"email":"new@test.local","password":"whatever"})"));
  CHECK(api.status == 401);

  // An operator defines the password: the account can now log in.
  REQUIRE(hyperpix::set_user_password(*db, "new@test.local", "abcdef").has_value());
  CHECK_FALSE(db->user_by_email("new@test.local")->password_pending());
  const auto relogin =
      dispatch_route(app, hyperpix::test::make_request("POST", "/auth/login", "email=new%40test.local&password=abcdef"));
  CHECK(relogin.status == 303);
  CHECK(hyperpix::test::header_of(relogin, "location").value_or("") == "/photos");
  CHECK(hyperpix::test::header_of(relogin, "set-cookie").has_value());
}

TEST_CASE("http: changing the password switches the working credential") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::test::make_user(*db, "rotate@test.local", false, "old-secret");
  App app(config, *db);

  // The initial credential signs in.
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/auth/login", "email=rotate%40test.local&password=old-secret"))
            .status == 303);

  // After the change the old password is rejected and the new one accepted.
  REQUIRE(hyperpix::set_user_password(*db, "rotate@test.local", "new-secret").has_value());
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/auth/login", "email=rotate%40test.local&password=old-secret"))
            .status == 401);
  const auto login = dispatch_route(app, hyperpix::test::make_request(
                                               "POST", "/auth/login", "email=rotate%40test.local&password=new-secret"));
  CHECK(login.status == 303);
  CHECK(hyperpix::test::header_of(login, "location").value_or("") == "/photos");
  CHECK(hyperpix::test::header_of(login, "set-cookie").has_value());

  // The JSON API agrees: the rotated credential is the only one accepted.
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/api/auth/login", "email=rotate%40test.local&password=old-secret"))
            .status == 401);
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/api/auth/login", "email=rotate%40test.local&password=new-secret"))
            .status == 200);
}

TEST_CASE("http: the settings page changes the account password") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "settings@test.local", false, "initial1");
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  // Submitting a new password rotates the credential.
  const auto saved = dispatch_route(app, hyperpix::test::make_request(
                                               "POST", "/settings", "name=settings%40test.local&password=updated1", token));
  CHECK(saved.status == 303);
  CHECK(hyperpix::test::header_of(saved, "location").value_or("") == "/settings");
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/auth/login", "email=settings%40test.local&password=initial1"))
            .status == 401);
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/auth/login", "email=settings%40test.local&password=updated1"))
            .status == 303);

  // An empty password field keeps the current password.
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/settings", "name=settings%40test.local&password=", token))
            .status == 303);
  CHECK(dispatch_route(app, hyperpix::test::make_request(
                                  "POST", "/auth/login", "email=settings%40test.local&password=updated1"))
            .status == 303);
}

TEST_CASE("http: map markers and manual location editing") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  auto geotagged = hyperpix::test::make_asset(config, *db, user.id, "paris.jpg", 1'700'000'000'000,
                                              hyperpix::AssetKind::Image, true);
  geotagged.exif.latitude = 48.8566;
  geotagged.exif.longitude = 2.3522;
  geotagged.exif.city = "Paris";
  geotagged.exif.country = "France";
  REQUIRE(db->put_asset(geotagged, geotagged).has_value());
  const auto plain = hyperpix::test::make_asset(config, *db, user.id, "nognss.jpg", 1'700'000'001'000,
                                                hyperpix::AssetKind::Image, true);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  // markers endpoint: only geotagged assets, and not without a session
  const auto markers = dispatch_route(app, hyperpix::test::make_request("GET", "/api/map/markers", {}, token));
  REQUIRE(markers.status == 200);
  CHECK(markers.body.find(geotagged.id) != std::string::npos);
  CHECK(markers.body.find("48.856600") != std::string::npos);
  CHECK(markers.body.find("Paris") != std::string::npos);
  CHECK(markers.body.find(plain.id) == std::string::npos);
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/map/markers")).status == 401);

  // the map page ships the Leaflet container + marker data
  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/map", {}, token));
  REQUIRE(page.status == 200);
  CHECK(page.body.find("id=\"map\"") != std::string::npos);
  CHECK(page.body.find("id=\"map-data\"") != std::string::npos);
  CHECK(page.body.find(geotagged.id) != std::string::npos);

  // the location editor modal
  const auto modal = dispatch_route(app, hyperpix::test::make_request("GET", "/assets/" + plain.id + "/location", {}, token));
  REQUIRE(modal.status == 200);
  CHECK(modal.body.find("location-picker") != std::string::npos);
  CHECK(modal.body.find("hx-post=\"/assets/" + plain.id + "/location\"") != std::string::npos);

  // manual location edit, validation and removal
  const auto set = dispatch_route(app, hyperpix::test::make_request(
                                             "POST", "/assets/" + plain.id + "/location",
                                             "lat=40.4168&lon=-3.7038&city=Madrid&country=Spain", token));
  CHECK(set.status == 303);
  const auto updated = db->asset(plain.id);
  REQUIRE(updated.has_value());
  CHECK(updated->exif.latitude == doctest::Approx(40.4168));
  CHECK(updated->exif.longitude == doctest::Approx(-3.7038));
  CHECK(updated->exif.city == "Madrid");
  CHECK(dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + plain.id + "/location",
                                                         "lat=999&lon=0", token)).status == 400);
  CHECK(dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + plain.id + "/location", "clear=1", token)).status == 303);
  CHECK(db->asset(plain.id)->exif.latitude == 0.0);
  CHECK(db->asset(plain.id)->exif.city.empty());
}

TEST_CASE("http: another user's assets are not reachable (IDOR)") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto alice = hyperpix::test::make_user(*db, "alice@test.local");
  const auto bob = hyperpix::test::make_user(*db, "bob@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, alice.id, "private.jpg", 1'700'000'000'000,
                                                hyperpix::AssetKind::Image, true);
  App app(config, *db);
  const auto bob_token = hyperpix::test::make_session(*db, bob.id);
  const auto alice_token = hyperpix::test::make_session(*db, alice.id);

  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/assets/" + asset.id, {}, bob_token)).status == 404);
  CHECK_FALSE(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/thumbnail", {}, bob_token)).ok);
  CHECK_FALSE(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/original", {}, bob_token)).ok);
  CHECK(dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + asset.id + "/trash", {}, bob_token)).status == 404);

  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/api/assets/" + asset.id, {}, alice_token)).status == 200);
  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/assets/" + asset.id + "/thumbnail", {}, alice_token)).ok);
}

TEST_CASE("http: the album 'Add photos' dialog is reachable and lists assets") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto other = hyperpix::test::make_user(*db, "other@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "add-me.jpg", 1'700'000'000'000);
  hyperpix::Album album;
  album.id = hyperpix::random_uuid();
  album.owner_id = user.id;
  album.name = "Album";
  album.created_at = hyperpix::now_ms();
  album.updated_at = album.created_at;
  REQUIRE(db->put_album(album).has_value());
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);
  const auto other_token = hyperpix::test::make_session(*db, other.id);

  // Regression: this used to be swallowed by the generic /albums/{id} route (404).
  const auto modal = dispatch_route(app, hyperpix::test::make_request("GET", "/albums/" + album.id + "/add", {}, token));
  REQUIRE(modal.status == 200);
  CHECK(modal.body.find("name=\"asset_id\"") != std::string::npos);
  CHECK(modal.body.find(asset.id) != std::string::npos);
  CHECK(modal.body.find("action=\"/albums/" + album.id + "/add\"") != std::string::npos);

  // The album detail page still resolves.
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/albums/" + album.id, {}, token)).status == 200);
  // A non-owner cannot open the dialog.
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/albums/" + album.id + "/add", {}, other_token)).status == 404);
}

TEST_CASE("http: WebP upload produces a JPEG thumbnail") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  std::vector<std::uint8_t> rgb(8 * 8 * 3, 128);
  for (std::uint64_t i = 0; i < rgb.size(); i += 1) {
    rgb[i] = static_cast<std::uint8_t>((i * 11) % 256);
  }
  std::uint8_t* encoded = nullptr;
  const std::size_t size = WebPEncodeRGB(rgb.data(), 8, 8, 8 * 3, 80.0f, &encoded);
  REQUIRE(size > 0);
  const std::string webp(reinterpret_cast<const char*>(encoded), size);
  WebPFree(encoded);

  const std::string boundary = "hyperpixwebp";
  kiwaii::http::MultipartPart part;
  part.headers.set("content-disposition", "form-data; name=\"file\"; filename=\"sample.webp\"");
  part.headers.set("content-type", "image/webp");
  part.data = webp;
  std::vector<kiwaii::http::MultipartPart> parts;
  parts.push_back(std::move(part));
  const std::string body = kiwaii::http::build_multipart_body(boundary, parts);

  auto request = hyperpix::test::make_request("POST", "/api/assets", body, token);
  request.headers.emplace_back("content-type", "multipart/form-data; boundary=" + boundary);
  request.headers.emplace_back("accept", "application/json");
  const auto response = dispatch_route(app, request);
  REQUIRE(response.status == 200);

  const auto marker = response.body.find("\"id\":\"");
  REQUIRE(marker != std::string::npos);
  const std::string asset_id = response.body.substr(marker + 6, 36);
  const auto asset = db->asset(asset_id);
  REQUIRE(asset.has_value());
  CHECK(asset->width == 8);
  CHECK(asset->height == 8);
  CHECK_FALSE(asset->thumbnail_path.empty());
  CHECK_FALSE(asset->preview_path.empty());

  // the generated thumbnail is a real WebP on disk
  const auto thumbnail = hyperpix::read_file(asset->thumbnail_path);
  REQUIRE(thumbnail.has_value());
  REQUIRE(thumbnail->size() >= 12);
  CHECK(thumbnail->compare(0, 4, "RIFF") == 0);
  CHECK(thumbnail->compare(8, 4, "WEBP") == 0);
}

TEST_CASE("http: album add keeps every repeated asset_id") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto first = hyperpix::test::make_asset(config, *db, user.id, "1.jpg", 1'700'000'000'000);
  const auto second = hyperpix::test::make_asset(config, *db, user.id, "2.jpg", 1'700'000'001'000);
  hyperpix::Album album;
  album.id = hyperpix::random_uuid();
  album.owner_id = user.id;
  album.name = "Album";
  album.created_at = hyperpix::now_ms();
  album.updated_at = album.created_at;
  REQUIRE(db->put_album(album).has_value());
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const std::string body = "asset_id=" + first.id + "&asset_id=" + second.id;
  const auto response = dispatch_route(app, hyperpix::test::make_request("POST", "/albums/" + album.id + "/add", body, token));
  CHECK(response.status == 303);
  CHECK(db->album_assets(album.id).size() == 2); // would be 1 before the parse_pairs fix
}

TEST_CASE("http: public shared links serve pages and media without a session") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "shared.jpg", 1'700'000'000'000,
                                                hyperpix::AssetKind::Image, true);
  hyperpix::Album album;
  album.id = hyperpix::random_uuid();
  album.owner_id = user.id;
  album.name = "Shared album";
  album.created_at = hyperpix::now_ms();
  album.updated_at = album.created_at;
  REQUIRE(db->put_album(album).has_value());
  REQUIRE(db->add_to_album(album.id, asset.id).has_value());
  hyperpix::SharedLink share;
  share.id = hyperpix::random_uuid();
  share.key = hyperpix::random_hex(8);
  share.owner_id = user.id;
  share.target_id = album.id;
  share.type = hyperpix::ShareType::Album;
  share.created_at = hyperpix::now_ms();
  REQUIRE(db->put_share(share).has_value());
  App app(config, *db);

  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/share/" + share.key));
  REQUIRE(page.status == 200);
  CHECK(page.body.find("/api/share/" + share.key + "/thumbnail/" + asset.id) != std::string::npos);
  CHECK(page.body.find("/api/assets/" + asset.id) == std::string::npos); // no auth-only URLs

  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/share/" + share.key + "/thumbnail/" + asset.id)).ok);
  CHECK(app.resolve_media(hyperpix::test::make_request("GET", "/api/share/" + share.key + "/original/" + asset.id)).ok);
  CHECK_FALSE(app.resolve_media(hyperpix::test::make_request("GET", "/api/share/does-not-exist/thumbnail/" + asset.id)).ok);
}

TEST_CASE("http: a single asset can be shared through a public link") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "single.jpg", 1'700'000'000'000,
                                                hyperpix::AssetKind::Image, true);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto dialog = dispatch_route(app, hyperpix::test::make_request("GET", "/sharing/new?asset=" + asset.id, {}, token));
  REQUIRE(dialog.status == 200);
  CHECK(dialog.body.find("name=\"target_type\" value=\"asset\"") != std::string::npos);
  CHECK(dialog.body.find("name=\"target_id\" value=\"" + asset.id + "\"") != std::string::npos);

  const std::string body = "target_type=asset&target_id=" + asset.id + "&expires_days=7";
  const auto created = dispatch_route(app, hyperpix::test::make_request("POST", "/sharing/links", body, token));
  CHECK(created.status == 303);
  const auto shares = db->shares(user.id);
  REQUIRE(shares.size() == 1);
  CHECK(shares.front().type == hyperpix::ShareType::Asset);
  CHECK(shares.front().expires_at > hyperpix::now_ms());

  const auto public_page = dispatch_route(app, hyperpix::test::make_request("GET", "/share/" + shares.front().key));
  REQUIRE(public_page.status == 200);
  CHECK(public_page.body.find("/api/share/" + shares.front().key + "/preview/" + asset.id) != std::string::npos);
}

TEST_CASE("http: albums can be shared from the album page dialog") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "a.jpg", 1'700'000'000'000,
                                                hyperpix::AssetKind::Image, true);
  hyperpix::Album album;
  album.id = hyperpix::random_uuid();
  album.owner_id = user.id;
  album.name = "Holidays";
  album.created_at = hyperpix::now_ms();
  album.updated_at = album.created_at;
  REQUIRE(db->put_album(album).has_value());
  REQUIRE(db->add_to_album(album.id, asset.id).has_value());
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/sharing/new?album=" + album.id, {}, token)).status == 200);
  const std::string body = "target_type=album&target_id=" + album.id;
  CHECK(dispatch_route(app, hyperpix::test::make_request("POST", "/sharing/links", body, token)).status == 303);
  const auto shares = db->shares(user.id);
  REQUIRE(shares.size() == 1);
  CHECK(shares.front().type == hyperpix::ShareType::Album);
  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/share/" + shares.front().key)).status == 200);
}

TEST_CASE("http: a user cannot share another user's asset") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto alice = hyperpix::test::make_user(*db, "alice@test.local");
  const auto bob = hyperpix::test::make_user(*db, "bob@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, alice.id, "private.jpg");
  App app(config, *db);
  const auto bob_token = hyperpix::test::make_session(*db, bob.id);

  CHECK(dispatch_route(app, hyperpix::test::make_request("GET", "/sharing/new?asset=" + asset.id, {}, bob_token)).status == 404);
  const std::string body = "target_type=asset&target_id=" + asset.id;
  CHECK(dispatch_route(app, hyperpix::test::make_request("POST", "/sharing/links", body, bob_token)).status == 404);
  CHECK(db->shares(bob.id).empty());
}

TEST_CASE("http: permanent delete removes a trashed asset and returns to trash") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id, "gone.jpg");
  hyperpix::Asset trashed = asset;
  trashed.set_flag(hyperpix::k_asset_trashed, true);
  REQUIRE(db->put_asset(trashed, asset).has_value());
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto response =
      dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + asset.id + "/delete", "back=viewer", token));
  CHECK(response.status == 303);
  CHECK(hyperpix::test::header_of(response, "location").value_or("") == "/trash");
  CHECK_FALSE(db->asset(asset.id).has_value());
}

TEST_CASE("http: HTMX requests receive HX-Redirect instead of a 3xx") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  auto request = hyperpix::test::make_request("POST", "/assets/" + asset.id + "/favorite", "back=viewer", token);
  request.headers.emplace_back("hx-request", "true");
  const auto htmx = dispatch_route(app, request);
  CHECK(htmx.status == 200);
  CHECK(hyperpix::test::header_of(htmx, "hx-redirect").value_or("") == "/photos/" + asset.id);

  // A plain form post still gets a normal redirect.
  const auto plain = dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + asset.id + "/archive", "back=viewer", token));
  CHECK(plain.status == 303);
  CHECK(hyperpix::test::header_of(plain, "location").value_or("") == "/photos/" + asset.id);
}

TEST_CASE("http: the timeline HTMX endpoint returns a fragment without the wrapper") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  for (std::int32_t i = 0; i < 3; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "p" + std::to_string(i) + ".jpg", 1'700'000'000'000 - i * 1000);
  }
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);
  const auto fragment = dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline", {}, token));
  REQUIRE(fragment.status == 200);
  CHECK(fragment.body.find("timeline-group") != std::string::npos);
  CHECK(fragment.body.find("id=\"timeline\"") == std::string::npos); // no wrapper for hx-swap=outerHTML
}

TEST_CASE("http: infinite scroll walks every timeline page without duplicates") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "scroll@test.local");
  constexpr std::int64_t base = 1'700'000'000'000;
  constexpr std::int32_t total = 61; // one full page (60) plus a partial one
  for (std::int32_t i = 0; i < total; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "p" + std::to_string(i) + ".jpg", base - i * 1000);
  }
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  std::set<std::string> seen;
  std::string cursor;
  std::size_t pages = 0;
  for (;;) {
    const std::string path =
        cursor.empty() ? "/photos" : "/photos/timeline?view=active&cursor=" + cursor;
    const auto response = dispatch_route(app, hyperpix::test::make_request("GET", path, {}, token));
    REQUIRE(response.status == 200);
    const auto ids = tile_ids(response.body);
    CHECK_FALSE(ids.empty());
    for (const auto& id : ids) {
      CHECK(seen.insert(id).second); // never a duplicate across pages
    }
    pages += 1;
    cursor = sentinel_cursor(response.body);
    if (cursor.empty()) {
      break;
    }
    REQUIRE(pages < 10); // guard against a cursor that loops forever
  }
  CHECK(pages == 2);
  CHECK(seen.size() == total);
  CHECK(seen.size() == db->stats(user.id).assets);
}

TEST_CASE("http: a day cut short by a page boundary keeps its true count") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "counts@test.local");
  constexpr std::int64_t base = 1'700'000'000'000;
  constexpr std::int32_t total = 61;
  for (std::int32_t i = 0; i < total; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "p" + std::to_string(i) + ".jpg", base - i * 1000);
  }
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto first = dispatch_route(app, hyperpix::test::make_request("GET", "/photos", {}, token));
  REQUIRE(first.status == 200);
  // All 61 photos share one UTC day, so the first page already shows the whole
  // day's count even though only 60 tiles fit.
  CHECK(first.body.find("<span data-count=\"61\">61</span>") != std::string::npos);

  const auto cursor = sentinel_cursor(first.body);
  REQUIRE_FALSE(cursor.empty());
  const auto second =
      dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline?view=active&cursor=" + cursor, {}, token));
  REQUIRE(second.status == 200);
  // The next page continues the same day: tiles only, no repeated date header,
  // and no client-side merge step.
  CHECK(second.body.find("<div class=\"timeline-date\">") == std::string::npos);
  CHECK(second.body.find("data-asset-id=") != std::string::npos);
  CHECK(sentinel_cursor(second.body).empty());
}

TEST_CASE("http: a page that opens a new day appends its section out of band") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "days@test.local");
  constexpr std::int64_t k_day_ms = 86'400'000;
  constexpr std::int64_t base = 1'700'000'000'000;
  for (std::int32_t i = 0; i < 60; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "a" + std::to_string(i) + ".jpg", base - i * 1000);
  }
  hyperpix::test::make_asset(config, *db, user.id, "b0.jpg", base - k_day_ms);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto first = dispatch_route(app, hyperpix::test::make_request("GET", "/photos", {}, token));
  REQUIRE(first.status == 200);
  CHECK(first.body.find("<span data-count=\"60\">60</span>") != std::string::npos);

  const auto cursor = sentinel_cursor(first.body);
  REQUIRE_FALSE(cursor.empty());
  const auto second =
      dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline?view=active&cursor=" + cursor, {}, token));
  REQUIRE(second.status == 200);
  // The next photo is a new day: its section is appended to #timeline out of
  // band while the in-band swap clears the old sentinel.
  CHECK(second.body.find("hx-swap-oob=\"beforeend:#timeline\"") != std::string::npos);
  CHECK(second.body.find("<div class=\"timeline-date\">") != std::string::npos);
}

TEST_CASE("http: the timeline endpoint paginates the requested view") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "views@test.local");
  constexpr std::int64_t base = 1'700'000'000'000;

  // More favorites than one page, so the favorites view has a sentinel too.
  for (std::int32_t i = 0; i < 61; i += 1) {
    auto favorite = hyperpix::test::make_asset(config, *db, user.id, "fav" + std::to_string(i) + ".jpg", base - i * 1000);
    favorite.flags |= static_cast<std::uint8_t>(1U << hyperpix::k_asset_favorite);
    REQUIRE(db->update_asset(favorite).has_value());
  }
  auto archived = hyperpix::test::make_asset(config, *db, user.id, "arch.jpg", base - 100'000);
  archived.flags |= static_cast<std::uint8_t>(1U << hyperpix::k_asset_archived);
  REQUIRE(db->update_asset(archived).has_value());

  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  // The favorites view paginates favorites and advertises its own view.
  const auto favorites =
      dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline?view=favorites", {}, token));
  REQUIRE(favorites.status == 200);
  CHECK(tile_ids(favorites.body).size() == 60);
  CHECK(favorites.body.find("/photos/timeline?view=favorites&cursor=") != std::string::npos);

  // The archive view returns only the archived photo, and no sentinel.
  const auto archive =
      dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline?view=archive", {}, token));
  REQUIRE(archive.status == 200);
  const auto archive_ids = tile_ids(archive.body);
  REQUIRE(archive_ids.size() == 1);
  CHECK(archive_ids.front() == archived.id);
  CHECK(sentinel_cursor(archive.body, "archive").empty());

  // An unknown view falls back to the active timeline instead of erroring.
  const auto fallback =
      dispatch_route(app, hyperpix::test::make_request("GET", "/photos/timeline?view=bogus", {}, token));
  REQUIRE(fallback.status == 200);
  CHECK(tile_ids(fallback.body).size() == 60);

  // The favorites page advertises the matching view to its sentinel.
  const auto page = dispatch_route(app, hyperpix::test::make_request("GET", "/favorites", {}, token));
  REQUIRE(page.status == 200);
  CHECK(page.body.find("/photos/timeline?view=favorites") != std::string::npos);
}

TEST_CASE("http: viewer actions submitted with back=viewer return to the viewer") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "user@test.local");
  const auto asset = hyperpix::test::make_asset(config, *db, user.id);
  App app(config, *db);
  const auto token = hyperpix::test::make_session(*db, user.id);

  const auto response =
      dispatch_route(app, hyperpix::test::make_request("POST", "/assets/" + asset.id + "/favorite", "back=viewer", token));
  CHECK(response.status == 303);
  CHECK(hyperpix::test::header_of(response, "location").value_or("") == "/photos/" + asset.id);
  CHECK(db->asset(asset.id)->favorite());
}
