#include "metadata.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <limits>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include <libexif/exif-data.h>
#include <libexif/exif-entry.h>
#include <libexif/exif-format.h>
#include <libexif/exif-tag.h>
#include <libexif/exif-utils.h>

#include <fmt/format.h>

#include "runtime.hpp"

namespace hyperpix {

namespace {

// libexif does not name every tag we need; the raw EXIF ids are stable.
constexpr ExifTag k_exif_tag_image_height = static_cast<ExifTag>(0x0101);
constexpr ExifTag k_exif_tag_offset_time_original = static_cast<ExifTag>(0x9011);
constexpr ExifTag k_exif_tag_sub_sec_time_original = static_cast<ExifTag>(0x9291);
constexpr ExifTag k_exif_tag_sub_sec_time_digitized = static_cast<ExifTag>(0x9292);
constexpr ExifTag k_exif_tag_image_unique_id = static_cast<ExifTag>(0xA420);

/// Local wall-clock decomposition of an EXIF timestamp.
struct WallTime {
  std::int32_t year = 0;
  std::int32_t month = 0;
  std::int32_t day = 0;
  std::int32_t hour = 0;
  std::int32_t minute = 0;
  std::int32_t second = 0;
};

// --- little helpers ---------------------------------------------------------

/// True when the `width` bytes starting at `offset` fit inside `buffer`. The
/// subtraction form never overflows, unlike `offset + width > size`.
[[nodiscard]] bool in_bounds(std::string_view buffer, std::size_t offset, std::size_t width) {
  return offset <= buffer.size() && width <= buffer.size() - offset;
}

/// Big-endian readers over an untrusted buffer. A field that runs past the end
/// yields 0 instead of reading out of bounds, so a malformed picture degrades to
/// neutral values rather than undefined behaviour.
std::uint16_t be16(std::string_view buffer, std::size_t offset) {
  if (!in_bounds(buffer, offset, 2)) {
    return 0;
  }
  return static_cast<std::uint16_t>((static_cast<std::uint8_t>(buffer[offset]) << 8) |
                                    static_cast<std::uint8_t>(buffer[offset + 1]));
}

std::uint32_t be32(std::string_view buffer, std::size_t offset) {
  if (!in_bounds(buffer, offset, 4)) {
    return 0;
  }
  return (static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[offset])) << 24) |
         (static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[offset + 1])) << 16) |
         (static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[offset + 2])) << 8) |
         static_cast<std::uint32_t>(static_cast<std::uint8_t>(buffer[offset + 3]));
}

std::uint64_t be64(std::string_view buffer, std::size_t offset) {
  if (!in_bounds(buffer, offset, 8)) {
    return 0;
  }
  return (static_cast<std::uint64_t>(be32(buffer, offset)) << 32) | be32(buffer, offset + 4);
}

