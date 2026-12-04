#pragma once

/// Server-side HTML rendering. The markup mirrors Immich's current user
/// interface: a fixed sidebar, a search/upload navbar, a date-grouped
/// timeline, an album grid and a full-screen asset viewer. All output is
/// escaped and every page is plain HTML, enhanced by a small progressive
/// script (and the HTMX attributes used by the infinite timeline).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "config.hpp"
#include "db.hpp"
#include "models.hpp"
#include "util.hpp"

namespace hyperpix {

struct Shell {
  const Config* config = nullptr;
  std::optional<User> user;
  std::string active;
  std::string title;
  std::string theme = "dark";
  Stats stats;
  std::vector<Album> recent_albums;
  bool viewer = false;
  /// Include the Leaflet assets (map page and asset location editor).
  bool leaflet = false;
};

/// Inline SVG icon from the Material Design icon set (path data embedded).
[[nodiscard]] std::string icon(std::string_view name, std::int32_t size = 20);
/// The colorful Immich-style aperture logo.
[[nodiscard]] std::string logo(std::int32_t size = 32);

/// Complete HTML document with sidebar and navbar.
[[nodiscard]] std::string shell(const Shell& shell, std::string body);
/// Standalone login screen (`next` is the local path to return to after login).
[[nodiscard]] std::string login_page(const Config& config, std::string_view error, std::string_view email,
                                     std::string_view next = {});
/// First-login page where a new user chooses their password.
[[nodiscard]] std::string welcome_page(const Config& config, std::string_view email, std::string_view error,
                                       std::string_view next = {});

/// One timeline tile.
[[nodiscard]] std::string asset_tile(const Asset& asset);
/// A responsive grid of timeline tiles.
[[nodiscard]] std::string asset_grid(const std::vector<Asset>& assets);
/// Like asset_grid but serving media through the public share endpoints, so an
/// unauthenticated visitor can load every thumbnail.
[[nodiscard]] std::string shared_asset_grid(const std::vector<Asset>& assets, std::string_view share_key);
/// Date-grouped timeline plus the infinite-scroll sentinel.
[[nodiscard]] std::string timeline(const std::vector<Asset>& assets, std::string_view next_cursor, bool has_more);
/// Just the new groups and their sentinel (HTMX swap target for infinite scroll).
[[nodiscard]] std::string timeline_fragment(const std::vector<Asset>& assets, std::string_view next_cursor,
                                            bool has_more);

/// One album card.
[[nodiscard]] std::string album_card(const Album& album, const std::optional<Asset>& cover, std::uint64_t count);
/// Full asset viewer body (used inside a viewer shell).
[[nodiscard]] std::string asset_viewer(const Config& config, const User& user, const Asset& asset,
                                       std::string_view previous_id, std::string_view next_id,
                                       bool info_open, bool is_album_context);

/// Embedded static assets.
[[nodiscard]] std::string_view app_css();
[[nodiscard]] std::string_view app_js();
[[nodiscard]] std::string_view htmx_js();
[[nodiscard]] std::string_view leaflet_js();
[[nodiscard]] std::string_view leaflet_css();
[[nodiscard]] std::string_view markercluster_js();
[[nodiscard]] std::string_view markercluster_css();
[[nodiscard]] std::string_view map_js();
[[nodiscard]] std::string_view icon_svg();

} // namespace hyperpix
