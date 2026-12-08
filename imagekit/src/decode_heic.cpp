#include "decode.hpp"
#include "frame.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <libde265/de265.h>

namespace imagekit {

namespace {

using Bytes = std::span<const std::uint8_t>;

constexpr std::uint32_t tag(const char (&name)[5]) {
  return (static_cast<std::uint32_t>(name[0]) << 24) | (static_cast<std::uint32_t>(name[1]) << 16) |
         (static_cast<std::uint32_t>(name[2]) << 8) | static_cast<std::uint32_t>(name[3]);
}

std::uint16_t be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
std::uint32_t be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

/// One ISO-BMFF box. `start` is the offset of the size/type header, `payload`
/// the first payload byte and `size` the total box length.
struct Box {
  std::uint32_t type = 0;
  std::size_t start = 0;
  std::size_t payload = 0;
  std::size_t size = 0;
};

/// Returns the payload slice of a box found in `parent`.
Bytes payload_bytes(Bytes parent, const Box& box) { return parent.subspan(box.payload, box.start + box.size - box.payload); }

bool next_box(Bytes parent, std::size_t& offset, Box& box) {
  if (offset + 8 > parent.size()) {
    return false;
  }
  const std::uint8_t* p = parent.data() + offset;
  std::uint64_t size = be32(p);
  std::size_t header = 8;
  if (size == 1) {
    if (offset + 16 > parent.size()) {
      return false;
    }
    size = (static_cast<std::uint64_t>(be32(p + 8)) << 32) | be32(p + 12);
    header = 16;
  } else if (size == 0) {
    size = parent.size() - offset;
  }
  if (size < header || offset + size > parent.size()) {
    return false;
  }
  box.type = be32(p + 4);
  box.start = offset;
  box.payload = offset + header;
  box.size = static_cast<std::size_t>(size);
  offset += static_cast<std::size_t>(size);
  return true;
}

std::optional<Box> find_box(Bytes parent, std::uint32_t type) {
  std::size_t offset = 0;
  Box box;
  while (next_box(parent, offset, box)) {
    if (box.type == type) {
      return box;
    }
  }
  return std::nullopt;
}

struct Property {
  std::uint32_t type = 0;
  Bytes data {};
};

struct Extent {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

struct Item {
  std::uint32_t type = 0;
  std::uint8_t construction = 0;
  std::vector<Extent> extents;
};

struct Container {
  std::uint32_t primary_item = 0;
  std::map<std::uint32_t, Item> items;
  std::vector<Property> properties;
  std::map<std::uint32_t, std::vector<std::uint16_t>> associations;
  /// dimg references (grid item -> its tile items, in row-major order).
  std::map<std::uint32_t, std::vector<std::uint32_t>> references;
  Bytes idat {};
};

std::vector<std::uint8_t> read_item(Bytes file, const Container& container, std::uint32_t item_id) {
  const auto found = container.items.find(item_id);
  if (found == container.items.end()) {
    return {};
  }
  std::vector<std::uint8_t> out;
  for (const Extent& extent : found->second.extents) {
    Bytes region = found->second.construction == 1 ? container.idat : file;
    const std::uint64_t base = extent.offset;
    if (base > region.size() || extent.length > region.size() - base) {
      return {};
    }
    const std::uint8_t* begin = region.data() + base;
    out.insert(out.end(), begin, begin + extent.length);
  }
  return out;
}

void parse_iinf(Bytes payload, const Box& iinf, Container& container) {
  Bytes body = payload_bytes(payload, iinf);
  if (body.size() < 4) {
    return;
  }
  const std::uint8_t version = body[0];
  std::size_t offset = 4;
  std::uint32_t count = 0;
  if (version == 0) {
    if (offset + 2 > body.size()) {
      return;
    }
    count = be16(body.data() + offset);
    offset += 2;
  } else {
    if (offset + 4 > body.size()) {
      return;
    }
    count = be32(body.data() + offset);
    offset += 4;
  }
  for (std::uint32_t i = 0; i < count; i += 1) {
    Box box;
    if (!next_box(body, offset, box) || box.type != tag("infe")) {
      break;
    }
    Bytes infe = payload_bytes(body, box);
    if (infe.size() >= 12 && infe[0] >= 2) {
      const std::uint32_t id = be16(infe.data() + 4);
      container.items[id].type = be32(infe.data() + 8);
    }
  }
}

void parse_iloc(Bytes payload, const Box& iloc, Container& container) {
  Bytes body = payload_bytes(payload, iloc);
  if (body.size() < 8) {
    return;
  }
  const std::uint8_t version = body[0];
  std::size_t offset = 4;
  const int offset_size = body[offset] >> 4;
  const int length_size = body[offset] & 0x0F;
  const int base_size = body[offset + 1] >> 4;
  const int index_size = version > 0 ? (body[offset + 1] & 0x0F) : 0;
  offset += 2;
  std::uint32_t count = 0;
  if (version < 2) {
    if (offset + 2 > body.size()) {
      return;
    }
    count = be16(body.data() + offset);
    offset += 2;
  } else {
    if (offset + 4 > body.size()) {
      return;
    }
    count = be32(body.data() + offset);
    offset += 4;
  }
  auto read_field = [&body, &offset](int bytes) -> std::optional<std::uint64_t> {
    if (bytes < 0 || bytes > 8 || offset + static_cast<std::size_t>(bytes) > body.size()) {
      return std::nullopt;
    }
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; i += 1) {
      value = (value << 8) | body[offset + static_cast<std::size_t>(i)];
    }
    offset += static_cast<std::size_t>(bytes);
    return value;
  };
  for (std::uint32_t i = 0; i < count; i += 1) {
    if (offset + 2 > body.size()) {
      return;
    }
    const std::uint32_t item_id = be16(body.data() + offset);
    offset += 2;
    std::uint8_t construction = 0;
    if (version == 1 || version == 2) {
      if (offset + 2 > body.size()) {
        return;
      }
      construction = body[offset + 1] & 0x0F;
      offset += 2;
    }
    if (offset + 2 > body.size()) {
      return;
    }
    offset += 2; // data_reference_index
    const auto base = read_field(base_size);
    if (!base.has_value() || offset + 2 > body.size()) {
      return;
    }
    const std::uint32_t extent_count = be16(body.data() + offset);
    offset += 2;
    Item& item = container.items[item_id];
    item.construction = construction;
    for (std::uint32_t e = 0; e < extent_count; e += 1) {
      if ((version == 1 || version == 2) && index_size > 0 && !read_field(index_size).has_value()) {
        return;
      }
      const auto extent_offset = read_field(offset_size);
      const auto extent_length = read_field(length_size);
      if (!extent_offset.has_value() || !extent_length.has_value()) {
        return;
      }
      item.extents.push_back(Extent{*base + *extent_offset, *extent_length});
    }
  }
}

void parse_iprp(Bytes payload, const Box& iprp, Container& container) {
  Bytes body = payload_bytes(payload, iprp);
  if (const auto ipco = find_box(body, tag("ipco"))) {
    Bytes list = payload_bytes(body, *ipco);
    std::size_t offset = 0;
    Box box;
    while (next_box(list, offset, box)) {
      container.properties.push_back(Property{box.type, payload_bytes(list, box)});
    }
  }
  if (const auto ipma = find_box(body, tag("ipma"))) {
    Bytes list = payload_bytes(body, *ipma);
    if (list.size() >= 8) {
      const std::uint32_t flags =
          (static_cast<std::uint32_t>(list[1]) << 16) | (static_cast<std::uint32_t>(list[2]) << 8) | list[3];
      const bool wide = (flags & 1U) != 0;
      std::size_t offset = 4;
      const std::uint32_t count = be32(list.data() + offset);
      offset += 4;
      for (std::uint32_t i = 0; i < count; i += 1) {
        if (offset + 2 > list.size()) {
          break;
        }
        const std::uint32_t item_id = be16(list.data() + offset);
        offset += 2;
        if (offset >= list.size()) {
          break;
        }
        const std::uint8_t associations = list[offset];
        offset += 1;
        std::vector<std::uint16_t>& target = container.associations[item_id];
        for (std::uint8_t a = 0; a < associations; a += 1) {
          if (wide) {
            if (offset + 2 > list.size()) {
              break;
            }
            target.push_back(static_cast<std::uint16_t>(be16(list.data() + offset) & 0x7FFFU));
            offset += 2;
          } else {
            if (offset >= list.size()) {
              break;
            }
            target.push_back(static_cast<std::uint16_t>(list[offset] & 0x7FU));
            offset += 1;
          }
        }
      }
    }
  }
}

/// Parses `iref` dimg references (a grid item points at its tiles).
void parse_iref(Bytes payload, const Box& iref, Container& container) {
  Bytes body = payload_bytes(payload, iref);
  if (body.size() < 4) {
    return;
  }
  const std::uint8_t version = body[0];
  const std::size_t id_width = version == 0 ? 2 : 4;
  std::size_t offset = 4;
  Box box;
  while (next_box(body, offset, box)) {
    if (box.type != tag("dimg")) {
      continue;
    }
    Bytes data = payload_bytes(body, box);
    if (data.size() < id_width + 2) {
      continue;
    }
    std::uint32_t from = 0;
    for (std::size_t i = 0; i < id_width; i += 1) {
      from = (from << 8) | data[i];
    }
    std::size_t cursor = id_width;
    const std::uint32_t count = be16(data.data() + cursor);
    cursor += 2;
    std::vector<std::uint32_t>& refs = container.references[from];
    for (std::uint32_t i = 0; i < count; i += 1) {
      if (cursor + id_width > data.size()) {
        break;
      }
      std::uint32_t to = 0;
      for (std::size_t b = 0; b < id_width; b += 1) {
        to = (to << 8) | data[cursor + b];
      }
      cursor += id_width;
      refs.push_back(to);
    }
  }
}

std::optional<Container> parse_container(Bytes file) {
  const auto meta = find_box(file, tag("meta"));
  if (!meta.has_value()) {
    return std::nullopt;
  }
  // `meta` is a FullBox: its children start after the 4-byte version/flags.
  Bytes payload = payload_bytes(file, *meta);
  if (payload.size() < 4) {
    return std::nullopt;
  }
  payload = payload.subspan(4);
  Container container;
  if (const auto pitm = find_box(payload, tag("pitm"))) {
    Bytes body = payload_bytes(payload, *pitm);
    if (body.size() >= 6) {
      container.primary_item = body[0] == 0 ? be16(body.data() + 4) : be32(body.data() + 4);
    }
  }
  if (const auto iinf = find_box(payload, tag("iinf"))) {
    parse_iinf(payload, *iinf, container);
  }
  if (const auto iloc = find_box(payload, tag("iloc"))) {
    parse_iloc(payload, *iloc, container);
  }
  if (const auto iprp = find_box(payload, tag("iprp"))) {
    parse_iprp(payload, *iprp, container);
  }
  if (const auto iref = find_box(payload, tag("iref"))) {
    parse_iref(payload, *iref, container);
  }
  if (const auto idat = find_box(payload, tag("idat"))) {
    container.idat = payload_bytes(payload, *idat);
  }
  if (container.primary_item == 0) {
    return std::nullopt;
  }
  return container;
}

std::optional<Bytes> item_property(const Container& container, std::uint32_t item_id, std::uint32_t type) {
  const auto found = container.associations.find(item_id);
  if (found == container.associations.end()) {
    return std::nullopt;
  }
  for (const std::uint16_t index : found->second) {
    if (index >= 1 && index <= container.properties.size() && container.properties[index - 1].type == type) {
      return container.properties[index - 1].data;
    }
  }
  return std::nullopt;
}

struct Hvcc {
  int length_size = 4;
  bool has_parameters = false;
  std::vector<std::vector<std::uint8_t>> nal_units;
};

std::optional<Hvcc> parse_hvcc(Bytes data) {
  if (data.size() < 23) {
    return std::nullopt;
  }
  Hvcc hvcc;
  hvcc.length_size = static_cast<int>(data[21] & 0x03) + 1;
  const std::uint8_t array_count = data[22];
  std::size_t offset = 23;
  for (std::uint8_t a = 0; a < array_count; a += 1) {
    if (offset + 3 > data.size()) {
      return std::nullopt;
    }
    const std::uint8_t nal_type = data[offset] & 0x3F;
    const std::uint16_t count = be16(data.data() + offset + 1);
    offset += 3;
    for (std::uint16_t n = 0; n < count; n += 1) {
      if (offset + 2 > data.size()) {
        return std::nullopt;
      }
      const std::uint16_t length = be16(data.data() + offset);
      offset += 2;
      if (offset + length > data.size()) {
        return std::nullopt;
      }
      // Keep only the parameter sets (VPS 32, SPS 33, PPS 34): libde265 needs
      // those before the slice NALs and ignores anything else.
      if (nal_type >= 32 && nal_type <= 34) {
        hvcc.nal_units.emplace_back(data.begin() + static_cast<std::ptrdiff_t>(offset),
                                    data.begin() + static_cast<std::ptrdiff_t>(offset + length));
        hvcc.has_parameters = true;
      }
      offset += length;
    }
  }
  return hvcc;
}

std::uint8_t to_8bit(int value, int bits_per_pixel) {
  if (bits_per_pixel <= 8) {
    return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
  }
  const int maximum = (1 << bits_per_pixel) - 1;
  const double scaled = static_cast<double>(value) * 255.0 / static_cast<double>(maximum);
  return static_cast<std::uint8_t>(std::clamp(static_cast<int>(scaled + 0.5), 0, 255));
}

void ycbcr_to_rgb(std::uint8_t y, std::uint8_t cb, std::uint8_t cr, std::uint8_t* out) {
  const double yf = (static_cast<double>(y) - 16.0) * 1.164384;
  const double cbf = static_cast<double>(cb) - 128.0;
  const double crf = static_cast<double>(cr) - 128.0;
  out[0] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(yf + 1.792741 * crf + 0.5), 0, 255));
  out[1] = static_cast<std::uint8_t>(
      std::clamp(static_cast<int>(yf - 0.213249 * cbf - 0.532909 * crf + 0.5), 0, 255));
  out[2] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(yf + 2.112402 * cbf + 0.5), 0, 255));
  out[3] = 255;
}

