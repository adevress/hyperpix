#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <webp/encode.h>

#include "file_io.hpp"
#include "imaging.hpp"
#include "render.hpp"
#include "test_fixtures.hpp"

#ifndef HYPERPIX_TEST_DATA_DIR
#define HYPERPIX_TEST_DATA_DIR "test_data"
#endif

using hyperpix::Asset;
using hyperpix::AssetKind;
using hyperpix::Shell;
using hyperpix::User;

namespace {

std::string rendered_shell() {
  hyperpix::Config config;
  config.instance_name = "Hyperpix Test";
  User user;
  user.id = "user-1";
  user.email = "user@test.local";
  user.name = "Test User";
  Shell shell;
  shell.config = &config;
  shell.user = user;
  shell.title = "Photos";
  shell.theme = "dark";
  return hyperpix::shell(shell, "<div id=\"content\"></div>");
}

bool contains_unexpanded_placeholder(const std::string& html) {
  for (char index = '0'; index <= '9'; index += 1) {
    if (html.find(std::string{"{"} + index + "}") != std::string::npos) {
      return true;
    }
  }
  return false;
}

} // namespace

TEST_CASE("ui: the hidden attribute always hides the upload overlay and toast") {
  const std::string css = std::string{hyperpix::app_css()};
  CHECK(css.find("[hidden]{display:none") != std::string::npos);

  const std::string html = rendered_shell();
  CHECK(html.find("id=\"upload-overlay\"") != std::string::npos);
  CHECK(html.find("class=\"upload-overlay\" hidden") != std::string::npos);
  CHECK(html.find("id=\"toast\"") != std::string::npos);
  CHECK(html.find("class=\"toast\" hidden") != std::string::npos);
}

TEST_CASE("ui: only HTMX-uncoverable behaviour remains in app.js") {
  const std::string js = std::string{hyperpix::app_js()};
  // app.js keeps only what HTMX cannot do (modals/overlay/clipboard/viewer/theme).
  for (const std::string attribute : {"data-close-modal", "data-toggle-info", "data-close-info",
                                      "data-toggle-sidebar", "data-copy"}) {
    CHECK(js.find(attribute) != std::string::npos);
  }
  // The old hand-written navigation is gone: HTMX drives it now.
  CHECK(js.find("IntersectionObserver") == std::string::npos);
  CHECK(js.find("htmx:xhr:progress") != std::string::npos);
  // Mobile off-canvas sidebar closes on navigation.
  CHECK(js.find("sidebar-open") != std::string::npos);
  CHECK(js.find("matchMedia") != std::string::npos);
  CHECK(js.find("closeSidebar") != std::string::npos);
  // Handlers are delegated so they survive an hx-boost body swap.
  CHECK(js.find("closest('[data-toggle-sidebar]')") != std::string::npos);
  CHECK(js.find("closest('#theme-toggle, [data-theme-toggle]')") != std::string::npos);
  // Theme is persisted to a cookie the server can read back.
  CHECK(js.find("hyperpix_theme") != std::string::npos);
  CHECK(js.find("document.cookie") != std::string::npos);
  // Copy has a non-secure-context fallback (plain HTTP over a LAN/Tailscale IP).
  CHECK(js.find("isSecureContext") != std::string::npos);
  CHECK(js.find("execCommand('copy')") != std::string::npos);
}

