#pragma once

/// Small, dependency-light utilities shared by the server: time formatting,
/// HTML/URL/JSON escaping, query and cookie parsing, MIME detection, and the
/// HTTP request/response value types exchanged with the kiwaii layer.

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <tl/expected.hpp>

namespace hyperpix {

template <class T> using Result = tl::expected<T, std::string>;
using VoidResult = tl::expected<void, std::string>;

/// Milliseconds since the Unix epoch.
[[nodiscard]] std::int64_t now_ms();

/// UTC calendar helpers. Months are 1-based.
struct DateTime {
  std::int32_t year = 1970;
  std::int32_t month = 1;
  std::int32_t day = 1;
  std::int32_t hour = 0;
  std::int32_t minute = 0;
  std::int32_t second = 0;
  std::int32_t weekday = 0; // 0 = Sunday
};
[[nodiscard]] DateTime to_datetime(std::int64_t epoch_ms);
[[nodiscard]] std::string format_iso_date(std::int64_t epoch_ms);       // 2024-03-08
[[nodiscard]] std::string format_time(std::int64_t epoch_ms);          // 14:32
[[nodiscard]] std::string format_long_date(std::int64_t epoch_ms);     // Friday, March 8, 2024
[[nodiscard]] std::string format_compact_date(std::int64_t epoch_ms);  // Mar 8, 2024
/// UTC day index of a timestamp; the key the timeline groups by.
[[nodiscard]] std::int64_t day_number(std::int64_t epoch_ms);
[[nodiscard]] std::string day_label(std::int64_t epoch_ms);            // Today / Yesterday / March 8, 2024
[[nodiscard]] std::string month_label(std::int64_t epoch_ms);          // March 2024
[[nodiscard]] std::string month_day_label(std::int64_t epoch_ms);      // March 8

/// Escapes text for an HTML text node or a quoted attribute.
[[nodiscard]] std::string html_escape(std::string_view text);
/// Escapes text for a double-quoted JSON string.
[[nodiscard]] std::string json_escape(std::string_view text);

[[nodiscard]] std::string url_decode(std::string_view text);
[[nodiscard]] std::string url_encode(std::string_view text);
[[nodiscard]] std::string to_lower(std::string_view text);
[[nodiscard]] std::string trim(std::string_view text);
[[nodiscard]] bool starts_with(std::string_view text, std::string_view prefix);
[[nodiscard]] bool ends_with(std::string_view text, std::string_view suffix);
[[nodiscard]] std::vector<std::string> split(std::string_view text, char separator);
[[nodiscard]] std::string join(const std::vector<std::string>& parts, std::string_view separator);

/// Parses an application/x-www-form-urlencoded string (and query strings).
[[nodiscard]] std::unordered_map<std::string, std::string> parse_form(std::string_view text);
/// Parses a form/query preserving repeated keys (e.g. multiple checkboxes).
[[nodiscard]] std::vector<std::pair<std::string, std::string>> parse_pairs(std::string_view text);
/// Parses a Cookie request header.
[[nodiscard]] std::unordered_map<std::string, std::string> parse_cookies(std::string_view text);
/// Parses a single cookie value from a Cookie header.
[[nodiscard]] std::optional<std::string> cookie_value(std::string_view cookie_header, std::string_view name);

/// Strict-ish email validation: a single '@', a non-empty local part and a
/// dotted domain, no whitespace/control characters.
[[nodiscard]] bool is_valid_email(std::string_view text);

/// Guesses a MIME type from a file name or path.
[[nodiscard]] std::string mime_type_for(std::string_view name);
/// Lowercase extension without the dot ("jpg").
[[nodiscard]] std::string file_extension(std::string_view name);
[[nodiscard]] std::string human_size(std::uint64_t bytes);
[[nodiscard]] std::string human_count(std::uint64_t count);

/// A request copied out of the kiwaii arena so it can cross a thread boundary.
struct HttpRequest {
  std::string method;
  std::string path;
  std::string query;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  std::unordered_map<std::string, std::string> cookies;
  std::unordered_map<std::string, std::string> query_params;

  [[nodiscard]] std::optional<std::string> header(std::string_view name) const;
  [[nodiscard]] std::string param(std::string_view name, std::string_view fallback = {}) const;
  [[nodiscard]] std::string cookie(std::string_view name) const;
  [[nodiscard]] bool wants_json() const;
};

/// A response value produced on a worker and serialized by kiwaii later.
struct HttpResponse {
  std::uint16_t status = 200;
  std::string content_type = "text/html; charset=utf-8";
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;

  static HttpResponse html(std::uint16_t status, std::string body);
  static HttpResponse json(std::uint16_t status, std::string body);
  static HttpResponse text(std::uint16_t status, std::string body);
  static HttpResponse redirect(std::string location, std::string cookie = {});
  static HttpResponse bytes(std::uint16_t status, std::string body, std::string content_type,
                            std::string disposition = {});
};

/// Formats an RFC 6265 Set-Cookie value.
[[nodiscard]] std::string make_cookie(std::string_view name, std::string_view value,
                                      std::string_view path = "/", std::int64_t max_age_seconds = 0,
                                      bool http_only = true);

} // namespace hyperpix