bool decode_tile(const Container& container, Bytes file, std::uint32_t item_id, std::uint8_t* destination,
                 std::int32_t destination_width, std::int32_t destination_height, std::int32_t dx, std::int32_t dy) {
  const auto hvcc_data = item_property(container, item_id, tag("hvcC"));
  if (!hvcc_data.has_value()) {
    return false;
  }
  const auto hvcc = parse_hvcc(*hvcc_data);
  if (!hvcc.has_value() || !hvcc->has_parameters) {
    return false;
  }
  const std::vector<std::uint8_t> coded = read_item(file, container, item_id);
  if (coded.empty()) {
    return false;
  }

  de265_decoder_context* context = de265_new_decoder();
  if (context == nullptr) {
    return false;
  }
  for (const std::vector<std::uint8_t>& nal : hvcc->nal_units) {
    de265_push_NAL(context, nal.data(), static_cast<int>(nal.size()), 0, nullptr);
  }
  std::size_t offset = 0;
  while (offset + static_cast<std::size_t>(hvcc->length_size) <= coded.size()) {
    std::uint32_t length = 0;
    for (int i = 0; i < hvcc->length_size; i += 1) {
      length = (length << 8) | coded[offset + static_cast<std::size_t>(i)];
    }
    offset += static_cast<std::size_t>(hvcc->length_size);
    if (offset + length > coded.size()) {
      break;
    }
    if (length > 0) {
      de265_push_NAL(context, coded.data() + offset, static_cast<int>(length), 0, nullptr);
    }
    offset += length;
  }
  de265_flush_data(context);

  const de265_image* image = nullptr;
  for (int guard = 0; guard < 256; guard += 1) {
    int more = 0;
    const de265_error error = de265_decode(context, &more);
    if (!de265_isOK(error)) {
      break;
    }
    image = de265_get_next_picture(context);
    if (image != nullptr || more == 0) {
      break;
    }
  }
  if (image == nullptr) {
    de265_free_decoder(context);
    return false;
  }

  const int tile_width = de265_get_image_width(image, 0);
  const int tile_height = de265_get_image_height(image, 0);
  const de265_chroma chroma = de265_get_chroma_format(image);
  const int bits = de265_get_bits_per_pixel(image, 0);
  int stride_y = 0;
  int stride_cb = 0;
  int stride_cr = 0;
  const std::uint8_t* plane_y = de265_get_image_plane(image, 0, &stride_y);
  const std::uint8_t* plane_cb = de265_get_image_plane(image, 1, &stride_cb);
  const std::uint8_t* plane_cr = de265_get_image_plane(image, 2, &stride_cr);

  auto sample = [bits](const std::uint8_t* plane, int stride, int x, int y) -> int {
    if (plane == nullptr) {
      return 0;
    }
    if (bits <= 8) {
      return plane[static_cast<std::size_t>(y) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(x)];
    }
    const std::uint16_t* row =
        reinterpret_cast<const std::uint16_t*>(plane + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride));
    return row[x];
  };
  const bool monochrome = chroma == de265_chroma_mono;
  const int shift_x = (chroma == de265_chroma_420 || chroma == de265_chroma_422) ? 1 : 0;
  const int shift_y = chroma == de265_chroma_420 ? 1 : 0;

  for (int y = 0; y < tile_height; y += 1) {
    const std::int32_t out_y = dy + y;
    if (out_y < 0 || out_y >= destination_height) {
      continue;
    }
    for (int x = 0; x < tile_width; x += 1) {
      const std::int32_t out_x = dx + x;
      if (out_x < 0 || out_x >= destination_width) {
        continue;
      }
      std::uint8_t* out =
          destination + (static_cast<std::size_t>(out_y) * static_cast<std::size_t>(destination_width) +
                         static_cast<std::size_t>(out_x)) * 4U;
      const std::uint8_t luma = to_8bit(sample(plane_y, stride_y, x, y), bits);
      if (monochrome) {
        out[0] = luma;
        out[1] = luma;
        out[2] = luma;
        out[3] = 255;
        continue;
      }
      const std::uint8_t cb = to_8bit(sample(plane_cb, stride_cb, x >> shift_x, y >> shift_y), bits);
      const std::uint8_t cr = to_8bit(sample(plane_cr, stride_cr, x >> shift_x, y >> shift_y), bits);
      ycbcr_to_rgb(luma, cb, cr, out);
    }
  }
  de265_free_decoder(context);
  return true;
}