TEST_CASE("ui: navbar uses HTMX for upload and a native details menu") {
  const std::string html = rendered_shell();
  CHECK(html.find("id=\"upload-input\"") != std::string::npos);
  CHECK(html.find("for=\"upload-input\"") != std::string::npos);
  CHECK(html.find("hx-post=\"/api/assets\"") != std::string::npos);
  CHECK(html.find("hx-encoding=\"multipart/form-data\"") != std::string::npos);
  // The user/settings menu is a native <details> element: no JavaScript at all.
  CHECK(html.find("<details class=\"avatar-menu\">") != std::string::npos);
  CHECK(html.find("<summary class=\"avatar\"") != std::string::npos);
  CHECK(html.find("href=\"/settings\"") != std::string::npos);

  hyperpix::Config config;
  hyperpix::User user;
  user.id = "u";
  user.name = "U";
  Asset asset;
  asset.id = "asset-1";
  asset.owner_id = "u";
  asset.taken_at = hyperpix::now_ms();
  const std::string viewer = hyperpix::asset_viewer(config, user, asset, "", "", false, false);
  CHECK(viewer.find("hx-get=\"/sharing/new?asset=asset-1\"") != std::string::npos);
  CHECK(viewer.find("hx-target=\"#modal-root\"") != std::string::npos);
  CHECK(viewer.find("hx-post=\"/assets/asset-1/favorite\"") != std::string::npos);
  CHECK(viewer.find("hx-get=\"/assets/asset-1/location\"") != std::string::npos);
}

TEST_CASE("ui: mobile layout lets the search bar shrink") {
  const std::string css = std::string{hyperpix::app_css()};
  // The searchbar/input and navbar must be allowed to shrink so the top bar
  // never overflows the viewport on phones; the action group must not.
  CHECK(css.find(".searchbar{flex:1 1 auto;min-width:0") != std::string::npos);
  CHECK(css.find(".searchbar input{flex:1 1 auto;min-width:0;width:100%") != std::string::npos);
  CHECK(css.find(".navbar-actions{display:flex;align-items:center;gap:8px;margin-left:auto;flex:none}") != std::string::npos);
  CHECK(css.find("min-width:0;background:var(--bg);border-bottom:1px solid var(--border)") != std::string::npos);
}

TEST_CASE("ui: map.js is always loaded and pulls Leaflet in lazily") {
  // HTMX boost replaces the body without running <head> scripts, so map.js is
  // always present and injects Leaflet only when a map/picker actually appears.
  const std::string html = rendered_shell();
  CHECK(html.find("/static/map.js") != std::string::npos);
  CHECK(html.find("leaflet.js") == std::string::npos); // injected by map.js, not in the HTML

  CHECK(hyperpix::leaflet_js().size() > 100000);
  CHECK(hyperpix::leaflet_css().size() > 5000);
  CHECK(hyperpix::markercluster_js().size() > 10000);
  CHECK(hyperpix::markercluster_css().size() > 1000);
  const std::string map_js = std::string{hyperpix::map_js()};
  CHECK(map_js.find("markerClusterGroup") != std::string::npos);
  CHECK(map_js.find("/static/leaflet.js") != std::string::npos);
  CHECK(map_js.find("/static/leaflet.markercluster.js") != std::string::npos);
  CHECK(map_js.find("location-picker") != std::string::npos);
  CHECK(map_js.find("htmx:afterSwap") != std::string::npos);
}

TEST_CASE("ui: htmx drives navigation, infinite scroll and modals") {
  const std::string html = rendered_shell();
  CHECK(html.find("src=\"/static/htmx.min.js") != std::string::npos);
  CHECK(html.find("id=\"modal-root\"") != std::string::npos);
  CHECK(html.find("hx-boost=\"true\"") != std::string::npos);

  const std::string htmx = std::string{hyperpix::htmx_js()};
  CHECK(htmx.size() > 20000);
  CHECK(htmx.find("htmx") != std::string::npos);

  std::vector<Asset> assets;
  Asset asset;
  asset.id = "asset-1";
  asset.owner_id = "u";
  asset.taken_at = hyperpix::now_ms();
  assets.push_back(asset);
  const std::string fragment = hyperpix::timeline_fragment(assets, "cursor-1", true);
  CHECK(fragment.find("hx-get=\"/photos/timeline?view=active&cursor=cursor-1\"") != std::string::npos);
  CHECK(fragment.find("hx-swap=\"outerHTML\"") != std::string::npos);
  CHECK(fragment.find("id=\"timeline\"") == std::string::npos); // no wrapper in the fragment
}

