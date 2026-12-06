// Test helper: prints the metadata of each picture given on the command line as
// one compact JSON object per line (NDJSON). Used by the exiftool comparison
// test (tests/test_metadata_exiftool.py) and for manual inspection.

#include <cstdint>
#include <string>

#include <fmt/format.h>

#include "file_io.hpp"
#include "metadata.hpp"
#include "util.hpp"

int main(int argc, char** argv) { // C API boundary (main signature)
  for (std::int32_t index = 1; index < argc; index += 1) {
    const std::string path = argv[index];
    const auto bytes = hyperpix::read_file(path);
    if (!bytes.has_value()) {
      fmt::print(stderr, "{}\n", bytes.error());
      return 1;
    }
    const hyperpix::PhotoMetadata metadata = hyperpix::extract_metadata(*bytes);
    fmt::print(
        "{{\"file\":\"{}\","
        "\"make\":\"{}\",\"model\":\"{}\",\"lens\":\"{}\",\"software\":\"{}\","
        "\"width\":{},\"height\":{},"
        "\"hasCreated\":{},\"createdAt\":\"{}\",\"createdSubseconds\":\"{}\","
        "\"createdOffset\":\"{}\",\"createdOffsetDerived\":{},\"hasCreatedUtc\":{},\"createdUtcMs\":{},"
        "\"hasModified\":{},\"modifiedAt\":\"{}\",\"modifiedOffset\":\"{}\","
        "\"shutterSpeed\":\"{}\",\"fNumber\":{},\"focalLength\":{},\"iso\":{},"
        "\"gpsValid\":{},\"gpsLatitude\":{},\"gpsLongitude\":{},"
        "\"focusValid\":{},\"focusMin\":{},\"focusMax\":{}}}\n",
        hyperpix::json_escape(path), hyperpix::json_escape(metadata.make), hyperpix::json_escape(metadata.model),
        hyperpix::json_escape(metadata.lens), hyperpix::json_escape(metadata.software), metadata.width, metadata.height,
        metadata.has_created(), hyperpix::json_escape(metadata.created_at),
        hyperpix::json_escape(metadata.created_subseconds), hyperpix::json_escape(metadata.created_offset),
        metadata.created_offset_derived(), metadata.has_created_utc(), metadata.created_utc_ms, metadata.has_modified(),
        hyperpix::json_escape(metadata.modified_at), hyperpix::json_escape(metadata.modified_offset),
        hyperpix::json_escape(metadata.shutter_speed), metadata.f_number, metadata.focal_length_mm, metadata.iso,
        metadata.gps.valid, metadata.gps.latitude, metadata.gps.longitude, metadata.focus.valid,
        metadata.focus.min_meters, metadata.focus.max_meters);
  }
  return 0;
}