struct GridLayout {
  std::uint8_t rows = 1;
  std::uint8_t columns = 1;
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::vector<std::uint32_t> tiles;
};

GridLayout parse_grid(const std::vector<std::uint8_t>& grid) {
  GridLayout layout;
  if (grid.size() < 8) {
    return layout;
  }
  const std::uint8_t flags = grid[1];
  layout.rows = static_cast<std::uint8_t>(grid[2] + 1);
  layout.columns = static_cast<std::uint8_t>(grid[3] + 1);
  std::size_t offset = 8;
  if ((flags & 1U) != 0 && grid.size() >= 12) {
    layout.width = static_cast<std::int32_t>(be32(grid.data() + 4));
    layout.height = static_cast<std::int32_t>(be32(grid.data() + 8));
    offset = 12;
  } else {
    layout.width = be16(grid.data() + 4);
    layout.height = be16(grid.data() + 6);
  }
  const std::uint32_t count = static_cast<std::uint32_t>(layout.rows) * layout.columns;
  for (std::uint32_t i = 0; i < count; i += 1) {
    if (offset + 2 > grid.size()) {
      layout.tiles.clear();
      return layout;
    }
    layout.tiles.push_back(be16(grid.data() + offset));
    offset += 2;
  }
  return layout;
}

std::optional<Frame> decode_primary(const Container& container, Bytes file) {
  const auto primary = container.items.find(container.primary_item);
  if (primary == container.items.end()) {
    return std::nullopt;
  }
  GridLayout layout;
  if (primary->second.type == tag("grid")) {
    layout = parse_grid(read_item(file, container, container.primary_item));
    // The tile item IDs are the grid item's dimg references (the item payload
    // only carries the row/column count and the output dimensions).
    if (layout.tiles.empty()) {
      const auto found = container.references.find(container.primary_item);
      if (found != container.references.end()) {
        layout.tiles = found->second;
      }
    }
  } else if (primary->second.type == tag("hvc1") || primary->second.type == tag("hev1")) {
    layout.columns = 1;
    layout.rows = 1;
    layout.tiles = {container.primary_item};
    if (const auto ispe = item_property(container, container.primary_item, tag("ispe"))) {
      if (ispe->size() >= 12) {
        layout.width = static_cast<std::int32_t>(be32(ispe->data() + 4));
        layout.height = static_cast<std::int32_t>(be32(ispe->data() + 8));
      }
    }
  } else {
    return std::nullopt;
  }
  if (!within_pixel_budget(layout.width, layout.height) || layout.tiles.empty()) {
    return std::nullopt;
  }

  const std::size_t pixel_bytes = static_cast<std::size_t>(layout.width) * static_cast<std::size_t>(layout.height) * 4U;
  std::optional<DiskBuffer> buffer = DiskBuffer::create(pixel_bytes);
  if (!buffer.has_value()) {
    return std::nullopt;
  }
  std::memset(buffer->data(), 0, pixel_bytes);

  // Tiles are laid out row-major with the stride given by the first tile's own
  // dimensions (edge tiles may be smaller and are clipped at the frame bounds).
  std::int32_t stride_x = layout.width / std::max<int>(1, layout.columns);
  std::int32_t stride_y = layout.height / std::max<int>(1, layout.rows);
  if (const auto ispe = item_property(container, layout.tiles.front(), tag("ispe"))) {
    if (ispe->size() >= 12) {
      stride_x = static_cast<std::int32_t>(be32(ispe->data() + 4));
      stride_y = static_cast<std::int32_t>(be32(ispe->data() + 8));
    }
  }
  stride_x = std::max<std::int32_t>(stride_x, 1);
  stride_y = std::max<std::int32_t>(stride_y, 1);

  for (std::size_t index = 0; index < layout.tiles.size(); index += 1) {
    const std::int32_t column = static_cast<std::int32_t>(index % std::max<int>(1, layout.columns));
    const std::int32_t row = static_cast<std::int32_t>(index / std::max<int>(1, layout.columns));
    const std::int32_t dx = column * stride_x;
    const std::int32_t dy = row * stride_y;
    if (dx >= layout.width || dy >= layout.height) {
      continue;
    }
    (void)decode_tile(container, file, layout.tiles[index], buffer->data(), layout.width, layout.height, dx, dy);
  }

  Frame frame;
  frame.pixels = std::move(*buffer);
  frame.width = layout.width;
  frame.height = layout.height;
  return frame;
}

} // namespace