/// Parses one trimmed decimal field. Returns `std::nullopt` when the field is
/// empty or carries trailing garbage (no exception, unlike `std::stoi`).
std::optional<std::int32_t> parse_int_field(std::string_view input) {
  // Keep the trimmed copy alive: `trim` returns a temporary std::string, and a
  // string_view over it would dangle at the end of the full expression.
  const std::string text = trim(input);
  std::int32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

// --- EXIF accessors ---------------------------------------------------------

std::string exif_string(ExifData* data, ExifTag tag) {
  if (data == nullptr) {
    return {};
  }
  ExifEntry* entry = exif_data_get_entry(data, tag);
  if (entry == nullptr) {
    return {};
  }
  std::array<char, 256> buffer{};
  exif_entry_get_value(entry, buffer.data(), static_cast<unsigned int>(buffer.size())); // C API boundary
  buffer.back() = '\0'; // libexif may not terminate a value truncated to the buffer
  return trim(buffer.data());
}

std::optional<double> exif_double(ExifData* data, ExifTag tag) {
  ExifEntry* entry = exif_data_get_entry(data, tag);
  if (entry == nullptr || entry->data == nullptr) {
    return std::nullopt;
  }
  const unsigned int width = exif_format_get_size(entry->format); // C API boundary
  if (width == 0 || entry->size < width) {
    return std::nullopt; // malformed entry: the value would be read out of bounds
  }
  const ExifByteOrder order = exif_data_get_byte_order(data);
  if (entry->format == EXIF_FORMAT_RATIONAL) {
    const ExifRational value = exif_get_rational(entry->data, order);
    if (value.denominator == 0) {
      return std::nullopt;
    }
    return static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
  }
  if (entry->format == EXIF_FORMAT_SRATIONAL) {
    const ExifSRational value = exif_get_srational(entry->data, order);
    if (value.denominator == 0) {
      return std::nullopt;
    }
    return static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
  }
  return std::nullopt;
}

std::optional<std::int32_t> exif_integer(ExifData* data, ExifTag tag) {
  ExifEntry* entry = exif_data_get_entry(data, tag);
  if (entry != nullptr && entry->data != nullptr) {
    const unsigned int width = exif_format_get_size(entry->format); // C API boundary
    if (width != 0 && entry->size >= width) {
      const ExifByteOrder order = exif_data_get_byte_order(data);
      switch (entry->format) {
      case EXIF_FORMAT_BYTE:
        return static_cast<std::int32_t>(entry->data[0]);
      case EXIF_FORMAT_SHORT:
        return static_cast<std::int32_t>(exif_get_short(entry->data, order));
      case EXIF_FORMAT_LONG:
        return static_cast<std::int32_t>(exif_get_long(entry->data, order));
      case EXIF_FORMAT_SLONG:
        return exif_get_slong(entry->data, order);
      default:
        break;
      }
    }
  }
  // Textual (ASCII-typed) entries fall back to a non-throwing parse.
  const std::string text = exif_string(data, tag);
  std::int32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

/// Reads a (lat/long) DMS triple and applies the N/E/S/W reference sign.
std::optional<double> exif_gps_coordinate(ExifData* data, ExifTag coordinate_tag, ExifTag reference_tag,
                                          std::string_view negative) {
  ExifEntry* entry = exif_data_get_entry(data, coordinate_tag);
  if (entry == nullptr || entry->data == nullptr || entry->components < 3 ||
      entry->format != EXIF_FORMAT_RATIONAL) {
    return std::nullopt;
  }
  const ExifByteOrder order = exif_data_get_byte_order(data);
  const unsigned int component_size = exif_format_get_size(entry->format); // C API boundary
  if (component_size == 0 || entry->size < 3U * component_size) {
    return std::nullopt;
  }
  auto component = [&](std::size_t index) -> double {
    const ExifRational value = exif_get_rational(entry->data + index * component_size, order);
    return value.denominator == 0 ? 0.0 : static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
  };
  double coordinate = component(0) + component(1) / 60.0 + component(2) / 3600.0;
  const std::string reference = exif_string(data, reference_tag);
  if (reference == negative) {
    coordinate = -coordinate;
  }
  return coordinate;
}

/// Reads the GPS UTC timestamp (date stamp + time stamp) as a Unix time.
std::optional<std::int64_t> exif_gps_utc(ExifData* data) {
  const std::string date = exif_string(data, static_cast<ExifTag>(EXIF_TAG_GPS_DATE_STAMP));
  ExifEntry* entry = exif_data_get_entry(data, static_cast<ExifTag>(EXIF_TAG_GPS_TIME_STAMP));
  if (date.empty() || entry == nullptr || entry->data == nullptr || entry->components < 3 ||
      entry->format != EXIF_FORMAT_RATIONAL) {
    return std::nullopt;
  }
  const std::vector<std::string> parts = split(date, ':');
  if (parts.size() != 3) {
    return std::nullopt;
  }
  const auto year = parse_int_field(parts[0]);
  const auto month = parse_int_field(parts[1]);
  const auto day = parse_int_field(parts[2]);
  if (!year.has_value() || !month.has_value() || !day.has_value()) {
    return std::nullopt;
  }
  const ExifByteOrder order = exif_data_get_byte_order(data);
  const unsigned int size = exif_format_get_size(entry->format); // C API boundary
  if (size == 0 || entry->size < 3U * size) {
    return std::nullopt;
  }
  auto component = [&](std::size_t index) -> double {
    const ExifRational value = exif_get_rational(entry->data + index * size, order);
    return value.denominator == 0 ? 0.0 : static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
  };
  std::tm tm{}; // C API boundary (struct tm)
  tm.tm_year = static_cast<int>(*year) - 1900;
  tm.tm_mon = static_cast<int>(*month) - 1;
  tm.tm_mday = static_cast<int>(*day);
  tm.tm_hour = static_cast<int>(component(0));
  tm.tm_min = static_cast<int>(component(1));
  tm.tm_sec = static_cast<int>(component(2));
  return static_cast<std::int64_t>(timegm(&tm)); // C API boundary
}

// --- Apple maker note -------------------------------------------------------

/// Parses the `FocusDistanceRange` (tag 0x000c, two rationals) of an Apple
/// maker note. libexif keeps the maker note raw because it does not know the
/// proprietary Apple layout: "Apple iOS\0" + 2 bytes + "MM"/"II" + count + IFD.
std::optional<FocusDistance> parse_apple_focus_distance(std::span<const std::uint8_t> maker_note) {
  if (maker_note.size() < 16 || std::memcmp(maker_note.data(), "Apple iOS", 9) != 0 || maker_note[9] != '\0') {
    return std::nullopt;
  }
  bool big_endian = false;
  if (maker_note[12] == 'M' && maker_note[13] == 'M') {
    big_endian = true;
  } else if (maker_note[12] == 'I' && maker_note[13] == 'I') {
    big_endian = false;
  } else {
    return std::nullopt;
  }
  auto read16 = [&](std::size_t offset) -> std::uint16_t {
    const std::uint16_t hi = maker_note[offset];
    const std::uint16_t lo = maker_note[offset + 1];
    return big_endian ? static_cast<std::uint16_t>((hi << 8) | lo) : static_cast<std::uint16_t>((lo << 8) | hi);
  };
  auto read32 = [&](std::size_t offset) -> std::uint32_t {
    const std::uint32_t b0 = maker_note[offset];
    const std::uint32_t b1 = maker_note[offset + 1];
    const std::uint32_t b2 = maker_note[offset + 2];
    const std::uint32_t b3 = maker_note[offset + 3];
    return big_endian ? ((b0 << 24) | (b1 << 16) | (b2 << 8) | b3) : ((b3 << 24) | (b2 << 16) | (b1 << 8) | b0);
  };
  const std::size_t count = read16(14);
  for (std::size_t index = 0; index < count; index += 1) {
    const std::size_t entry = 16 + index * 12;
    if (entry + 12 > maker_note.size()) {
      break;
    }
    const std::uint16_t tag = read16(entry);
    const std::uint16_t format = read16(entry + 2);
    const std::uint32_t components = read32(entry + 4);
    const std::uint32_t value_offset = read32(entry + 8);
    if (tag != 0x000c || components < 2 || static_cast<std::size_t>(value_offset) > maker_note.size() ||
        maker_note.size() - static_cast<std::size_t>(value_offset) < 16) {
      continue;
    }
    if (format != EXIF_FORMAT_RATIONAL && format != EXIF_FORMAT_SRATIONAL) {
      continue;
    }
    auto rational = [&](std::size_t offset) -> double {
      const std::uint32_t numerator = read32(offset);
      const std::uint32_t denominator = read32(offset + 4);
      if (denominator == 0) {
        return 0.0;
      }
      if (format == EXIF_FORMAT_SRATIONAL) {
        return static_cast<double>(static_cast<std::int32_t>(numerator)) /
               static_cast<double>(static_cast<std::int32_t>(denominator));
      }
      return static_cast<double>(numerator) / static_cast<double>(denominator);
    };
    const double first = rational(value_offset);
    const double second = rational(value_offset + 8);
    if (first <= 0.0 || second <= 0.0) {
      continue;
    }
    FocusDistance distance;
    distance.min_meters = std::min(first, second);
    distance.max_meters = std::max(first, second);
    distance.valid = true;
    return distance;
  }
  return std::nullopt;
}

// --- HEIF / ISO-BMFF --------------------------------------------------------

struct BoxSpan {
  std::string_view type;
  std::size_t begin = 0; // first payload byte
  std::size_t end = 0;   // one past the last payload byte
};

/// Iterates the sibling boxes of the byte range [begin, end).
std::vector<BoxSpan> parse_boxes(std::string_view bytes, std::size_t begin, std::size_t end) {
  std::vector<BoxSpan> boxes;
  std::size_t position = begin;
  while (position + 8 <= end) {
    const std::uint32_t size = be32(bytes, position);
    const std::string_view type = bytes.substr(position + 4, 4);
    std::size_t header = 8;
    std::uint64_t box_size = size;
    if (size == 1) {
      if (position + 16 > end) {
        break;
      }
      box_size = be64(bytes, position + 8);
      header = 16;
    } else if (size == 0) {
      box_size = end - position;
    }
    if (box_size < header || position + box_size > end) {
      break;
    }
    boxes.push_back(BoxSpan{.type = type, .begin = position + header, .end = position + static_cast<std::size_t>(box_size)});
    position += static_cast<std::size_t>(box_size);
  }
  return boxes;
}

std::optional<BoxSpan> find_box(const std::vector<BoxSpan>& boxes, std::string_view type) {
  for (const auto& box : boxes) {
    if (box.type == type) {
      return box;
    }
  }
  return std::nullopt;
}

std::optional<BoxSpan> find_meta_box(std::string_view bytes) {
  for (const auto& box : parse_boxes(bytes, 0, bytes.size())) {
    if (box.type == "meta") {
      return box;
    }
  }
  return std::nullopt;
}

/// Extracts the "Exif\0\0…" block of a HEIC/HEIF file, or an empty string.
std::string heif_exif_block(std::string_view bytes) {
  const auto meta = find_meta_box(bytes);
  if (!meta.has_value()) {
    return {};
  }
  // `meta` is a FullBox: its payload starts with a 4-byte version/flags.
  const std::vector<BoxSpan> children = parse_boxes(bytes, meta->begin + 4, meta->end);

  std::uint32_t exif_item = 0;
  if (const auto iinf = find_box(children, "iinf"); iinf.has_value() && iinf->begin < iinf->end) {
    const std::uint8_t version = static_cast<std::uint8_t>(bytes[iinf->begin]);
    std::size_t position = iinf->begin + 4;
    if (version == 0) {
      if (position + 2 > iinf->end) {
        return {};
      }
      position += 2; // entry_count (the infe boxes are walked directly)
    } else {
      if (position + 4 > iinf->end) {
        return {};
      }
      position += 4; // entry_count, 32-bit for version >= 1
    }
    for (const auto& entry : parse_boxes(bytes, position, iinf->end)) {
      if (entry.type != "infe" || entry.begin + 4 > entry.end) {
        continue;
      }
      const std::uint8_t entry_version = static_cast<std::uint8_t>(bytes[entry.begin]);
      std::size_t cursor = entry.begin + 4;
      if (cursor + 4 > entry.end) {
        continue;
      }
      const std::uint32_t item_id = be16(bytes, cursor);
      cursor += 4; // item_id + protection index
      if (entry_version >= 2) {
        if (cursor + 4 > entry.end) {
          continue;
        }
        const std::string_view item_type = bytes.substr(cursor, 4);
        if (item_type == "Exif") {
          exif_item = item_id;
        }
      }
    }
  }
  if (exif_item == 0) {
    return {};
  }

  const auto iloc = find_box(children, "iloc");
  if (!iloc.has_value() || iloc->begin + 6 > iloc->end) {
    return {};
  }
  const std::uint8_t version = static_cast<std::uint8_t>(bytes[iloc->begin]);
  const std::uint8_t size_byte = static_cast<std::uint8_t>(bytes[iloc->begin + 4]);
  const std::uint8_t base_byte = static_cast<std::uint8_t>(bytes[iloc->begin + 5]);
  const std::uint8_t offset_size = static_cast<std::uint8_t>(size_byte >> 4);
  const std::uint8_t length_size = static_cast<std::uint8_t>(size_byte & 0x0f);
  const std::uint8_t base_offset_size = static_cast<std::uint8_t>(base_byte >> 4);
  const std::uint8_t index_size = (version == 1 || version == 2) ? static_cast<std::uint8_t>(base_byte & 0x0f) : 0;

  std::size_t position = iloc->begin + 6;
  auto read_field = [&](std::uint8_t width) -> std::uint64_t {
    std::uint64_t value = 0;
    for (std::uint8_t i = 0; i < width; i += 1) {
      value = (value << 8) | static_cast<std::uint8_t>(bytes[position + i]);
    }
    position += width;
    return value;
  };
  auto room = [&](std::size_t need) { return position + need <= iloc->end; };

  std::uint32_t item_count = 0;
  if (version < 2) {
    if (!room(2)) {
      return {};
    }
    item_count = static_cast<std::uint32_t>(read_field(2));
  } else {
    if (!room(4)) {
      return {};
    }
    item_count = static_cast<std::uint32_t>(read_field(4));
  }

  std::string item;
  for (std::uint32_t i = 0; i < item_count; i += 1) {
    if (!room(version < 2 ? 2 : 4)) {
      break;
    }
    const std::uint32_t item_id = static_cast<std::uint32_t>(read_field(version < 2 ? 2 : 4));
    std::uint16_t construction_method = 0;
    if (version == 1 || version == 2) {
      if (!room(2)) {
        break;
      }
      construction_method = static_cast<std::uint16_t>(read_field(2));
    }
    if (!room(2 + base_offset_size + 2)) {
      break;
    }
    (void)read_field(2); // data_reference_index
    const std::uint64_t base_offset = read_field(base_offset_size);
    const std::uint16_t extent_count = static_cast<std::uint16_t>(read_field(2));
    struct Extent {
      std::uint64_t offset = 0;
      std::uint64_t length = 0;
    };
    std::vector<Extent> extents;
    bool malformed = false;
    for (std::uint16_t extent = 0; extent < extent_count; extent += 1) {
      if (!room(index_size + offset_size + length_size)) {
        malformed = true;
        break;
      }
      if (index_size > 0) {
        (void)read_field(index_size);
      }
      const std::uint64_t offset = read_field(offset_size);
      const std::uint64_t length = read_field(length_size);
      extents.push_back(Extent{.offset = base_offset + offset, .length = length});
    }
    if (malformed) {
      break;
    }
    if (item_id != exif_item || construction_method != 0) {
      continue;
    }
    for (const auto& extent : extents) {
      if (extent.offset > bytes.size() || extent.offset + extent.length > bytes.size()) {
        continue;
      }
      item.append(bytes.data() + extent.offset, static_cast<std::size_t>(extent.length));
    }
  }

  if (item.size() <= 4) {
    return {};
  }
  const std::string_view block{item.data() + 4, item.size() - 4};
  if (block.size() >= 6 && block.compare(0, 4, "Exif") == 0) {
    return std::string{block};
  }
  // Some writers store the bare TIFF header: prefix it with the Exif marker.
  const std::uint32_t tiff_offset = be32(item, 0);
  if (static_cast<std::size_t>(tiff_offset) + 4 < item.size()) {
    return std::string{"Exif\0\0", 6} + std::string{item.substr(4 + tiff_offset)};
  }
  return {};
}

/// Fallback dimensions: the largest `ispe` property of the HEIF property
/// container (the primary image is always the largest).
std::optional<std::pair<std::int32_t, std::int32_t>> heif_dimensions(std::string_view bytes) {
  const auto meta = find_meta_box(bytes);
  if (!meta.has_value()) {
    return std::nullopt;
  }
  const std::vector<BoxSpan> children = parse_boxes(bytes, meta->begin + 4, meta->end);
  const auto iprp = find_box(children, "iprp");
  if (!iprp.has_value()) {
    return std::nullopt;
  }
  std::optional<std::pair<std::int32_t, std::int32_t>> best;
  std::int64_t best_area = 0;
  for (const auto& property : parse_boxes(bytes, iprp->begin, iprp->end)) {
    if (property.type != "ipco") {
      continue;
    }
    for (const auto& entry : parse_boxes(bytes, property.begin, property.end)) {
      if (entry.type != "ispe" || entry.begin + 12 > entry.end) {
        continue;
      }
      const std::int32_t width = static_cast<std::int32_t>(be32(bytes, entry.begin + 4));
      const std::int32_t height = static_cast<std::int32_t>(be32(bytes, entry.begin + 8));
      const std::int64_t area = static_cast<std::int64_t>(width) * height;
      if (width > 0 && height > 0 && area > best_area) {
        best_area = area;
        best = std::pair<std::int32_t, std::int32_t>{width, height};
      }
    }
  }
  return best;
}

/// JPEG SOF dimensions, used when a picture carries no EXIF at all.
std::optional<std::pair<std::int32_t, std::int32_t>> jpeg_dimensions(std::string_view bytes) {
  if (bytes.size() < 4 || static_cast<std::uint8_t>(bytes[0]) != 0xff ||
      static_cast<std::uint8_t>(bytes[1]) != 0xd8) {
    return std::nullopt;
  }
  std::size_t position = 2;
  while (position + 4 <= bytes.size()) {
    if (static_cast<std::uint8_t>(bytes[position]) != 0xff) {
      position += 1;
      continue;
    }
    const std::uint8_t marker = static_cast<std::uint8_t>(bytes[position + 1]);
    if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
      position += 2;
      continue;
    }
    if (marker == 0xd9 || marker == 0xda) {
      break;
    }
    const std::uint16_t segment = be16(bytes, position + 2);
    if (segment < 2 || position + 2 + segment > bytes.size()) {
      break;
    }
    const bool is_sof = (marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                        (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf);
    if (is_sof && position + 9 <= bytes.size()) {
      const std::int32_t height = be16(bytes, position + 5);
      const std::int32_t width = be16(bytes, position + 7);
      return std::pair<std::int32_t, std::int32_t>{width, height};
    }
    position += 2 + segment;
  }
  return std::nullopt;
}

// --- time helpers -----------------------------------------------------------

bool parse_wall_time(std::string_view text, WallTime& out) {
  // EXIF DateTime*: "YYYY:MM:DD HH:MM:SS".
  const std::size_t space = text.find(' ');
  if (space == std::string_view::npos) {
    return false;
  }
  const std::vector<std::string> date = split(text.substr(0, space), ':');
  const std::vector<std::string> time = split(text.substr(space + 1), ':');
  if (date.size() != 3 || time.size() != 3) {
    return false;
  }
  const auto year = parse_int_field(date[0]);
  const auto month = parse_int_field(date[1]);
  const auto day = parse_int_field(date[2]);
  const auto hour = parse_int_field(time[0]);
  const auto minute = parse_int_field(time[1]);
  const auto second = parse_int_field(time[2]);
  if (!year.has_value() || !month.has_value() || !day.has_value() || !hour.has_value() || !minute.has_value() ||
      !second.has_value()) {
    return false;
  }
  // Reject out-of-range fields: timegm would silently normalize them.
  if (*month < 1 || *month > 12 || *day < 1 || *day > 31 || *hour < 0 || *hour > 23 || *minute < 0 ||
      *minute > 59 || *second < 0 || *second > 60) {
    return false;
  }
  out = WallTime{.year = *year, .month = *month, .day = *day, .hour = *hour, .minute = *minute, .second = *second};
  return true;
}

std::int64_t wall_time_epoch(const WallTime& wall) {
  std::tm tm{}; // C API boundary (struct tm)
  tm.tm_year = static_cast<int>(wall.year) - 1900;
  tm.tm_mon = static_cast<int>(wall.month) - 1;
  tm.tm_mday = static_cast<int>(wall.day);
  tm.tm_hour = static_cast<int>(wall.hour);
  tm.tm_min = static_cast<int>(wall.minute);
  tm.tm_sec = static_cast<int>(wall.second);
  return static_cast<std::int64_t>(timegm(&tm)); // C API boundary
}

std::string iso_date_time(const WallTime& wall) {
  return fmt::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}", wall.year, wall.month, wall.day, wall.hour, wall.minute,
                     wall.second);
}

