#include "render.hpp"

#include <algorithm>
#include <unordered_map>

#include <fmt/format.h>

namespace hyperpix {

namespace {

// Static assets are real files under embed/, pulled in at compile time with the
// C23 `#embed` preprocessor directive (GCC 15+). Edit embed/*.css|js|svg.
// The arrays are `unsigned char`: the bytes of a textual asset are not limited
// to the range of a signed `char`, and list-initializing a signed array with
// #embed bytes above 127 is a narrowing error on GCC 15.
constexpr unsigned char k_app_css[] = {
#embed "../embed/app.css"
};
constexpr unsigned char k_app_js[] = {
#embed "../embed/app.js"
};
constexpr unsigned char k_htmx_js[] = {
#embed "../embed/htmx.min.js"
};
constexpr unsigned char k_leaflet_js[] = {
#embed "../embed/leaflet.js"
};
constexpr unsigned char k_leaflet_css[] = {
#embed "../embed/leaflet.css"
};
constexpr unsigned char k_markercluster_js[] = {
#embed "../embed/leaflet.markercluster.js"
};
constexpr unsigned char k_markercluster_css[] = {
#embed "../embed/MarkerCluster.css"
,
#embed "../embed/MarkerCluster.Default.css"
};
constexpr unsigned char k_map_js[] = {
#embed "../embed/map.js"
};
constexpr unsigned char k_icon_svg[] = {
#embed "../embed/hyperpix.svg"
};

template <std::size_t N> std::string_view asset_view(const unsigned char (&data)[N]) {
  return std::string_view{reinterpret_cast<const char*>(data), N};
}

const std::unordered_map<std::string, std::string>& icon_paths() {
  static const std::unordered_map<std::string, std::string> k_paths = {
      {"photos", "M22,16V4A2,2 0 0,0 20,2H8A2,2 0 0,0 6,4V16A2,2 0 0,0 8,18H20A2,2 0 0,0 22,16M11,12L13.03,14.71L16,11.28L20,16H8M2,6V20A2,2 0 0,0 4,22H18V20H4V6H2Z"},
      {"photos-filled", "M22,16V4A2,2 0 0,0 20,2H8A2,2 0 0,0 6,4V16A2,2 0 0,0 8,18H20A2,2 0 0,0 22,16M11,12L13.03,14.71L16,11.28L20,16H8M2,6V20A2,2 0 0,0 4,22H18V20H4V6H2Z"},
      {"search", "M9.5,3A6.5,6.5 0 0,1 16,9.5C16,11.11 15.41,12.59 14.44,13.73L14.71,14H15.5L20.5,19L19,20.5L14,15.5V14.71L13.73,14.44C12.59,15.41 11.11,16 9.5,16A6.5,6.5 0 0,1 3,9.5A6.5,6.5 0 0,1 9.5,3M9.5,5C7,5 5,7 5,9.5C5,12 7,14 9.5,14C12,14 14,12 14,9.5C14,7 12,5 9.5,5Z"},
      {"map", "M15,19.09L9.6,21.9L3,18.9V5.1L9,2.1L15,5.1L21,2.1V15.9L15,19.09M15,16.68L20,14.25V4.96L15,7.39V16.68M4,17.04L9,14.61V5.31L4,7.74V17.04M14,8.11L10,6.11V4.89L14,6.89V8.11M10,17.11L14,19.11V17.89L10,15.89V17.11Z"},
      {"memories", "M21,5H3A2,2 0 0,0 1,7V17A2,2 0 0,0 3,19H21A2,2 0 0,0 23,17V7A2,2 0 0,0 21,5M21,17H3V7H21V17M6,9V15H8V9H6M10,9V15H12V9H10M14,9V15H16V9H14M18,9V15H20V9H18Z"},
      {"people", "M12,4A4,4 0 0,1 16,8A4,4 0 0,1 12,12A4,4 0 0,1 8,8A4,4 0 0,1 12,4M12,14C16.42,14 20,15.79 20,18V20H4V18C4,15.79 7.58,14 12,14Z"},
      {"link", "M10.59,13.41C11,13.8 11,14.44 10.59,14.83C10.2,15.22 9.56,15.22 9.17,14.83L7.76,13.42C6.87,12.53 6.87,11.1 7.76,10.21C8.65,9.32 10.08,9.32 10.97,10.21L12.38,11.62C12.77,12.01 12.77,12.65 12.38,13.04C11.99,13.43 11.35,13.43 10.96,13.04L9.55,11.63C9.16,11.24 8.52,11.24 8.13,11.63C7.74,12.02 7.74,12.66 8.13,13.05L9.54,14.46C9.93,14.85 10.57,14.85 10.96,14.46C11.35,14.07 11.99,14.07 12.38,14.46C12.77,14.85 12.77,15.49 12.38,15.88C11.49,16.77 10.06,16.77 9.17,15.88L7.76,14.47C6.09,12.8 6.09,10.09 7.76,8.42C9.43,6.75 12.14,6.75 13.81,8.42L15.22,9.83C15.61,10.22 15.61,10.86 15.22,11.25C14.83,11.64 14.19,11.64 13.8,11.25L12.39,9.84C12,9.45 12,8.81 12.39,8.42C12.78,8.03 13.42,8.03 13.81,8.42L15.22,9.83Z"},
      {"sharing", "M16,13C15.71,13 15.42,13.04 15.14,13.1L10.86,10.9C10.94,10.62 11,10.31 11,10C11,9.69 10.94,9.38 10.86,9.1L15.1,6.9C15.4,6.96 15.69,7 16,7A3,3 0 0,0 19,4A3,3 0 0,0 16,1A3,3 0 0,0 13,4C13,4.31 13.06,4.62 13.14,4.9L8.9,7.1C8.6,7.04 8.31,7 8,7A3,3 0 0,0 5,10A3,3 0 0,0 8,13C8.31,13 8.6,12.96 8.89,12.9L13.11,15.1C13.04,15.38 13,15.69 13,16A3,3 0 0,0 16,19A3,3 0 0,0 19,16A3,3 0 0,0 16,13M16,3A1,1 0 0,1 17,4A1,1 0 0,1 16,5A1,1 0 0,1 15,4A1,1 0 0,1 16,3M8,9A1,1 0 0,1 9,10A1,1 0 0,1 8,11A1,1 0 0,1 7,10A1,1 0 0,1 8,9M16,15A1,1 0 0,1 17,16A1,1 0 0,1 16,17A1,1 0 0,1 15,16A1,1 0 0,1 16,15Z"},
      {"favorite", "M12,21.35L10.55,20.03C5.4,15.36 2,12.27 2,8.5C2,5.41 4.42,3 7.5,3C9.24,3 10.91,3.81 12,5.08C13.09,3.81 14.76,3 16.5,3C19.58,3 22,5.41 22,8.5C22,12.27 18.6,15.36 13.45,20.03L12,21.35Z"},
      {"favorite-outline", "M12.1,18.55L12,18.65L11.89,18.55C7.14,14.24 4,11.39 4,8.5C4,6.5 5.5,5 7.5,5C9.04,5 10.54,6 11.07,7.36H12.93C13.46,6 14.96,5 16.5,5C18.5,5 20,6.5 20,8.5C20,11.39 16.86,14.24 12.1,18.55M16.5,3C14.76,3 13.09,3.81 12,5.08C10.91,3.81 9.24,3 7.5,3C4.42,3 2,5.41 2,8.5C2,12.27 5.4,15.36 10.55,20.03L12,21.35L13.45,20.03C18.6,15.36 22,12.27 22,8.5C22,5.41 19.58,3 16.5,3Z"},
      {"album", "M20,2H4A2,2 0 0,0 2,4V20A2,2 0 0,0 4,22H20A2,2 0 0,0 22,20V4A2,2 0 0,0 20,2M20,20H4V4H20V20M12,12L7.5,18H16.5L12,12M8,11A2,2 0 0,0 10,9A2,2 0 0,0 8,7A2,2 0 0,0 6,9A2,2 0 0,0 8,11Z"},
      {"tags", "M5.5,7A1.5,1.5 0 0,1 4,5.5A1.5,1.5 0 0,1 5.5,4A1.5,1.5 0 0,1 7,5.5A1.5,1.5 0 0,1 5.5,7M21.41,11.58L12.41,2.58C12.05,2.22 11.55,2 11,2H4C2.89,2 2,2.89 2,4V11C2,11.55 2.22,12.05 2.59,12.41L11.58,21.41C11.95,21.78 12.45,22 13,22C13.55,22 14.05,21.78 14.41,21.41L21.41,14.41C21.78,14.05 22,13.55 22,13C22,12.45 21.77,11.94 21.41,11.58Z"},
      {"recent", "M12,20A8,8 0 0,0 20,12A8,8 0 0,0 12,4A8,8 0 0,0 4,12A8,8 0 0,0 12,20M12,2A10,10 0 0,1 22,12A10,10 0 0,1 12,22C6.47,22 2,17.5 2,12A10,10 0 0,1 12,2M12.5,7V12.25L17,14.92L16.25,16.15L11,13V7H12.5Z"},
      {"utilities", "M22.7,19L13.6,9.9C14.5,7.6 14,4.9 12.1,3C10.1,1 7.1,0.6 4.7,1.7L9,6L6,9L1.6,4.7C0.4,7.1 0.9,10.1 2.9,12.1C4.8,14 7.5,14.5 9.8,13.6L18.9,22.7C19.3,23.1 19.9,23.1 20.3,22.7L22.6,20.4C23.1,20 23.1,19.3 22.7,19Z"},
      {"archive", "M3,3H21V7H3V3M4,8H20V21H4V8M9.5,11A0.5,0.5 0 0,0 9,11.5V13H15V11.5A0.5,0.5 0 0,0 14.5,11H9.5Z"},
      {"lock", "M12,17A2,2 0 0,0 14,15C14,13.89 13.1,13 12,13A2,2 0 0,0 10,15A2,2 0 0,0 12,17M18,8A2,2 0 0,1 20,10V20A2,2 0 0,1 18,22H6A2,2 0 0,1 4,20V10C4,8.89 4.9,8 6,8H7V6A5,5 0 0,1 12,1A5,5 0 0,1 17,6V8H18M12,3A3,3 0 0,0 9,6V8H15V6A3,3 0 0,0 12,3Z"},
      {"trash", "M19,4H15.5L14.5,3H9.5L8.5,4H5V6H19M6,19A2,2 0 0,0 8,21H16A2,2 0 0,0 18,19V7H6V19Z"},
      {"restore", "M13,3A9,9 0 0,0 4,12H1L4.89,15.89L4.96,16.03L9,12H6A7,7 0 0,1 13,5A7,7 0 0,1 20,12A7,7 0 0,1 13,19C11.5,19 10.13,18.47 9.04,17.55L7.6,19C9.03,20.25 10.92,21 13,21A9,9 0 0,0 22,12A9,9 0 0,0 13,3Z"},
      {"delete-forever", "M6,19A2,2 0 0,0 8,21H16A2,2 0 0,0 18,19V7H6V19M8.46,11.88L9.87,10.47L12,12.59L14.12,10.47L15.53,11.88L13.41,14L15.53,16.12L14.12,17.53L12,15.41L9.88,17.53L8.47,16.12L10.59,14L8.46,11.88M15.5,4L14.5,3H9.5L8.5,4H5V6H19V4H15.5Z"},
      {"upload", "M9,16V10H5L12,3L19,10H15V16H9M5,20V18H19V20H5Z"},
      {"download", "M5,20H19V18H5M19,9H15V3H9V9H5L12,16L19,9Z"},
      {"plus", "M19,13H13V19H11V13H5V11H11V5H13V11H19V13Z"},
      {"close", "M19,6.41L17.59,5L12,10.59L6.41,5L5,6.41L10.59,12L5,17.59L6.41,19L12,13.41L17.59,19L19,17.59L13.41,12L19,6.41Z"},
      {"back", "M20,11V13H8L13.5,18.5L12.08,19.92L4.16,12L12.08,4.08L13.5,5.5L8,11H20Z"},
      {"next", "M4,11V13H16L10.5,18.5L11.92,19.92L19.84,12L11.92,4.08L10.5,5.5L16,11H4Z"},
      {"info", "M13,9H11V7H13M13,17H11V11H13M12,2A10,10 0 0,0 2,12A10,10 0 0,0 12,22A10,10 0 0,0 22,12A10,10 0 0,0 12,2Z"},
      {"more", "M16,12A2,2 0 0,1 18,10A2,2 0 0,1 20,12A2,2 0 0,1 18,14A2,2 0 0,1 16,12M10,12A2,2 0 0,1 12,10A2,2 0 0,1 14,12A2,2 0 0,1 12,14A2,2 0 0,1 10,12M4,12A2,2 0 0,1 6,10A2,2 0 0,1 8,12A2,2 0 0,1 6,14A2,2 0 0,1 4,12Z"},
      {"play", "M8,5.14V19.14L19,12.14L8,5.14Z"},
      {"sun", "M12,18A6,6 0 0,1 6,12A6,6 0 0,1 12,6A6,6 0 0,1 18,12A6,6 0 0,1 12,18M20,8.69V4H15.31L12,0.69L8.69,4H4V8.69L0.69,12L4,15.31V20H8.69L12,23.31L15.31,20H20V15.31L23.31,12L20,8.69Z"},
      {"moon", "M17.75,4.09L15.22,6.62L16.13,7.53L18.66,5L17.75,4.09M21.25,10.03L18.72,7.5L19.63,6.59L22.16,9.12L21.25,10.03M20.5,14.5C20.5,15.05 20.45,15.58 20.36,16.1C19.5,15.7 18.57,15.5 17.6,15.5C14.3,15.5 11.5,18.3 11.5,21.6C11.5,21.72 11.5,21.85 11.52,21.97C6.59,20.72 3,15.89 3,10.5C3,10.29 3,10.08 3.03,9.87C3.71,10.11 4.44,10.25 5.2,10.25C8.5,10.25 11.3,7.45 11.3,4.15C11.3,4.08 11.3,4.02 11.3,3.95C16.7,5.02 20.5,9.72 20.5,14.5Z"},
      {"logout", "M16,17V14H9V10H16V7L21,12L16,17M14,2A2,2 0 0,1 16,4V6H14V4H5V20H14V18H16V20A2,2 0 0,1 14,22H5A2,2 0 0,1 3,20V4A2,2 0 0,1 5,2H14Z"},
      {"admin", "M12,15.5A3.5,3.5 0 0,1 8.5,12A3.5,3.5 0 0,1 12,8.5A3.5,3.5 0 0,1 15.5,12A3.5,3.5 0 0,1 12,15.5M19.43,12.97C19.47,12.65 19.5,12.33 19.5,12C19.5,11.67 19.47,11.34 19.43,11L21.54,9.37C21.73,9.22 21.78,8.95 21.66,8.73L19.66,5.27C19.54,5.05 19.27,4.96 19.05,5.05L16.56,6.05C16.04,5.66 15.5,5.32 14.87,5.07L14.5,2.42C14.46,2.18 14.25,2 14,2H10C9.75,2 9.54,2.18 9.5,2.42L9.13,5.07C8.5,5.32 7.96,5.66 7.44,6.05L4.95,5.05C4.73,4.96 4.46,5.05 4.34,5.27L2.34,8.73C2.21,8.95 2.27,9.22 2.46,9.37L4.57,11C4.53,11.34 4.5,11.67 4.5,12C4.5,12.33 4.53,12.65 4.57,12.97L2.46,14.63C2.27,14.78 2.21,15.05 2.34,15.27L4.34,18.73C4.46,18.95 4.73,19.03 4.95,18.95L7.44,17.94C7.96,18.34 8.5,18.68 9.13,18.93L9.5,21.58C9.54,21.82 9.75,22 10,22H14C14.25,22 14.46,21.82 14.5,21.58L14.87,18.93C15.5,18.67 16.04,18.34 16.56,17.94L19.05,18.95C19.27,19.03 19.54,18.95 19.66,18.73L21.66,15.27C21.78,15.05 21.73,14.78 21.54,14.63L19.43,12.97Z"},
  };
  return k_paths;
}

std::string nav_item(std::string_view active, std::string_view key, std::string_view label, std::string_view href,
                     std::string_view icon_name) {
  const bool is_active = active == key;
  return fmt::format(
      R"(<a class="nav-item{}" href="{}" title="{}">{}
<span class="nav-label">{}</span></a>)",
      is_active ? " active" : "", href, label, icon(icon_name, 20), label);
}

std::string nav_group(std::string_view label) {
  return fmt::format(R"(<div class="nav-group">{}</div>)", html_escape(label));
}

} // namespace