TEST_CASE("ui: the infinite-scroll sentinel lives inside the grid") {
  // The timeline scrolls inside <main id="content">, which clips the page and
  // never scrolls the window. HTMX's `revealed` trigger only polls on window
  // scroll, so it fired once and then stalled after the first batch. The
  // sentinel uses an IntersectionObserver rooted at #content, and it is the
  // last child of the grid so one `outerHTML` swap both appends the next tiles
  // into that grid and advances the sentinel -- no client script needed.
  std::vector<Asset> assets;
  Asset asset;
  asset.id = "asset-1";
  asset.owner_id = "u";
  asset.taken_at = hyperpix::now_ms();
  assets.push_back(asset);

  const std::string fragment = hyperpix::timeline_fragment(assets, "cursor-1", true);
  CHECK(fragment.find("hx-trigger=\"intersect once root:#content\"") != std::string::npos);
  CHECK(fragment.find("revealed") == std::string::npos);

  const auto grid = fragment.find("<div class=\"asset-grid\">");
  const auto sentinel = fragment.find("class=\"timeline-sentinel\"");
  const auto grid_end = fragment.find("</div></section>");
  REQUIRE(grid != std::string::npos);
  REQUIRE(sentinel != std::string::npos);
  REQUIRE(grid_end != std::string::npos);
  CHECK(grid < sentinel);
  CHECK(sentinel < grid_end);
}

TEST_CASE("ui: a page that continues the previous day omits the repeated header") {
  constexpr std::int64_t k_day_ms = 86'400'000;
  const std::int64_t first_day = 1'700'000'000'000;
  Asset a;
  a.id = "a";
  a.owner_id = "u";
  a.taken_at = first_day;
  Asset b;
  b.id = "b";
  b.owner_id = "u";
  b.taken_at = first_day + k_day_ms;

  // Same day as the previous page: tiles only, no repeated date header.
  const std::string continued =
      hyperpix::timeline_fragment({a}, "c", true, hyperpix::AssetView::Active, hyperpix::day_number(a.taken_at));
  CHECK(continued.find("<div class=\"timeline-date\">") == std::string::npos);
  CHECK(continued.find("data-asset-id=\"a\"") != std::string::npos);
  CHECK(continued.find("hx-swap-oob") == std::string::npos);

  // A new day opens its own section out of band, appended to #timeline, so the
  // in-band tiles stay in the current grid.
  const std::string fresh =
      hyperpix::timeline_fragment({b}, "c", true, hyperpix::AssetView::Active, hyperpix::day_number(a.taken_at));
  CHECK(fresh.find("hx-swap-oob=\"beforeend:#timeline\"") != std::string::npos);
  CHECK(fresh.find("<div class=\"timeline-date\">") != std::string::npos);

  // A page that finishes one day and opens the next: the first day continues in
  // band and the second is appended out of band.
  const std::string mixed = hyperpix::timeline_fragment({a, b}, "c", true, hyperpix::AssetView::Active,
                                                        hyperpix::day_number(a.taken_at));
  CHECK(mixed.find("data-asset-id=\"a\"") != std::string::npos);
  CHECK(mixed.find("hx-swap-oob=\"beforeend:#timeline\"") != std::string::npos);
  CHECK(mixed.find("data-asset-id=\"b\"") != std::string::npos);

  // A day cut short by the page limit shows the day's true count up front.
  const std::string partial = hyperpix::timeline({a}, "", false, hyperpix::AssetView::Active, 150);
  CHECK(partial.find("<span data-count=\"150\">150</span>") != std::string::npos);
}