std::string normalize_offset(std::string offset) {
  if (offset == "Z" || offset == "z") {
    return "+00:00";
  }
  return offset;
}

std::string format_offset(std::int64_t seconds) {
  const char sign = seconds < 0 ? '-' : '+';
  const std::int64_t magnitude = seconds < 0 ? -seconds : seconds;
  return fmt::format("{}{:02d}:{:02d}", sign, magnitude / 3600, (magnitude % 3600) / 60);
}

/// Parses an EXIF time-zone offset ("+09:00") into seconds east of UTC.
std::optional<std::int32_t> parse_offset_seconds(std::string_view offset) {
  if (offset.size() != 6 || (offset[0] != '+' && offset[0] != '-') || offset[3] != ':') {
    return std::nullopt;
  }
  const auto hours = parse_int_field(offset.substr(1, 2));
  const auto minutes = parse_int_field(offset.substr(4, 2));
  if (!hours.has_value() || !minutes.has_value() || *hours > 23 || *minutes > 59) {
    return std::nullopt;
  }
  const std::int32_t sign = offset[0] == '-' ? -1 : 1;
  return sign * (*hours * 3600 + *minutes * 60);
}

// --- metadata assembly ------------------------------------------------------

void fill_metadata(ExifData* data, PhotoMetadata& out) {
  out.make = exif_string(data, EXIF_TAG_MAKE);
  out.model = exif_string(data, EXIF_TAG_MODEL);
  out.lens = exif_string(data, EXIF_TAG_LENS_MODEL);
  out.software = exif_string(data, EXIF_TAG_SOFTWARE);
  // Optional camera-assigned unique id (EXIF ImageUniqueID), part of the asset
  // identity tuple when present.
  out.unique_id = exif_string(data, k_exif_tag_image_unique_id);

  if (auto pixel_width = exif_integer(data, EXIF_TAG_PIXEL_X_DIMENSION)) {
    out.width = *pixel_width;
  } else if (auto image_width = exif_integer(data, EXIF_TAG_IMAGE_WIDTH)) {
    out.width = *image_width;
  }
  if (auto pixel_height = exif_integer(data, EXIF_TAG_PIXEL_Y_DIMENSION)) {
    out.height = *pixel_height;
  } else if (auto image_height = exif_integer(data, k_exif_tag_image_height)) {
    out.height = *image_height;
  }

  std::string created = exif_string(data, EXIF_TAG_DATE_TIME_ORIGINAL);
  if (created.empty()) {
    created = exif_string(data, EXIF_TAG_DATE_TIME_DIGITIZED);
  }
  WallTime created_wall{};
  if (!created.empty() && parse_wall_time(created, created_wall)) {
    out.set_has_created(true);
    out.created_at = iso_date_time(created_wall);
    out.created_subseconds = exif_string(data, k_exif_tag_sub_sec_time_original);
    if (out.created_subseconds.empty()) {
      out.created_subseconds = exif_string(data, k_exif_tag_sub_sec_time_digitized);
    }
    out.created_offset = normalize_offset(exif_string(data, k_exif_tag_offset_time_original));
    if (out.created_offset.empty()) {
      out.created_offset = normalize_offset(exif_string(data, EXIF_TAG_OFFSET_TIME));
    }
  }

  const std::string modified = exif_string(data, EXIF_TAG_DATE_TIME);
  WallTime modified_wall{};
  if (!modified.empty() && parse_wall_time(modified, modified_wall)) {
    out.set_has_modified(true);
    out.modified_at = iso_date_time(modified_wall);
    out.modified_subseconds = exif_string(data, EXIF_TAG_SUB_SEC_TIME);
    out.modified_offset = normalize_offset(exif_string(data, EXIF_TAG_OFFSET_TIME));
  }

  if (auto exposure = exif_double(data, EXIF_TAG_EXPOSURE_TIME)) {
    out.shutter_speed = format_shutter_speed(*exposure);
  }
  if (auto f_number = exif_double(data, EXIF_TAG_FNUMBER)) {
    out.f_number = *f_number;
  }
  if (auto focal = exif_double(data, EXIF_TAG_FOCAL_LENGTH)) {
    out.focal_length_mm = *focal;
  }
  if (auto iso = exif_integer(data, EXIF_TAG_ISO_SPEED_RATINGS)) {
    out.iso = *iso;
  }

  const auto latitude = exif_gps_coordinate(data, static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE),
                                            static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE_REF), "S");
  const auto longitude = exif_gps_coordinate(data, static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE),
                                             static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE_REF), "W");
  if (latitude.has_value() || longitude.has_value()) {
    out.gps.latitude = latitude.value_or(0.0);
    out.gps.longitude = longitude.value_or(0.0);
    out.gps.valid = true;
  }

  if (auto subject = exif_double(data, EXIF_TAG_SUBJECT_DISTANCE); subject.has_value() && *subject > 0.0) {
    out.focus.min_meters = *subject;
    out.focus.max_meters = *subject;
    out.focus.valid = true;
  } else if (ExifEntry* maker = exif_data_get_entry(data, EXIF_TAG_MAKER_NOTE);
             maker != nullptr && maker->data != nullptr) {
    const std::span<const std::uint8_t> maker_note{reinterpret_cast<const std::uint8_t*>(maker->data), // C API boundary
                                                   maker->size};
    if (auto apple_focus = parse_apple_focus_distance(maker_note)) {
      out.focus = *apple_focus;
    }
  }

  if (out.has_created() && out.created_offset.empty()) {
    const auto gps_utc = exif_gps_utc(data);
    if (gps_utc.has_value()) {
      const std::int64_t local = wall_time_epoch(created_wall);
      const std::int64_t difference = local - *gps_utc;
      // Time zones are multiples of 15 minutes; snap away the GPS precision.
      const std::int64_t snapped = static_cast<std::int64_t>(std::llround(static_cast<double>(difference) / 900.0)) * 900;
      if (std::llabs(snapped) <= 14 * 3600) {
        out.created_offset = format_offset(snapped);
        out.set_created_offset_derived(true);
      }
    }
  }

  if (out.has_created() && !out.created_offset.empty()) {
    const std::int32_t offset_seconds = parse_offset_seconds(out.created_offset).value_or(0);
    out.created_utc_ms = (wall_time_epoch(created_wall) - offset_seconds) * 1000;
    out.set_has_created_utc(true);
  }
}

} // namespace

