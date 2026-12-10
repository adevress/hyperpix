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

/// One timeline tile.
[[nodiscard]] std::string asset_tile(const Asset& asset);
/// A responsive grid of timeline tiles.
[[nodiscard]] std::string asset_grid(const std::vector<Asset>& assets);
/// Like asset_grid but serving media through the public share endpoints, so an
/// unauthenticated visitor can load every thumbnail.
[[nodiscard]] std::string shared_asset_grid(const std::vector<Asset>& assets, std::string_view share_key);
/// Date-grouped timeline plus the infinite-scroll sentinel. `last_day_total`
/// is the true size of the last group's day when the page limit cut it short
/// (0 means the group is complete), so its header count stays accurate.
[[nodiscard]] std::string timeline(const std::vector<Asset>& assets, std::string_view next_cursor, bool has_more,
                                   AssetView view = AssetView::Active, std::uint64_t last_day_total = 0);
/// The HTMX infinite-scroll response. When `previous_day` matches the first
/// group the fragment continues that day (tiles only, no repeated header);
/// later days are appended out of band.
[[nodiscard]] std::string timeline_fragment(const std::vector<Asset>& assets, std::string_view next_cursor,
                                            bool has_more, AssetView view = AssetView::Active,
                                            std::optional<std::int64_t> previous_day = std::nullopt,
                                            std::uint64_t last_day_total = 0);

/// URL slug for a timeline view (used by the infinite-scroll sentinel).
[[nodiscard]] std::string_view asset_view_slug(AssetView view);
/// Inverse of `asset_view_slug`; unknown slugs fall back to the active timeline.
[[nodiscard]] AssetView asset_view_from_slug(std::string_view slug);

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