std::string icon(std::string_view name, std::int32_t size) {
  const auto& paths = icon_paths();
  const auto it = paths.find(std::string{name});
  const std::string_view path = it == paths.end() ? std::string_view{"M12,2A10,10 0 0,1 22,12A10,10 0 0,1 12,22A10,10 0 0,1 2,12A10,10 0 0,1 12,2Z"} : std::string_view{it->second};
  return fmt::format(
      R"(<svg class="icon" viewBox="0 0 24 24" width="{}" height="{}" fill="currentColor" aria-hidden="true"><path d="{}"/></svg>)",
      size, size, path);
}

std::string logo(std::int32_t size) {
  // The application logo is the real hyperpix.svg asset under embed/,
  // embedded at compile time and served from /hyperpix.svg so pages reference
  // it without duplicating the SVG in every response.
  return fmt::format(R"(<img class="logo" src="/hyperpix.svg" width="{0}" height="{0}" alt="Hyperpix">)", size);
}

std::string shell(const Shell& sh, std::string body) {
  const Config& config = *sh.config;
  const bool logged_in = sh.user.has_value();
  const std::string display_name = logged_in ? sh.user->name : "Guest";
  const std::string email = logged_in ? sh.user->email : "";
  const std::string avatar_letter = display_name.empty() ? "H" : std::string(1, display_name.front());
  const double storage_ratio = std::min(1.0, static_cast<double>(sh.stats.bytes) / (100.0 * 1024.0 * 1024.0 * 1024.0));
  const std::string storage_width = fmt::format("{:.1f}%", storage_ratio * 100.0);

  std::string recent_html;
  for (const auto& album : sh.recent_albums) {
    recent_html += fmt::format(R"(<a class="recent-album" href="/albums/{}">{}</a>)", album.id, html_escape(album.name));
  }

  const std::string sidebar = fmt::format(
      R"(<aside class="sidebar" id="sidebar">
  <a class="brand" href="/photos">{0}<span class="brand-name">{1}</span></a>
  <nav class="nav" hx-boost="true">
    {2}
    {3}
    {4}
    {5}
    {6}
    {7}
    {8}
    {9}
    {10}
    {11}
    {12}
    {13}
    {14}
    {15}
    {16}
    {17}
    {18}
    {19}
  </nav>
  <div class="sidebar-bottom">
    <div class="storage-card">
      <div class="storage-head"><span>Storage</span><span>{20}</span></div>
      <div class="storage-bar"><div style="width:{21}"></div></div>
      <div class="storage-sub">{22} photos · {23}</div>
    </div>
    <a class="user-chip" href="/settings"><span class="avatar">{24}</span><span class="user-meta"><span class="user-name">{25}</span><span class="user-email">{26}</span></span></a>
  </div>
</aside>)",
      logo(30), html_escape(config.instance_name),
      nav_item(sh.active, "photos", "Photos", "/photos", "photos"),
      nav_item(sh.active, "explore", "Explore", "/explore", "search"),
      nav_item(sh.active, "map", "Map", "/map", "map"),
      nav_item(sh.active, "memories", "Memories", "/memories", "memories"),
      nav_item(sh.active, "people", "People", "/people", "people"),
      nav_item(sh.active, "shared-links", "Shared Links", "/sharing/links", "link"),
      std::string{}, // "Sharing" was redundant with "Shared Links"; keep one entry
      nav_group("Library"),
      nav_item(sh.active, "favorites", "Favorites", "/favorites", "favorite-outline"),
      nav_item(sh.active, "albums", "Albums", "/albums", "album"),
      nav_item(sh.active, "tags", "Tags", "/tags", "tags"),
      nav_item(sh.active, "recent", "Recently Added", "/recent", "recent"),
      nav_item(sh.active, "utilities", "Utilities", "/utilities", "utilities"),
      nav_item(sh.active, "archive", "Archive", "/archive", "archive"),
      nav_item(sh.active, "locked", "Locked Folder", "/locked", "lock"),
      nav_item(sh.active, "trash", "Trash", "/trash", "trash"),
      recent_html.empty() ? std::string{} : nav_group("Recent albums"),
      recent_html, human_size(sh.stats.bytes), storage_width, human_count(sh.stats.assets), human_size(sh.stats.bytes),
      html_escape(avatar_letter), html_escape(display_name), html_escape(email));

  const std::string navbar = fmt::format(
      R"(<header class="navbar">
  <button class="icon-button mobile-menu" type="button" data-toggle-sidebar aria-label="Menu">{0}</button>
  <form class="searchbar" action="/search" method="get" role="search" hx-boost="true">
    {1}<input type="search" name="q" placeholder="Search photos, people, places…" autocomplete="off" value="">
  </form>
  <div class="navbar-actions">
    <form class="upload-form" method="post" action="/upload" enctype="multipart/form-data"
          hx-post="/api/assets" hx-encoding="multipart/form-data"
          hx-trigger="change from:#upload-input" hx-swap="none">
      <input type="file" id="upload-input" name="file" multiple accept="image/*,video/*" hidden>
      <label class="btn primary" for="upload-input" id="upload-button">{2}<span>Upload</span></label>
    </form>
    <button class="icon-button" type="button" id="theme-toggle" title="Toggle theme">{3}</button>
    <details class="avatar-menu">
      <summary class="avatar" title="{4}">{5}</summary>
      <div class="menu" id="user-menu">
        <a href="/settings">Settings</a>
        <a href="/sharing/links">Shared links</a>
        {6}
        <form method="post" action="/auth/logout"><button type="submit">Log out</button></form>
      </div>
    </details>
  </div>
</header>)",
      icon("more", 20), icon("search", 18), icon("upload", 18), icon("sun", 18), html_escape(display_name),
      html_escape(avatar_letter),
      (logged_in && sh.user->is_admin()) ? R"(<a href="/admin">Administration</a>)" : "");

  return fmt::format(
      R"(<!DOCTYPE html>
<html lang="en" class="{0}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1">
<meta name="color-scheme" content="{0}">
<title>{1} · {2}</title>
<link rel="icon" type="image/svg+xml" href="/hyperpix.svg">
<link rel="stylesheet" href="/static/app.css?v=0.2.0">
<script defer src="/static/htmx.min.js?v=0.2.0"></script>
<script defer src="/static/app.js?v=0.2.0"></script>
<script defer src="/static/map.js?v=0.2.0"></script>
</head>
<body class="{3}">
<div class="app">
{4}
<div class="main">
{5}
<main class="content" id="content">{6}</main>
</div>
</div>
<div id="modal-root"></div>
<div id="upload-overlay" class="upload-overlay" hidden>
  <div class="upload-card">
    <div class="upload-title">{7}<span>Uploading…</span></div>
    <div class="progress"><div id="upload-progress"></div></div>
    <div class="upload-hint" id="upload-status">Preparing files…</div>
  </div>
</div>
<div id="toast" class="toast" hidden></div>
</body>
</html>)",
      sh.theme, html_escape(sh.title), html_escape(config.instance_name), sh.viewer ? "asset-viewer-open" : "",
      sidebar, navbar, body, icon("upload", 22));
}