TEST_CASE("ui: the sentinel is view-aware and the timeline needs no scroll script") {
  Asset asset;
  asset.id = "asset-1";
  asset.owner_id = "u";
  asset.taken_at = hyperpix::now_ms();

  const std::string favorites = hyperpix::timeline_fragment({asset}, "c", true, hyperpix::AssetView::Favorites);
  CHECK(favorites.find("hx-get=\"/photos/timeline?view=favorites&cursor=c\"") != std::string::npos);

  CHECK(hyperpix::asset_view_slug(hyperpix::AssetView::Favorites) == "favorites");
  CHECK(hyperpix::asset_view_slug(hyperpix::AssetView::Archived) == "archive");
  CHECK(hyperpix::asset_view_slug(hyperpix::AssetView::Trashed) == "trash");
  CHECK(hyperpix::asset_view_slug(hyperpix::AssetView::Active) == "active");
  CHECK(hyperpix::asset_view_from_slug("favorites") == hyperpix::AssetView::Favorites);
  CHECK(hyperpix::asset_view_from_slug("archive") == hyperpix::AssetView::Archived);
  CHECK(hyperpix::asset_view_from_slug("trash") == hyperpix::AssetView::Trashed);
  CHECK(hyperpix::asset_view_from_slug("bogus") == hyperpix::AssetView::Active);

  // The whole infinite scroll is HTMX + server side: no client merge script.
  const std::string js = std::string{hyperpix::app_js()};
  CHECK(js.find("mergeTimelineGroups") == std::string::npos);
  CHECK(js.find("IntersectionObserver") == std::string::npos);
}

TEST_CASE("ui: trashed assets show a restore icon and a permanent delete action") {
  hyperpix::Config config;
  hyperpix::User user;
  user.id = "u";
  user.name = "U";
  Asset active;
  active.id = "asset-1";
  active.owner_id = "u";
  active.taken_at = hyperpix::now_ms();
  const std::string active_html = hyperpix::asset_viewer(config, user, active, "", "", false, false);
  CHECK(active_html.find("title=\"Trash\"") != std::string::npos);
  CHECK(active_html.find("action=\"/assets/asset-1/delete\"") == std::string::npos);
  CHECK(active_html.find("Permanently delete") == std::string::npos);

  Asset trashed = active;
  trashed.set_flag(hyperpix::k_asset_trashed, true);
  const std::string trashed_html = hyperpix::asset_viewer(config, user, trashed, "", "", false, false);
  CHECK(trashed_html.find("title=\"Restore\"") != std::string::npos);
  CHECK(trashed_html.find("action=\"/assets/asset-1/delete\"") != std::string::npos);
  CHECK(trashed_html.find("Permanently delete") != std::string::npos);
  CHECK(trashed_html.find("title=\"Trash\"") == std::string::npos);
}

TEST_CASE("ui: image tiles fall back to the original when no thumbnail exists") {
  Asset asset;
  asset.id = "asset-1";
  asset.owner_id = "u";
  asset.original_name = "photo.webp";
  asset.kind = AssetKind::Image;
  asset.taken_at = hyperpix::now_ms();
  // no thumbnail_path/preview_path (e.g. a format the decoder could not handle)
  const std::string tile = hyperpix::asset_tile(asset);
  CHECK(tile.find("<img src=\"/api/assets/asset-1/thumbnail\"") != std::string::npos);
  CHECK(tile.find("tile-placeholder") == std::string::npos);
}

namespace {

bool is_webp(const std::string& payload) {
  return payload.size() > 12 && payload.compare(0, 4, "RIFF") == 0 && payload.compare(8, 4, "WEBP") == 0;
}

std::string reference_picture(const std::string& name) {
  return std::string{HYPERPIX_TEST_DATA_DIR} + "/" + name;
}

} // namespace

