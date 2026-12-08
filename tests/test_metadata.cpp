#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory_resource>
#include <string>
#include <utility>

#include "file_io.hpp"
#include "imaging.hpp"
#include "metadata.hpp"
#include "runtime.hpp"

#ifndef HYPERPIX_TEST_DATA_DIR
#define HYPERPIX_TEST_DATA_DIR "test_data"
#endif

namespace {

std::string reference_picture(const std::string& name) {
  return std::string{HYPERPIX_TEST_DATA_DIR} + "/" + name;
}

hyperpix::PhotoMetadata load(const std::string& name) {
  const auto bytes = hyperpix::read_file(reference_picture(name));
  REQUIRE(bytes.has_value());
  return hyperpix::extract_metadata(*bytes);
}

/// Async outcome shared by value between the dojio callbacks (Dojio usage
/// guideline #1: no reference captures in callbacks).
struct MetadataOutcome {
  std::atomic<bool> done{false};
  hyperpix::PhotoMetadata result;
  std::string error;
};

} // namespace

TEST_CASE("metadata: the iPhone HEIC matches the exiftool reference") {
  const hyperpix::PhotoMetadata metadata = load("test_iphone.heic");

  CHECK(metadata.make == "Apple");
  CHECK(metadata.model == "iPhone 8");
  CHECK(metadata.lens == "iPhone 8 back camera 3.99mm f/1.8");
  CHECK(metadata.software == "12.1.4");
  CHECK(metadata.width == 4032);
  CHECK(metadata.height == 3024);

  CHECK(metadata.has_created());
  CHECK(metadata.created_at == "2019-04-05 15:38:18");
  CHECK(metadata.created_subseconds == "089");
  // No OffsetTime tag in this file: the +09:00 zone is derived from GPS.
  CHECK(metadata.created_offset == "+09:00");
  CHECK(metadata.created_offset_derived());
  CHECK(metadata.has_created_utc());
  CHECK(metadata.created_utc_ms == 1554446298000LL);

  CHECK(metadata.has_modified());
  CHECK(metadata.modified_at == "2019-04-05 15:38:18");

  CHECK(metadata.shutter_speed == "1/1799");
  CHECK(metadata.f_number == doctest::Approx(1.8));
  CHECK(metadata.focal_length_mm == doctest::Approx(3.99));
  CHECK(metadata.iso == 20);

  CHECK(metadata.gps.valid);
  CHECK(metadata.gps.latitude == doctest::Approx(34.2970666666667));
  CHECK(metadata.gps.longitude == doctest::Approx(132.320555555556));
  CHECK(metadata.gps.decimal() == "34.297067, 132.320556");
  CHECK(metadata.gps.dms() == "34 deg 17' 49.44\" N, 132 deg 19' 14.00\" E");

  // Apple maker note FocusDistanceRange, min/max normalized.
  CHECK(metadata.focus.valid);
  CHECK(metadata.focus.min_meters == doctest::Approx(32.75390625));
  CHECK(metadata.focus.max_meters == doctest::Approx(49.41015625));
  CHECK(metadata.focus.format() == "32.75 - 49.41 m");
}

TEST_CASE("metadata: the Android JPEG matches the exiftool reference") {
  const hyperpix::PhotoMetadata metadata = load("test_android.jpg");

  CHECK(metadata.make == "HMD Global");
  CHECK(metadata.model == "Nokia XR20");
  CHECK(metadata.lens.empty());
  CHECK(metadata.width == 4000);
  CHECK(metadata.height == 3000);

  CHECK(metadata.has_created());
  CHECK(metadata.created_at == "2023-12-25 13:24:38");
  CHECK(metadata.created_subseconds == "867797");
  // OffsetTimeOriginal is explicit in this file (Japan Standard Time).
  CHECK(metadata.created_offset == "+09:00");
  CHECK_FALSE(metadata.created_offset_derived());
  CHECK(metadata.has_created_utc());
  CHECK(metadata.created_utc_ms == 1703478278000LL);

  CHECK(metadata.has_modified());
  CHECK(metadata.modified_at == "2023-12-25 13:24:38");
  CHECK(metadata.modified_offset == "+09:00");

  // exiftool prints the rounded fraction, not the raw 312587/500000000.
  CHECK(metadata.shutter_speed == "1/1600");
  CHECK(metadata.f_number == doctest::Approx(1.79));
  CHECK(metadata.focal_length_mm == doctest::Approx(4.74));
  CHECK(metadata.iso == 100);

  CHECK_FALSE(metadata.gps.valid);
  CHECK_FALSE(metadata.focus.valid);
}

TEST_CASE("metadata: a JPEG without EXIF still reports its dimensions") {
  // test_android.jpg with its APP1 segments stripped: the SOF0 walker must
  // still recover the dimensions while every EXIF field stays neutral.
  const auto jpeg = hyperpix::read_file(reference_picture("fixtures/no_exif.jpg"));
  REQUIRE(jpeg.has_value());
  const hyperpix::PhotoMetadata metadata = hyperpix::extract_metadata(*jpeg);
  CHECK(metadata.width == 4000);
  CHECK(metadata.height == 3000);
  CHECK_FALSE(metadata.has_created());
  CHECK(metadata.model.empty());
  CHECK_FALSE(metadata.gps.valid);
}

