#include "util.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <ctime>

#include <fmt/format.h>

namespace hyperpix {

namespace {

constexpr std::array<std::string_view, 12> k_months = {"January", "February", "March",     "April"  , "May",     "June",
                                                      "July",    "August",   "September", "October", "November", "December"};
constexpr std::array<std::string_view, 12> k_months_short = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr std::array<std::string_view, 7> k_weekdays = {"Sunday", "Monday", "Tuesday", "Wednesday",
                                                       "Thursday", "Friday", "Saturday"};

std::int64_t day_number(std::int64_t epoch_ms) {
  const std::int64_t seconds = epoch_ms / 1000;
  return seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
}

bool ascii_case_equal(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::uint64_t i = 0; i < a.size(); i += 1) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

std::int32_t hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

} // namespace

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

DateTime to_datetime(std::int64_t epoch_ms) {
  const std::time_t seconds = static_cast<std::time_t>(epoch_ms / 1000);
  std::tm tm{};
  gmtime_r(&seconds, &tm);
  return DateTime{.year = tm.tm_year + 1900,
                  .month = tm.tm_mon + 1,
                  .day = tm.tm_mday,
                  .hour = tm.tm_hour,
                  .minute = tm.tm_min,
                  .second = tm.tm_sec,
                  .weekday = tm.tm_wday};
}

std::string format_iso_date(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{:04}-{:02}-{:02}", dt.year, dt.month, dt.day);
}

std::string format_time(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{:02}:{:02}", dt.hour, dt.minute);
}

std::string format_long_date(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{}, {} {}, {}", k_weekdays[static_cast<std::uint64_t>(dt.weekday)], k_months[static_cast<std::uint64_t>(dt.month - 1)],
                     dt.day, dt.year);
}

std::string format_compact_date(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{} {}, {}", k_months_short[static_cast<std::uint64_t>(dt.month - 1)], dt.day, dt.year);
}

std::string day_label(std::int64_t epoch_ms) {
  if (epoch_ms <= 0) {
    return "Time unknown";
  }
  const std::int64_t today = day_number(now_ms());
  const std::int64_t day = day_number(epoch_ms);
  if (day == today) {
    return "Today";
  }
  if (day == today - 1) {
    return "Yesterday";
  }
  const DateTime dt = to_datetime(epoch_ms);
  if (dt.year == to_datetime(now_ms()).year) {
    return fmt::format("{} {}", k_months[static_cast<std::uint64_t>(dt.month - 1)], dt.day);
  }
  return fmt::format("{} {}, {}", k_months[static_cast<std::uint64_t>(dt.month - 1)], dt.day, dt.year);
}

std::string month_label(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{} {}", k_months[static_cast<std::uint64_t>(dt.month - 1)], dt.year);
}

std::string month_day_label(std::int64_t epoch_ms) {
  const DateTime dt = to_datetime(epoch_ms);
  return fmt::format("{} {}", k_months[static_cast<std::uint64_t>(dt.month - 1)], dt.day);
}

std::string html_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 16);
  for (const char c : text) {
    switch (c) {
    case '&': out += "&amp;"; break;
    case '<': out += "&lt;"; break;
    case '>': out += "&gt;"; break;
    case '"': out += "&quot;"; break;
    case '\'': out += "&#39;"; break;
    default: out.push_back(c);
    }
  }
  return out;
}

std::string json_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 16);
  for (std::uint64_t i = 0; i < text.size(); i += 1) {
    const char c = text[i];
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    // escaped so JSON inlined in a <script> block cannot break out of it
    case '<': out += "\\u003c"; break;
    case '>': out += "\\u003e"; break;
    case '&': out += "\\u0026"; break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        out += fmt::format("\\u{:04x}", static_cast<std::uint32_t>(static_cast<unsigned char>(c)));
      } else if (static_cast<unsigned char>(c) == 0xE2 && i + 2 < text.size() &&
                 static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                 (static_cast<unsigned char>(text[i + 2]) == 0xA8 ||
                  static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
        out += static_cast<unsigned char>(text[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
        i += 2;
      } else {
        out.push_back(c);
      }
    }
  }
  return out;
}