std::string login_page(const Config& config, std::string_view error, std::string_view email,
                       std::string_view next) {
  const std::string error_html = error.empty() ? std::string{}
                                               : fmt::format(R"(<div class="form-error">{}</div>)", html_escape(error));
  return fmt::format(
      R"(<!DOCTYPE html>
<html lang="en" class="dark">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Login · {0}</title>
<link rel="icon" type="image/svg+xml" href="/hyperpix.svg">
<link rel="stylesheet" href="/static/app.css?v=0.2.0">
</head>
<body class="auth-page">
<div class="auth-bg"></div>
<main class="auth-card">
  <div class="auth-logo">{1}<div><div class="auth-brand">{0}</div><div class="auth-sub">Your self-hosted photo library</div></div></div>
  {2}
  <form method="post" action="/auth/login" class="auth-form">
    <input type="hidden" name="next" value="{4}">
    <label>Email<input type="email" name="email" value="{3}" autocomplete="username" required autofocus></label>
    <label>Password<input type="password" name="password" autocomplete="current-password" required></label>
    <button class="btn primary full" type="submit">Log in</button>
  </form>
  <div class="auth-footer">Hyperpix v0.1 · Single binary · C++</div>
</main>
</body>
</html>)",
      html_escape(config.instance_name), logo(44), error_html, html_escape(email), html_escape(next));
}