TEST_CASE("metadata: empty and unknown payloads yield neutral defaults") {
  const hyperpix::PhotoMetadata empty = hyperpix::extract_metadata("");
  CHECK(empty.width == 0);
  CHECK_FALSE(empty.has_created());
  CHECK_FALSE(empty.gps.valid);

  const std::string garbage = "not a picture at all, just some bytes";
  const hyperpix::PhotoMetadata unknown = hyperpix::extract_metadata(garbage, "application/octet-stream");
  CHECK(unknown.width == 0);
  CHECK(unknown.model.empty());
}

TEST_CASE("metadata: truncated and malformed payloads stay in bounds") {
  const auto jpeg = hyperpix::read_file(reference_picture("test_android.jpg"));
  REQUIRE(jpeg.has_value());
  const auto heic = hyperpix::read_file(reference_picture("test_iphone.heic"));
  REQUIRE(heic.has_value());

  // Every prefix of a tiny ISO-BMFF header walks the box parser past the end at
  // least once; the bounds checks must turn that into neutral values, not UB.
  const std::string boxes = std::string{"\x00\x00\x00\x0c" "ftyp" "heic", 12} +
                            std::string{"\x00\x00\x00\x0c" "meta" "\x00\x00\x00\x00", 12};
  for (std::size_t length = 0; length <= boxes.size(); length += 1) {
    const hyperpix::PhotoMetadata metadata = hyperpix::extract_metadata(boxes.substr(0, length), "image/heic");
    CHECK(metadata.width >= 0);
    CHECK(metadata.height >= 0);
  }

  // Coarse prefixes of the real reference pictures (JPEG SOF walker + HEIF box
  // walker), plus non-picture bytes.
  for (std::size_t length = 0; length <= 8192; length += 53) {
    (void)hyperpix::extract_metadata(std::string_view{jpeg->data(), length}, "image/jpeg");
    (void)hyperpix::extract_metadata(std::string_view{heic->data(), length}, "image/heic");
  }
  const std::string garbage(2048, '\x41');
  const hyperpix::PhotoMetadata unknown = hyperpix::extract_metadata(garbage, "image/heic");
  CHECK(unknown.width == 0);
  CHECK(unknown.height == 0);
}

TEST_CASE("metadata: formatting helpers follow the exiftool conventions") {
  CHECK(hyperpix::format_gps_decimal(34.2970666667, 132.3205555556) == "34.297067, 132.320556");
  CHECK(hyperpix::format_gps_decimal(-33.8688, 151.2093) == "-33.868800, 151.209300");
  CHECK(hyperpix::format_gps_dms(-33.8688, 151.2093) == "33 deg 52' 7.68\" S, 151 deg 12' 33.48\" E");
  CHECK(hyperpix::format_shutter_speed(1.0 / 1600.0) == "1/1600");
  CHECK(hyperpix::format_shutter_speed(1.0 / 1799.0) == "1/1799");
  CHECK(hyperpix::format_shutter_speed(2.0) == "2");
  CHECK(hyperpix::format_shutter_speed(0.0).empty());
}

TEST_CASE("metadata: the dojio async reader returns the same metadata") {
  const std::string path = reference_picture("test_iphone.heic");
  const auto bytes = hyperpix::read_file(path);
  REQUIRE(bytes.has_value());
  const hyperpix::PhotoMetadata expected = hyperpix::extract_metadata(*bytes);

  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 256});
  REQUIRE(engine.has_value());
  hyperpix::Runtime runtime{**engine};
  REQUIRE(runtime.start());
  runtime.arm();

  auto outcome = dojio::SharedValue<MetadataOutcome>::make(std::pmr::new_delete_resource());
  hyperpix::read_metadata_async(runtime, path, [outcome](hyperpix::Result<hyperpix::PhotoMetadata> metadata) {
    if (metadata.has_value()) {
      outcome->result = std::move(*metadata);
    } else {
      outcome->error = metadata.error();
    }
    outcome->done.store(true);
  });

  for (std::uint64_t i = 0; i < 400000 && !outcome->done.load(); i += 1) {
    (**engine).process(dojio::RingEngine::ProcessMode::NonBlocking, 64);
  }
  REQUIRE(outcome->done.load());
  CHECK(outcome->error.empty());
  CHECK(outcome->result.model == expected.model);
  CHECK(outcome->result.created_at == expected.created_at);
  CHECK(outcome->result.created_offset == expected.created_offset);
  CHECK(outcome->result.gps.latitude == doctest::Approx(expected.gps.latitude));
  CHECK(outcome->result.width == expected.width);
  CHECK(outcome->result.height == expected.height);
}

TEST_CASE("metadata: the dojio async reader reports a missing file") {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 256});
  REQUIRE(engine.has_value());
  hyperpix::Runtime runtime{**engine};
  REQUIRE(runtime.start());
  runtime.arm();

  auto outcome = dojio::SharedValue<MetadataOutcome>::make(std::pmr::new_delete_resource());
  hyperpix::read_metadata_async(runtime, "/nonexistent/hyperpix/picture.heic",
                                [outcome](hyperpix::Result<hyperpix::PhotoMetadata> metadata) {
                                  if (!metadata.has_value()) {
                                    outcome->error = metadata.error();
                                  }
                                  outcome->done.store(true);
                                });
  for (std::uint64_t i = 0; i < 400000 && !outcome->done.load(); i += 1) {
    (**engine).process(dojio::RingEngine::ProcessMode::NonBlocking, 64);
  }
  REQUIRE(outcome->done.load());
  CHECK_FALSE(outcome->error.empty());
}
