#pragma once

/// Picture metadata extraction (the "exiftool" feature of hyperpix).
///
/// `extract_metadata` is a pure, data-oriented entry point: it takes the raw
/// bytes of a picture and returns a `PhotoMetadata` value. It never performs
/// any I/O, which keeps it usable from workers, tests and the CLI. The
/// `read_metadata_async` facade adds the dojio-based asynchronous file read on
/// top of it for callers that only have a path (the server, the library scan).
///
/// Supported containers: JPEG (EXIF APP1) and HEIC/HEIF (the ISO-BMFF `Exif`
/// item). Both mobile ecosystems are covered: Android `OffsetTimeOriginal`,
/// Apple `FocusDistanceRange` maker note and GPS-derived time zone.

#include <bitset>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "unique_function.hpp"
#include "util.hpp"

namespace hyperpix {

class Runtime;

/// A WGS-84 position in signed decimal degrees. `valid` distinguishes "no GPS
/// tag" from the (0, 0) point, which is a real location in the Atlantic.
struct GpsPosition {
  double latitude = 0.0;
  double longitude = 0.0;
  bool valid = false;

  /// "34.297067, 132.320556" (signed decimal degrees, 6 decimals).
  [[nodiscard]] std::string decimal() const;
  /// 34 deg 17' 49.44" N, 132 deg 19' 14.00" E (exiftool GPSPosition format).
  [[nodiscard]] std::string dms() const;
};

/// A focus-distance interval in metres, as reported by the camera. A single
/// SubjectDistance tag yields min == max; the Apple maker note yields a range.
struct FocusDistance {
  double min_meters = 0.0;
  double max_meters = 0.0;
  bool valid = false;

  /// "32.75 - 49.41 m" (exiftool FocusDistanceRange format).
  [[nodiscard]] std::string format() const;
};

/// PhotoMetadata flag bit positions (one bitset, no parallel booleans).
inline constexpr std::uint8_t k_metadata_has_created = 0;
/// True when `created_offset` was derived from the GPS timestamp instead of
/// read from an OffsetTime(Original) tag.
inline constexpr std::uint8_t k_metadata_created_offset_derived = 1;
/// UTC instant of the capture is available (the time zone was known).
inline constexpr std::uint8_t k_metadata_has_created_utc = 2;
inline constexpr std::uint8_t k_metadata_has_modified = 3;

/// Data-oriented description of the metadata of one picture. Every field has a
/// neutral default so an unsupported format yields a well-defined empty value.
struct PhotoMetadata {
  // Geometry (EXIF ExifImage* fallback: HEIF `ispe`, JPEG SOF).
  std::int32_t width = 0;
  std::int32_t height = 0;

  // Camera.
  std::string make;
  std::string model;
  std::string lens;
  std::string software;
  /// Camera-assigned unique id (EXIF ImageUniqueID), empty when absent. Used
  /// as the optional component of the asset identity tuple.
  std::string unique_id;

  // Capture time, in the local time recorded by the camera.
  std::string created_at;         // "2019-04-05 15:38:18"
  std::string created_subseconds; // "089" ("" when absent)
  std::string created_offset;     // "+09:00" ("" when the zone is unknown)
  std::int64_t created_utc_ms = 0;

  // Modification time, in the local time recorded by the camera.
  std::string modified_at;
  std::string modified_subseconds;
  std::string modified_offset;

  // Exposure.
  std::string shutter_speed; // "1/1600"
  double f_number = 0.0;
  double focal_length_mm = 0.0;
  std::int32_t iso = 0;

  // Location and focus.
  GpsPosition gps;
  FocusDistance focus;

  /// Boolean options, indexed by the k_metadata_* bit positions.
  std::bitset<8> flags;

  [[nodiscard]] bool has_created() const { return flags.test(k_metadata_has_created); }
  void set_has_created(bool value) { flags.set(k_metadata_has_created, value); }
  [[nodiscard]] bool created_offset_derived() const { return flags.test(k_metadata_created_offset_derived); }
  void set_created_offset_derived(bool value) { flags.set(k_metadata_created_offset_derived, value); }
  [[nodiscard]] bool has_created_utc() const { return flags.test(k_metadata_has_created_utc); }
  void set_has_created_utc(bool value) { flags.set(k_metadata_has_created_utc, value); }
  [[nodiscard]] bool has_modified() const { return flags.test(k_metadata_has_modified); }
  void set_has_modified(bool value) { flags.set(k_metadata_has_modified, value); }

  /// Capture time as milliseconds since the Unix epoch. Uses the UTC instant
  /// when the time zone was known; otherwise the recorded wall clock is taken
  /// as UTC so the picture keeps the local date the camera stored. Returns 0
  /// when no capture time is available (the "Time unknown" bucket).
  [[nodiscard]] std::int64_t created_at_ms() const;
};

/// Extracts the metadata of a picture from its raw bytes. `mime_type` is an
/// optional hint; the container is detected from the payload itself. Unknown
/// or metadata-less pictures return an all-default `PhotoMetadata`.
[[nodiscard]] PhotoMetadata extract_metadata(std::string_view bytes, std::string_view mime_type = {});

/// Move-only callback of the asynchronous reader; always invoked on the
/// event-loop thread (through `Runtime::post`), so it may complete an HTTP
/// response. `UniqueFunction` (not `std::function`) follows the Dojio usage
/// guideline on callback type erasing.
using MetadataCallback = UniqueFunction<void(Result<PhotoMetadata>)>;

/// Reads the picture at `path` through dojio's asynchronous I/O and reports its
/// metadata. The parsing itself runs inline on the event loop. `runtime` must
/// outlive the operation (same contract as `Runtime::read_file_async`).
void read_metadata_async(Runtime& runtime, std::string path, MetadataCallback callback);
template <typename Callback> void read_metadata_async(Runtime& runtime, std::string path, Callback&& callback) {
  read_metadata_async(runtime, std::move(path), MetadataCallback(std::forward<Callback>(callback)));
}

/// Formats a signed decimal degree pair, e.g. "34.297067, 132.320556".
[[nodiscard]] std::string format_gps_decimal(double latitude, double longitude);
/// Formats a decimal degree pair as exiftool does, e.g.
/// 34 deg 17' 49.44" N, 132 deg 19' 14.00" E.
[[nodiscard]] std::string format_gps_dms(double latitude, double longitude);
/// Formats an exposure time in seconds as exiftool does ("1/1600", "2").
[[nodiscard]] std::string format_shutter_speed(double seconds);

} // namespace hyperpix