TEST_CASE("imaging: WebP images produce a WebP thumbnail and preview") {
  std::vector<std::uint8_t> rgb(16 * 16 * 3);
  for (std::uint64_t i = 0; i < rgb.size(); i += 1) {
    rgb[i] = static_cast<std::uint8_t>((i * 7) % 256);
  }
  std::uint8_t* encoded = nullptr;
  const std::size_t size = WebPEncodeRGB(rgb.data(), 16, 16, 16 * 3, 80.0f, &encoded);
  REQUIRE(size > 0);
  const std::string webp(reinterpret_cast<const char*>(encoded), size);
  WebPFree(encoded);

  const hyperpix::DerivedImages derived = hyperpix::derive_images(webp, "image/webp");
  CHECK(derived.info.kind == AssetKind::Image);
  CHECK(derived.info.width == 16);
  CHECK(derived.info.height == 16);
  CHECK(is_webp(derived.thumbnail_webp));
  CHECK(is_webp(derived.preview_webp));
}

TEST_CASE("imaging: PNG images produce a WebP thumbnail") {
  const auto bytes = hyperpix::read_file(reference_picture("fixtures/tiny.png"));
  REQUIRE(bytes.has_value());
  const hyperpix::DerivedImages derived = hyperpix::derive_images(*bytes, "image/png");
  CHECK(derived.info.kind == AssetKind::Image);
  CHECK(derived.info.width == 20);
  CHECK(derived.info.height == 10);
  CHECK(is_webp(derived.thumbnail_webp));
  CHECK(is_webp(derived.preview_webp));
}

TEST_CASE("imaging: HEIC images produce a WebP thumbnail") {
  // A real iPhone capture (grid-coded HEVC tiles): the container parser, the
  // libde265 tile decode and the WebP encode all have to agree on dimensions.
  const auto bytes = hyperpix::read_file(reference_picture("test_iphone.heic"));
  REQUIRE(bytes.has_value());
  const hyperpix::DerivedImages derived = hyperpix::derive_images(*bytes, "image/heic");
  CHECK(derived.info.kind == AssetKind::Image);
  CHECK(derived.info.width == 4032);
  CHECK(derived.info.height == 3024);
  CHECK(is_webp(derived.thumbnail_webp));
  CHECK(is_webp(derived.preview_webp));
}

TEST_CASE("imaging: unsupported image formats are ignored") {
  // TIFF/GIF/SVG/JXL are intentionally out of scope: the asset is still stored,
  // but no derivatives are generated (kind stays Other).
  for (const std::string_view mime : {"image/tiff", "image/gif", "image/svg+xml", "image/bmp", "image/jxl"}) {
    const hyperpix::DerivedImages derived = hyperpix::derive_images("not a real image", mime);
    CHECK(derived.info.kind == AssetKind::Other);
    CHECK(derived.info.width == 0);
    CHECK(derived.info.height == 0);
    CHECK(derived.thumbnail_webp.empty());
  }
}

TEST_CASE("ui: pages have no unexpanded format placeholders and escape user data") {
  const std::string shell_html = rendered_shell();
  CHECK_FALSE(contains_unexpanded_placeholder(shell_html));

  Asset asset;
  asset.id = "asset-1";
  asset.original_name = "<script>alert(1)</script>.jpg";
  asset.taken_at = hyperpix::now_ms();
  const std::string timeline_html = hyperpix::timeline({asset}, "", false);
  CHECK(timeline_html.find("&lt;script&gt;") != std::string::npos);
  CHECK(timeline_html.find("<script>alert(1)</script>") == std::string::npos);
  CHECK_FALSE(contains_unexpanded_placeholder(timeline_html));
}

TEST_CASE("ui: the progressive script parses as valid JavaScript") {
  const std::string path = "/tmp/hyperpix_app_js_check.js";
  (void)hyperpix::write_file(path, hyperpix::app_js());
  if (std::system("command -v node >/dev/null 2>&1") != 0) {
    return; // node is optional in minimal environments
  }
  CHECK(std::system(("node --check " + path + " >/dev/null 2>&1").c_str()) == 0);
  std::remove(path.c_str());
}