std::string format_gps_decimal(double latitude, double longitude) {
  return fmt::format("{:.6f}, {:.6f}", latitude, longitude);
}

std::string format_gps_dms(double latitude, double longitude) {
  auto hemisphere = [](double value, std::string_view positive, std::string_view negative) -> std::string_view {
    return value < 0.0 ? negative : positive;
  };
  auto dms = [](double value) {
    const double magnitude = std::fabs(value);
    const std::int32_t degrees = static_cast<std::int32_t>(magnitude);
    const double minutes_full = (magnitude - degrees) * 60.0;
    const std::int32_t minutes = static_cast<std::int32_t>(minutes_full);
    const double seconds = (minutes_full - minutes) * 60.0;
    return fmt::format("{} deg {}' {:.2f}\"", degrees, minutes, seconds);
  };
  return fmt::format("{} {}, {} {}", dms(latitude), hemisphere(latitude, "N", "S"), dms(longitude),
                     hemisphere(longitude, "E", "W"));
}

std::string format_shutter_speed(double seconds) {
  if (!(seconds > 0.0)) {
    return {};
  }
  if (seconds < 1.0) {
    const auto denominator = static_cast<std::int64_t>(std::llround(1.0 / seconds));
    return fmt::format("1/{}", denominator);
  }
  if (std::fabs(seconds - std::round(seconds)) < 1e-6) {
    return fmt::format("{}", static_cast<std::int64_t>(std::llround(seconds)));
  }
  return fmt::format("{:.1f}", seconds);
}