std::string asset_tile(const Asset& asset) {
  const std::string favorite = asset.favorite() ? icon("favorite", 16) : std::string{};
  const std::string video = asset.kind == AssetKind::Video ? fmt::format(R"(<span class="tile-badge">{}</span>)", icon("play", 14)) : std::string{};
  std::string media;
  if (asset.kind == AssetKind::Image || !asset.thumbnail_path.empty() || !asset.preview_path.empty()) {
    // the endpoint falls back to the preview/original when no thumbnail exists
    media = fmt::format(R"(<img src="/api/assets/{}/thumbnail" alt="{}" loading="lazy" draggable="false">)", asset.id,
                        html_escape(asset.original_name));
  } else {
    media = fmt::format(R"(<div class="tile-placeholder">{}</div>)", icon("play", 34));
  }
  return fmt::format(
      R"(<a class="asset-tile" href="/photos/{}" data-asset-id="{}" title="{}">
  {}
  <span class="tile-favorite">{}</span>
  {}
  <span class="tile-shade"></span>
</a>)",
      asset.id, asset.id, html_escape(asset.original_name), media, favorite, video);
}

std::string asset_grid(const std::vector<Asset>& assets) {
  std::string out = R"(<div class="asset-grid">)";
  for (const auto& asset : assets) {
    out += asset_tile(asset);
  }
  out += "</div>";
  return out;
}