std::uint8_t heic_orientation(Bytes bytes) {
  const auto container = parse_container(bytes);
  if (!container.has_value()) {
    return 1;
  }
  for (const auto& [id, item] : container->items) {
    if (item.type != tag("Exif")) {
      continue;
    }
    const std::vector<std::uint8_t> exif = read_item(bytes, *container, id);
    if (exif.size() < 4) {
      continue;
    }
    const std::uint32_t header_offset = be32(exif.data());
    if (header_offset + 8 > exif.size()) {
      continue;
    }
    const Bytes tiff(exif.data() + header_offset, exif.size() - header_offset);
    const bool little = tiff[0] == 'I' && tiff[1] == 'I';
    const bool big = tiff[0] == 'M' && tiff[1] == 'M';
    if (!little && !big) {
      continue;
    }
    auto u16 = [little](const std::uint8_t* p) {
      return little ? static_cast<std::uint16_t>(p[0] | (p[1] << 8))
                    : static_cast<std::uint16_t>((p[0] << 8) | p[1]);
    };
    auto u32 = [little](const std::uint8_t* p) {
      return little ? (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                       (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24))
                    : ((static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
                       (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]));
    };
    if (u16(tiff.data() + 2) != 0x002A) {
      continue;
    }
    const std::uint32_t ifd = u32(tiff.data() + 4);
    if (ifd + 2 > tiff.size()) {
      continue;
    }
    const std::uint16_t count = u16(tiff.data() + ifd);
    for (std::uint16_t i = 0; i < count; i += 1) {
      const std::size_t entry = static_cast<std::size_t>(ifd) + 2 + static_cast<std::size_t>(i) * 12;
      if (entry + 12 > tiff.size()) {
        break;
      }
      if (u16(tiff.data() + entry) == 0x0112) {
        const std::uint16_t value = u16(tiff.data() + entry + 8);
        if (value >= 1 && value <= 8) {
          return static_cast<std::uint8_t>(value);
        }
      }
    }
  }
  // Fall back to the primary item's irot: the angle is counter-clockwise, so it
  // maps to the opposite clockwise EXIF value.
  if (const auto irot = item_property(*container, container->primary_item, tag("irot"))) {
    if (!irot->empty()) {
      switch ((*irot)[0] & 0x03U) {
      case 1:
        return 8;
      case 2:
        return 3;
      case 3:
        return 6;
      default:
        return 1;
      }
    }
  }
  return 1;
}

std::optional<Frame> decode_heic(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 12) {
    return std::nullopt;
  }
  const auto container = parse_container(bytes);
  if (!container.has_value()) {
    return std::nullopt;
  }
  return decode_primary(*container, bytes);
}

} // namespace imagekit