std::string GpsPosition::decimal() const { return format_gps_decimal(latitude, longitude); }

std::string GpsPosition::dms() const { return format_gps_dms(latitude, longitude); }

std::string FocusDistance::format() const {
  if (!valid) {
    return {};
  }
  if (std::fabs(max_meters - min_meters) < 1e-6) {
    return fmt::format("{:.2f} m", min_meters);
  }
  return fmt::format("{:.2f} - {:.2f} m", min_meters, max_meters);
}

std::int64_t PhotoMetadata::created_at_ms() const {
  if (!has_created()) {
    return 0;
  }
  if (has_created_utc()) {
    return created_utc_ms;
  }
  WallTime wall{};
  if (!parse_wall_time(created_at, wall)) {
    return 0;
  }
  return wall_time_epoch(wall) * 1000;
}

PhotoMetadata extract_metadata(std::string_view bytes, std::string_view mime_type) {
  PhotoMetadata result;
  if (bytes.empty()) {
    return result;
  }

  std::string owned;
  std::string_view exif;
  if (bytes.size() >= 2 && static_cast<std::uint8_t>(bytes[0]) == 0xff &&
      static_cast<std::uint8_t>(bytes[1]) == 0xd8) {
    exif = bytes; // JPEG: libexif walks the APP1 segment itself
  } else if (starts_with(bytes, "Exif") || starts_with(bytes, "MM") || starts_with(bytes, "II")) {
    exif = bytes;
  } else if (bytes.size() >= 12 && bytes.compare(4, 4, "ftyp") == 0) {
    owned = heif_exif_block(bytes);
    exif = owned;
  } else if (starts_with(to_lower(std::string{mime_type}), "image/hei")) {
    owned = heif_exif_block(bytes);
    exif = owned;
  }

  if (!exif.empty() && exif.size() <= std::numeric_limits<unsigned int>::max()) {
    ExifData* data = exif_data_new_from_data(reinterpret_cast<const unsigned char*>(exif.data()), // C API boundary
                                             static_cast<unsigned int>(exif.size()));            // C API boundary
    if (data != nullptr) {
      fill_metadata(data, result);
      exif_data_unref(data);
    }
  }

  if (result.width <= 0 || result.height <= 0) {
    std::optional<std::pair<std::int32_t, std::int32_t>> dimensions;
    if (bytes.size() >= 12 && bytes.compare(4, 4, "ftyp") == 0) {
      dimensions = heif_dimensions(bytes);
    }
    if (!dimensions.has_value()) {
      dimensions = jpeg_dimensions(bytes);
    }
    if (dimensions.has_value()) {
      result.width = dimensions->first;
      result.height = dimensions->second;
    }
  }
  return result;
}

void read_metadata_async(Runtime& runtime, std::string path, MetadataCallback callback) {
  // The dojio callbacks only capture values (Dojio usage guideline #1). The
  // Runtime outlives the operation by contract, so its address is captured by
  // value and never as a reference capture.
  Runtime* runtime_ptr = &runtime;
  runtime.read_file_async(
      std::move(path), [runtime_ptr, callback = std::move(callback)](Result<std::string> data) mutable {
        if (!data.has_value()) {
          runtime_ptr->post([callback = std::move(callback), error = std::move(data.error())]() mutable {
            callback(tl::unexpected(std::move(error)));
          });
          return;
        }
        runtime_ptr->submit([runtime_ptr, bytes = std::move(*data), callback = std::move(callback)]() mutable {
          PhotoMetadata metadata = extract_metadata(bytes);
          runtime_ptr->post([callback = std::move(callback), metadata = std::move(metadata)]() mutable {
            callback(std::move(metadata));
          });
        });
      });
}

} // namespace hyperpix