std::string shared_asset_grid(const std::vector<Asset>& assets, std::string_view share_key) {
  std::string out = R"(<div class="asset-grid">)";
  for (const auto& asset : assets) {
    std::string media;
    if (asset.kind == AssetKind::Image || !asset.thumbnail_path.empty() || !asset.preview_path.empty()) {
      // the public endpoint falls back to the preview/original when needed
      media = fmt::format(R"(<img src="/api/share/{}/thumbnail/{}" alt="{}" loading="lazy" draggable="false">)",
                          share_key, asset.id, html_escape(asset.original_name));
    } else {
      media = fmt::format(R"(<div class="tile-placeholder">{}</div>)", icon("play", 34));
    }
    out += fmt::format(R"(<a class="asset-tile" href="/api/share/{}/original/{}" title="{}">{}<span class="tile-shade"></span></a>)",
                       share_key, asset.id, html_escape(asset.original_name), media);
  }
  out += "</div>";
  if (assets.empty()) {
    out += fmt::format(R"(<div class="empty-state">{}<h2>Nothing shared yet</h2></div>)", icon("link", 48));
  }
  return out;
}

namespace {

/// One UTC day's slice of a page: [begin, end) into the asset vector.
struct DayGroup {
  std::int64_t day = 0;
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::vector<DayGroup> group_by_day(const std::vector<Asset>& assets) {
  std::vector<DayGroup> groups;
  for (std::size_t i = 0; i < assets.size();) {
    const std::int64_t day = day_number(assets[i].taken_at);
    std::size_t j = i;
    while (j < assets.size() && day_number(assets[j].taken_at) == day) {
      j += 1;
    }
    groups.push_back(DayGroup{day, i, j});
    i = j;
  }
  return groups;
}

std::string asset_tiles(const std::vector<Asset>& assets, std::size_t begin, std::size_t end) {
  std::string out;
  for (std::size_t i = begin; i < end; i += 1) {
    out += asset_tile(assets[i]);
  }
  return out;
}

/// The count shown on a date header. The last group of a page may be cut short
/// by the page limit, in which case the caller passes the day's true total so
/// the header is accurate before the rest is scrolled into view.
std::uint64_t day_total(const DayGroup& group, bool last, std::uint64_t last_day_total) {
  const auto shown = static_cast<std::uint64_t>(group.end - group.begin);
  return last && last_day_total > shown ? last_day_total : shown;
}

/// The infinite-scroll sentinel. It is the last child of the grid so a single
/// `outerHTML` swap drops the next tiles straight into that grid *and* advances
/// the sentinel. `intersect root:#content` because the timeline scrolls in the
/// inner content pane, not the window (`revealed` only polls window scroll and
/// would fire once and then stall).
std::string timeline_sentinel(std::string_view next_cursor, bool has_more, std::string_view view_slug) {
  if (!has_more) {
    return {};
  }
  return fmt::format(
      R"(<div class="timeline-sentinel" hx-get="/photos/timeline?view={}&cursor={}" hx-trigger="intersect once root:#content" hx-swap="outerHTML"><span class="spinner"></span></div>)",
      url_encode(view_slug), url_encode(next_cursor));
}

/// A day section. `oob` marks it for an out-of-band append to #timeline, used
/// when a page starts a new day: the in-band tiles then land in the current
/// grid while the new day opens its own section.
std::string timeline_section(const std::vector<Asset>& assets, const DayGroup& group, std::uint64_t total,
                             const std::string& sentinel, bool oob) {
  const std::string label = day_label(assets[group.begin].taken_at);
  const std::string section = fmt::format(
      R"(<section class="timeline-group"><div class="timeline-date"><h2>{}</h2><span data-count="{}">{}</span></div><div class="asset-grid">{}{}</div></section>)",
      html_escape(label), total, human_count(total), asset_tiles(assets, group.begin, group.end), sentinel);
  if (!oob) {
    return section;
  }
  // HTMX's out-of-band `beforeend` appends the OOB element's *children*, so the
  // section is wrapped: the wrapper is consumed and the section is appended.
  return fmt::format(R"(<div hx-swap-oob="beforeend:#timeline">{}</div>)", section);
}

std::string timeline_empty_state() {
  return fmt::format(
      R"(<div class="empty-state">{}<h2>No photos yet</h2><p>Upload your first photo to start your timeline.</p><label class="btn primary" for="upload-input">Upload photos</label></div>)",
      icon("photos", 48));
}

} // namespace

std::string timeline(const std::vector<Asset>& assets, std::string_view next_cursor, bool has_more, AssetView view,
                     std::uint64_t last_day_total) {
  if (assets.empty()) {
    return fmt::format(R"(<div class="timeline" id="timeline">{}</div>)", timeline_empty_state());
  }
  const auto groups = group_by_day(assets);
  const std::string sentinel = timeline_sentinel(next_cursor, has_more, asset_view_slug(view));
  std::string out = R"(<div class="timeline" id="timeline">)";
  for (std::size_t g = 0; g < groups.size(); g += 1) {
    const bool last = g + 1 == groups.size();
    out += timeline_section(assets, groups[g], day_total(groups[g], last, last_day_total), last ? sentinel : "", false);
  }
  out += "</div>";
  return out;
}

std::string timeline_fragment(const std::vector<Asset>& assets, std::string_view next_cursor, bool has_more,
                              AssetView view, std::optional<std::int64_t> previous_day, std::uint64_t last_day_total) {
  const auto groups = group_by_day(assets);
  if (groups.empty()) {
    return {}; // exhausted: the empty in-band swap removes the sentinel
  }
  const std::string sentinel = timeline_sentinel(next_cursor, has_more, asset_view_slug(view));
  if (!previous_day.has_value()) {
    // A standalone fragment (no cursor): render the sections in band.
    std::string out;
    for (std::size_t g = 0; g < groups.size(); g += 1) {
      const bool last = g + 1 == groups.size();
      out += timeline_section(assets, groups[g], day_total(groups[g], last, last_day_total), last ? sentinel : "", false);
    }
    return out;
  }
  const bool continuation = groups.front().day == *previous_day;
  std::string out;
  std::size_t first_oob = 0;
  if (continuation) {
    // Same day as the previous page: drop the tiles into the grid the sentinel
    // lives in, without repeating the date header.
    out += asset_tiles(assets, groups.front().begin, groups.front().end);
    first_oob = 1;
    if (groups.size() == 1) {
      out += sentinel;
    }
  }
  // Every further day opens its own section, appended to #timeline out of band.
  for (std::size_t g = first_oob; g < groups.size(); g += 1) {
    const bool last = g + 1 == groups.size();
    out += timeline_section(assets, groups[g], day_total(groups[g], last, last_day_total), last ? sentinel : "", true);
  }
  return out;
}

std::string_view asset_view_slug(AssetView view) {
  switch (view) {
  case AssetView::Favorites:
    return "favorites";
  case AssetView::Archived:
    return "archive";
  case AssetView::Trashed:
    return "trash";
  case AssetView::Active:
  default:
    return "active";
  }
}

AssetView asset_view_from_slug(std::string_view slug) {
  if (slug == "favorites") {
    return AssetView::Favorites;
  }
  if (slug == "archive") {
    return AssetView::Archived;
  }
  if (slug == "trash") {
    return AssetView::Trashed;
  }
  return AssetView::Active;
}

std::string album_card(const Album& album, const std::optional<Asset>& cover, std::uint64_t count) {
  std::string cover_html;
  if (cover.has_value()) {
    cover_html = fmt::format(R"(<img src="/api/assets/{}/thumbnail" alt="" loading="lazy">)", cover->id);
  } else {
    cover_html = fmt::format(R"(<div class="album-cover-placeholder">{}</div>)", icon("album", 40));
  }
  return fmt::format(
      R"(<a class="album-card" href="/albums/{}">
  <div class="album-cover">{}</div>
  <div class="album-info"><div class="album-name">{}</div><div class="album-meta">{} · {}</div></div>
</a>)",
      album.id, cover_html, html_escape(album.name), human_count(count), album.shared ? "Shared" : "Private");
}

std::string asset_viewer(const Config& config, const User& user, const Asset& asset, std::string_view previous_id,
                         std::string_view next_id, bool info_open, bool is_album_context) {
  (void)config;
  (void)user;
  const std::string title = asset.taken_at > 0
                                ? fmt::format("{} · {}", format_long_date(asset.taken_at), format_time(asset.taken_at))
                                : std::string{"Time unknown"};
  const std::string media = asset.kind == AssetKind::Video
                                ? fmt::format(R"(<video class="viewer-media" src="/api/assets/{}/original" controls autoplay playsinline></video>)", asset.id)
                                : fmt::format(R"(<img class="viewer-media" src="/api/assets/{}/preview" alt="{}">)", asset.id,
                                              html_escape(asset.original_name));
  const std::string favorite_class = asset.favorite() ? "favorite active" : "favorite";
  const std::string favorite_icon = asset.favorite() ? icon("favorite", 20) : icon("favorite-outline", 20);
  const std::string archive_action = asset.archived() ? "unarchive" : "archive";
  const std::string archive_title = asset.archived() ? "Unarchive" : "Archive";
  const std::string trash_action = asset.trashed() ? "restore" : "trash";
  const std::string trash_title = asset.trashed() ? "Restore" : "Trash";
  const std::string trash_icon = asset.trashed() ? icon("restore", 20) : icon("trash", 20);
  const std::string trash_confirm = asset.trashed() ? std::string{} : R"(hx-confirm="Move this item to trash?")";
  const std::string permanent_delete =
      asset.trashed()
          ? fmt::format(R"(<form method="post" action="/assets/{}/delete" hx-post="/assets/{}/delete" hx-confirm="Permanently delete this item? This cannot be undone."><input type="hidden" name="back" value="viewer"><button class="icon-button danger" type="submit" title="Delete permanently">{}</button></form>)",
                        asset.id,
                        asset.id, icon("delete-forever", 20))
          : std::string{};
  const std::string exif_rows = [&]() {
    std::string rows;
    const auto row = [&](std::string_view label, const std::string& value) {
      if (value.empty()) {
        return;
      }
      rows += fmt::format(R"(<div class="info-row"><span>{}</span><b>{}</b></div>)", html_escape(label), html_escape(value));
    };
    row("Camera", fmt::format("{} {}", asset.exif.make, asset.exif.model));
    row("Lens", asset.exif.lens);
    row("Exposure", asset.exif.exposure_time);
    if (asset.exif.f_number > 0.0) {
      row("Aperture", fmt::format("f/{:.1f}", asset.exif.f_number));
    }
    if (asset.exif.iso > 0) {
      row("ISO", fmt::format("{}", asset.exif.iso));
    }
    if (asset.exif.focal_length > 0.0) {
      row("Focal length", fmt::format("{:.0f} mm", asset.exif.focal_length));
    }
    row("Dimensions", fmt::format("{} × {} · {}", asset.width, asset.height, human_size(asset.file_size)));
    row("File name", asset.original_name);
    return rows;
  }();
  const std::string location = asset.exif.latitude != 0.0 || asset.exif.longitude != 0.0
                                   ? fmt::format(R"(<div class="map-card"><div class="map-dot">{}</div><div><b>{}</b><span>{:.4f}, {:.4f}</span></div><a target="_blank" rel="noopener" href="https://www.openstreetmap.org/?mlat={:.4f}&mlon={:.4f}#map=13/{:.4f}/{:.4f}">Open map</a></div>)",
                                                 icon("map", 22), html_escape(asset.exif.city.empty() ? "Location" : asset.exif.city), asset.exif.latitude, asset.exif.longitude,
                                                 asset.exif.latitude, asset.exif.longitude, asset.exif.latitude, asset.exif.longitude)
                                   : std::string{};
  return fmt::format(
      R"(<div class="viewer" data-prev="{0}" data-next="{1}">
  <div class="viewer-top">
    <a class="icon-button" href="{2}" title="Back">{3}</a>
    <div class="viewer-title"><b>{4}</b><span>{5}</span></div>
    <div class="viewer-actions">
      <button class="icon-button" type="button" data-toggle-info title="Info">{6}</button>
      <form method="post" action="/assets/{7}/favorite" hx-post="/assets/{7}/favorite"><input type="hidden" name="back" value="viewer"><button class="{8}" type="submit" title="Favorite">{9}</button></form>
      <a class="icon-button" href="/api/assets/{7}/original?download=1" title="Download">{10}</a>
      <a class="icon-button" href="/sharing/new?asset={7}" hx-get="/sharing/new?asset={7}" hx-target="#modal-root" hx-swap="innerHTML" title="Share">{25}</a>
      <form method="post" action="/assets/{7}/{21}" hx-post="/assets/{7}/{21}"><input type="hidden" name="back" value="viewer"><button class="icon-button" type="submit" title="{22}">{11}</button></form>
      <form method="post" action="/assets/{7}/{23}" hx-post="/assets/{7}/{23}" {28}><input type="hidden" name="back" value="viewer"><button class="icon-button danger" type="submit" title="{24}">{26}</button></form>
      {27}
    </div>
  </div>
  <div class="viewer-stage">{13}</div>
  {14}
  {15}
  <aside class="info-panel{16}" id="info-panel">
    <div class="info-head"><h3>Details</h3><button class="icon-button" type="button" data-close-info>{17}</button></div>
    <div class="info-section">{18}</div>
    <div class="info-section"><h4>Location</h4>{19}<button class="btn small" type="button" hx-get="/assets/{7}/location" hx-target="#modal-root" hx-swap="innerHTML">{29} Set location</button></div>
    <div class="info-section"><h4>Path</h4><div class="info-path">{20}</div></div>
  </aside>
</div>)",
      previous_id, next_id, is_album_context ? "/albums" : "/photos", icon("back", 22), html_escape(title),
      html_escape(asset.original_name), icon("info", 20), asset.id, favorite_class, favorite_icon, icon("download", 20),
      asset.archived() ? icon("archive", 20) : icon("archive", 20), icon("trash", 20), media,
      previous_id.empty() ? std::string{}
                          : fmt::format(R"(<a class="viewer-nav prev" href="/photos/{}" title="Previous">{}</a>)", previous_id, icon("back", 28)),
      next_id.empty() ? std::string{}
                      : fmt::format(R"(<a class="viewer-nav next" href="/photos/{}" title="Next">{}</a>)", next_id, icon("next", 28)),
      info_open ? " open" : "", icon("close", 18), exif_rows, location, html_escape(asset.original_path),
      archive_action, archive_title, trash_action, trash_title, icon("sharing", 20), trash_icon, permanent_delete,
      trash_confirm, icon("map", 16));
}

std::string_view app_css() { return asset_view(k_app_css); }

std::string_view app_js() { return asset_view(k_app_js); }
std::string_view htmx_js() { return asset_view(k_htmx_js); }
std::string_view leaflet_js() { return asset_view(k_leaflet_js); }
std::string_view leaflet_css() { return asset_view(k_leaflet_css); }
std::string_view markercluster_js() { return asset_view(k_markercluster_js); }
std::string_view markercluster_css() { return asset_view(k_markercluster_css); }
std::string_view map_js() { return asset_view(k_map_js); }

std::string_view icon_svg() { return asset_view(k_icon_svg); }

} // namespace hyperpix