std::string url_decode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::uint64_t i = 0; i < text.size(); i += 1) {
    if (text[i] == '%' && i + 2 < text.size()) {
      const std::int32_t hi = hex_value(text[i + 1]);
      const std::int32_t lo = hex_value(text[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(text[i] == '+' ? ' ' : text[i]);
  }
  return out;
}

std::string url_encode(std::string_view text) {
  static constexpr std::string_view k_hex = "0123456789ABCDEF";
  std::string out;
  for (const char c : text) {
    const auto u = static_cast<unsigned char>(c);
    if (std::isalnum(u) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(c);
    } else {
      out.push_back('%');
      out.push_back(k_hex[u >> 4]);
      out.push_back(k_hex[u & 0x0F]);
    }
  }
  return out;
}

std::string to_lower(std::string_view text) {
  std::string out{text};
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string trim(std::string_view text) {
  std::uint64_t begin = 0;
  std::uint64_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
    begin += 1;
  }
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    end -= 1;
  }
  return std::string{text.substr(static_cast<std::size_t>(begin), static_cast<std::size_t>(end - begin))};
}

bool starts_with(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool ends_with(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::vector<std::string> split(std::string_view text, char separator) {
  std::vector<std::string> parts;
  std::uint64_t start = 0;
  for (std::uint64_t i = 0; i <= text.size(); i += 1) {
    if (i == text.size() || text[i] == separator) {
      parts.emplace_back(text.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(i - start)));
      start = i + 1;
    }
  }
  return parts;
}

std::string join(const std::vector<std::string>& parts, std::string_view separator) {
  std::string out;
  for (std::uint64_t i = 0; i < parts.size(); i += 1) {
    if (i != 0) {
      out += separator;
    }
    out += parts[i];
  }
  return out;
}

std::unordered_map<std::string, std::string> parse_form(std::string_view text) {
  std::unordered_map<std::string, std::string> values;
  for (const auto& pair : split(text, '&')) {
    const auto eq = pair.find('=');
    if (eq == std::string::npos) {
      if (!pair.empty()) {
        values.emplace(url_decode(pair), "");
      }
    } else {
      values.emplace(url_decode(std::string_view{pair}.substr(0, eq)),
                    url_decode(std::string_view{pair}.substr(eq + 1)));
    }
  }
  return values;
}

std::vector<std::pair<std::string, std::string>> parse_pairs(std::string_view text) {
  std::vector<std::pair<std::string, std::string>> values;
  for (const auto& pair : split(text, '&')) {
    const auto eq = pair.find('=');
    if (eq == std::string::npos) {
      if (!pair.empty()) {
        values.emplace_back(url_decode(pair), "");
      }
    } else {
      values.emplace_back(url_decode(std::string_view{pair}.substr(0, eq)),
                          url_decode(std::string_view{pair}.substr(eq + 1)));
    }
  }
  return values;
}

std::unordered_map<std::string, std::string> parse_cookies(std::string_view text) {
  std::unordered_map<std::string, std::string> values;
  for (const auto& pair : split(text, ';')) {
    const auto eq = pair.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    values.emplace(trim(std::string_view{pair}.substr(0, eq)), trim(std::string_view{pair}.substr(eq + 1)));
  }
  return values;
}

std::optional<std::string> cookie_value(std::string_view cookie_header, std::string_view name) {
  const auto values = parse_cookies(cookie_header);
  const auto it = values.find(std::string{name});
  if (it == values.end()) {
    return std::nullopt;
  }
  return it->second;
}

bool is_valid_email(std::string_view text) {
  if (text.empty() || text.size() > 254) {
    return false;
  }
  for (const char c : text) {
    if (std::isspace(static_cast<unsigned char>(c)) != 0 || static_cast<unsigned char>(c) < 0x20) {
      return false;
    }
  }
  const auto at = text.find('@');
  if (at == std::string_view::npos || at == 0 || at + 1 >= text.size()) {
    return false;
  }
  if (text.find('@', at + 1) != std::string_view::npos) {
    return false; // exactly one '@'
  }
  const std::string_view local = text.substr(0, at);
  const std::string_view domain = text.substr(at + 1);
  if (local.empty() || domain.empty() || local.front() == '.' || local.back() == '.' ||
      local.find("..") != std::string_view::npos) {
    return false;
  }
  if (domain.front() == '.' || domain.back() == '.' || domain.find("..") != std::string_view::npos ||
      domain.find('.') == std::string_view::npos) {
    return false;
  }
  return true;
}

std::string mime_type_for(std::string_view name) {
  const std::string ext = file_extension(name);
  static const std::unordered_map<std::string, std::string> k_types = {
      {"jpg", "image/jpeg"},   {"jpeg", "image/jpeg"},  {"png", "image/png"},   {"gif", "image/gif"},
      {"webp", "image/webp"}, {"avif", "image/avif"}, {"heic", "image/heic"}, {"heif", "image/heif"},
      {"jxl", "image/jxl"},
      {"tif", "image/tiff"},  {"tiff", "image/tiff"}, {"bmp", "image/bmp"},   {"svg", "image/svg+xml"},
      {"mp4", "video/mp4"},    {"mov", "video/quicktime"}, {"m4v", "video/x-m4v"},
      {"webm", "video/webm"}, {"3gp", "video/3gpp"},   {"avi", "video/x-msvideo"},
      {"mp3", "audio/mpeg"},   {"wav", "audio/wav"},     {"flac", "audio/flac"},
      {"css", "text/css"},     {"js", "text/javascript"}, {"html", "text/html"}, {"json", "application/json"},
      {"svg", "image/svg+xml"}, {"ico", "image/x-icon"}, {"pdf", "application/pdf"},
  };
  const auto it = k_types.find(ext);
  return it == k_types.end() ? "application/octet-stream" : it->second;
}

std::string file_extension(std::string_view name) {
  const auto slash = name.find_last_of("/\\");
  const auto dot = name.find_last_of('.');
  if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
    return {};
  }
  return to_lower(name.substr(dot + 1));
}

std::string human_size(std::uint64_t bytes) {
  static constexpr std::array<std::string_view, 5> k_units = {"B", "KiB", "MiB", "GiB", "TiB"};
  double value = static_cast<double>(bytes);
  std::uint64_t unit = 0;
  while (value >= 1024.0 && unit + 1 < std::size(k_units)) {
    value /= 1024.0;
    unit += 1;
  }
  if (unit == 0) {
    return fmt::format("{} B", bytes);
  }
  return fmt::format("{:.1f} {}", value, k_units[unit]);
}

std::string human_count(std::uint64_t count) {
  std::string digits = fmt::format("{}", count);
  std::string out;
  for (std::uint64_t i = 0; i < digits.size(); i += 1) {
    if (i != 0 && (digits.size() - i) % 3 == 0) {
      out.push_back(',');
    }
    out.push_back(digits[i]);
  }
  return out;
}

std::optional<std::string> HttpRequest::header(std::string_view name) const {
  for (const auto& [key, value] : headers) {
    if (ascii_case_equal(key, name)) {
      return value;
    }
  }
  return std::nullopt;
}

std::string HttpRequest::param(std::string_view name, std::string_view fallback) const {
  const auto it = query_params.find(std::string{name});
  return it == query_params.end() ? std::string{fallback} : it->second;
}

std::string HttpRequest::cookie(std::string_view name) const {
  const auto it = cookies.find(std::string{name});
  return it == cookies.end() ? std::string{} : it->second;
}

bool HttpRequest::wants_json() const {
  const auto accept = header("accept").value_or("");
  if (accept.find("application/json") != std::string::npos) {
    return true;
  }
  if (starts_with(path, "/api/")) {
    return true;
  }
  return ends_with(path, ".json");
}

HttpResponse HttpResponse::html(std::uint16_t status, std::string body) {
  return HttpResponse{.status = status, .content_type = "text/html; charset=utf-8", .body = std::move(body), .headers = {}};
}

HttpResponse HttpResponse::json(std::uint16_t status, std::string body) {
  return HttpResponse{.status = status,
                      .content_type = "application/json; charset=utf-8",
                      .body = fmt::format("{{\"data\":{}}}", body),
                      .headers = {}};
}

HttpResponse HttpResponse::text(std::uint16_t status, std::string body) {
  return HttpResponse{.status = status, .content_type = "text/plain; charset=utf-8", .body = std::move(body), .headers = {}};
}

HttpResponse HttpResponse::redirect(std::string location, std::string cookie) {
  HttpResponse out{.status = 303, .content_type = "text/plain; charset=utf-8", .body = "", .headers = {}};
  out.headers.emplace_back("location", std::move(location));
  if (!cookie.empty()) {
    out.headers.emplace_back("set-cookie", std::move(cookie));
  }
  return out;
}

HttpResponse HttpResponse::bytes(std::uint16_t status, std::string body, std::string content_type,
                                 std::string disposition) {
  HttpResponse out{.status = status, .content_type = std::move(content_type), .body = std::move(body), .headers = {}};
  if (!disposition.empty()) {
    out.headers.emplace_back("content-disposition", std::move(disposition));
  }
  out.headers.emplace_back("cache-control", "private, max-age=86400");
  return out;
}

std::string make_cookie(std::string_view name, std::string_view value, std::string_view path,
                        std::int64_t max_age_seconds, bool http_only) {
  std::string out = fmt::format("{}={}; Path={}; SameSite=Lax", name, value, path);
  if (http_only) {
    out += "; HttpOnly";
  }
  if (max_age_seconds != 0) {
    out += fmt::format("; Max-Age={}", max_age_seconds);
  }
  return out;
}

} // namespace hyperpix
