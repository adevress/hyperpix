#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <algorithm>
#include <span>

#include <fmt/format.h>
#include <imagekit/imagekit.hpp>

#include "db.hpp"
#include "file_io.hpp"
#include "library.hpp"
#include "models.hpp"
#include "test_fixtures.hpp"

#ifndef HYPERPIX_TEST_DATA_DIR
#define HYPERPIX_TEST_DATA_DIR "test_data"
#endif

namespace {

std::string reference(const std::string& name) { return std::string{HYPERPIX_TEST_DATA_DIR} + "/" + name; }

/// Copies a reference picture (test_data/<name>) to dest, verifying both ends.
void copy_into(const std::string& dest, const std::string& reference_name) {
  const auto bytes = hyperpix::read_file(reference(reference_name));
  REQUIRE(bytes.has_value());
  REQUIRE(hyperpix::write_file(dest, *bytes).has_value());
}

/// Writes raw bytes to a file (used for the non-picture fixtures).
void write_bytes(const std::string& dest, std::string_view bytes) {
  REQUIRE(hyperpix::write_file(dest, bytes).has_value());
}

struct Dirs {
  std::string media;
  std::string data;
};

Dirs make_dirs(const std::string& base, const std::string& name) {
  Dirs dirs{base + "/" + name + "-media", base + "/" + name + "-data"};
  std::filesystem::create_directories(dirs.media);
  std::filesystem::create_directories(dirs.data);
  return dirs;
}

std::optional<hyperpix::Asset> find_asset(hyperpix::Database& db, const std::string& owner, std::string_view name) {
  for (const auto& asset : db.all_assets(owner)) {
    if (asset.original_name == name) {
      return asset;
    }
  }
  return std::nullopt;
}

bool is_webp(std::string_view bytes) {
  return bytes.size() > 12 && bytes.substr(0, 4) == "RIFF" && bytes.substr(8, 4) == "WEBP";
}

/// A freshly created user with an empty media directory, ready to be populated.
hyperpix::User create_empty_user(hyperpix::Config& config, hyperpix::Database& db, const std::string& name,
                                 const Dirs& dirs) {
  auto user = hyperpix::create_user(config, db, name + "@test.local", dirs.media, dirs.data, false);
  REQUIRE(user.has_value());
  return *user;
}

} // namespace

TEST_CASE("scan: the real reference pictures are indexed, decoded and derived") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "real");
  hyperpix::User user = create_empty_user(config, *db, "real", dirs);
  CHECK(db->stats(user.id).assets == 0);

  // Android JPEG at the root, iPhone HEIC in a nested directory, plus PNG and a
  // JPEG with no EXIF, plus a file that must be ignored.
  copy_into(dirs.media + "/android.jpg", "test_android.jpg");
  std::filesystem::create_directories(dirs.media + "/camera/roll");
  copy_into(dirs.media + "/camera/roll/iphone.heic", "test_iphone.heic");
  copy_into(dirs.media + "/tiny.png", "fixtures/tiny.png");
  copy_into(dirs.media + "/camera/no_exif.jpg", "fixtures/no_exif.jpg");
  write_bytes(dirs.media + "/notes.txt", "not a picture\n");

  const auto report = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(report.has_value());
  CHECK(report->added == 4); // the .txt is ignored
  CHECK(report->updated == 0);
  CHECK(report->skipped == 0);
  CHECK(db->stats(user.id).assets == 4);

  // Android JPEG: dimensions and capture time from the real EXIF.
  const auto android = find_asset(*db, user.id, "android.jpg");
  REQUIRE(android.has_value());
  CHECK(android->kind == hyperpix::AssetKind::Image);
  CHECK(android->width == 4000);
  CHECK(android->height == 3000);
  CHECK(android->source_created_ms == 1703478278000LL);
  CHECK(android->mime_type == "image/jpeg");

  // iPhone HEIC, in a nested directory: the container parser + libde265 agree.
  const auto heic = find_asset(*db, user.id, "iphone.heic");
  REQUIRE(heic.has_value());
  CHECK(heic->kind == hyperpix::AssetKind::Image);
  CHECK(heic->width == 4032);
  CHECK(heic->height == 3024);
  CHECK(heic->source_created_ms == 1554446298000LL);
  CHECK(heic->original_path.find("/camera/roll/") != std::string::npos);
  CHECK(heic->thumbnail_path.rfind(dirs.data + "/thumbs", 0) == 0);

  // PNG.
  const auto png = find_asset(*db, user.id, "tiny.png");
  REQUIRE(png.has_value());
  CHECK(png->kind == hyperpix::AssetKind::Image);
  CHECK(png->width == 20);
  CHECK(png->height == 10);

  // JPEG without EXIF: dimensions from the SOF walker, no capture time.
  const auto no_exif = find_asset(*db, user.id, "no_exif.jpg");
  REQUIRE(no_exif.has_value());
  CHECK(no_exif->width == 4000);
  CHECK(no_exif->height == 3000);
  CHECK(no_exif->source_created_ms == 0);

  // Every decoded picture got a real WebP thumbnail and preview on disk.
  for (const auto& asset : db->all_assets(user.id)) {
    CHECK_FALSE(asset.thumbnail_path.empty());
    CHECK_FALSE(asset.preview_path.empty());
    const auto thumbnail = hyperpix::read_file(asset.thumbnail_path);
    const auto preview = hyperpix::read_file(asset.preview_path);
    REQUIRE(thumbnail.has_value());
    REQUIRE(preview.has_value());
    CHECK(is_webp(*thumbnail));
    CHECK(is_webp(*preview));
  }

  // For a real 4000x3000 capture the 400 px thumbnail is much smaller than the
  // 1600 px preview (tiny fixtures clamp to the source size and are similar).
  const auto large_thumb = hyperpix::read_file(android->thumbnail_path);
  const auto large_preview = hyperpix::read_file(android->preview_path);
  REQUIRE(large_thumb.has_value());
  REQUIRE(large_preview.has_value());
  CHECK(large_thumb->size() < large_preview->size());
}

TEST_CASE("scan: an unchanged collection is skipped without being read") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "rescan");
  hyperpix::User user = create_empty_user(config, *db, "rescan", dirs);
  copy_into(dirs.media + "/android.jpg", "test_android.jpg");
  copy_into(dirs.media + "/iphone.heic", "test_iphone.heic");

  REQUIRE(hyperpix::scan_library_wait(config, *db, user)->added == 2);

  const auto again = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(again.has_value());
  CHECK(again->added == 0);
  CHECK(again->updated == 0);
  CHECK(again->skipped == 2); // never opened again
}

TEST_CASE("scan: a changed file is re-indexed in place and keeps its identity") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "changed");
  hyperpix::User user = create_empty_user(config, *db, "changed", dirs);
  copy_into(dirs.media + "/a.jpg", "test_android.jpg");
  copy_into(dirs.media + "/b.png", "fixtures/tiny.png");
  REQUIRE(hyperpix::scan_library_wait(config, *db, user)->added == 2);

  const auto before = find_asset(*db, user.id, "a.jpg");
  REQUIRE(before.has_value());
  const std::string before_id = before->id;
  const std::int64_t before_mtime = before->source_mtime_ns;

  // Replace the picture with different content and push the mtime forward.
  copy_into(dirs.media + "/a.jpg", "fixtures/tiny.png");
  std::filesystem::last_write_time(dirs.media + "/a.jpg",
                                   std::filesystem::file_time_type::clock::now() + std::chrono::seconds{10});

  const auto changed = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(changed.has_value());
  CHECK(changed->added == 0);
  CHECK(changed->updated == 1);
  CHECK(changed->skipped == 1);

  const auto after = find_asset(*db, user.id, "a.jpg");
  REQUIRE(after.has_value());
  CHECK(after->id == before_id); // updated in place, album/tag identity kept
  CHECK(after->source_mtime_ns != before_mtime);
  CHECK(after->width == 20); // now the PNG's dimensions
  CHECK(after->height == 10);
  REQUIRE(hyperpix::scan_library_wait(config, *db, user)->updated == 0); // settled
}

TEST_CASE("scan: progress counts media only, is monotonic and reaches the total") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "progress");
  hyperpix::User user = create_empty_user(config, *db, "progress", dirs);
  copy_into(dirs.media + "/one.jpg", "fixtures/no_exif.jpg");
  copy_into(dirs.media + "/two.heic", "test_iphone.heic");
  write_bytes(dirs.media + "/clip.mp4", std::string(4096, '\x01'));
  write_bytes(dirs.media + "/anim.gif", "GIF89a-not-really");
  write_bytes(dirs.media + "/readme.txt", "ignore me\n");

  bool saw_listing = false;
  std::uint64_t total = 0;
  std::uint64_t last_scanned = 0;
  std::uint64_t indexed = 0;
  hyperpix::ScanProgressFn progress{[&](const hyperpix::ScanProgress& event) {
    if (event.total == 0) {
      saw_listing = true;
      return;
    }
    CHECK(event.scanned >= last_scanned); // monotonic
    last_scanned = event.scanned;
    total = event.total;
    indexed = event.indexed;
  }};

  const auto report = hyperpix::scan_library_wait(config, *db, user, &progress);
  REQUIRE(report.has_value());
  CHECK(saw_listing);
  CHECK(total == 4); // 2 pictures + 1 video + 1 gif; the .txt is not media
  CHECK(last_scanned == total);
  CHECK(indexed == report->added + report->updated);
  CHECK(report->added + report->skipped == total);
}

TEST_CASE("scan: videos and unsupported formats are indexed without derivatives") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "formats");
  hyperpix::User user = create_empty_user(config, *db, "formats", dirs);
  write_bytes(dirs.media + "/clip.mp4", std::string(8192, '\x02'));
  write_bytes(dirs.media + "/anim.gif", "GIF89a-not-really");
  copy_into(dirs.media + "/photo.jpg", "fixtures/tiny.png"); // real, < 256 KiB

  const auto report = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(report.has_value());
  CHECK(report->added == 3);

  const auto video = find_asset(*db, user.id, "clip.mp4");
  REQUIRE(video.has_value());
  CHECK(video->kind == hyperpix::AssetKind::Video);
  CHECK(video->thumbnail_path.empty()); // never decoded
  const auto gif = find_asset(*db, user.id, "anim.gif");
  REQUIRE(gif.has_value());
  CHECK(gif->kind == hyperpix::AssetKind::Other);
  CHECK(gif->thumbnail_path.empty());
  CHECK(db->stats(user.id).videos == 1);
}

TEST_CASE("scan: a zero-byte picture is counted but not indexed") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "empty");
  hyperpix::User user = create_empty_user(config, *db, "empty", dirs);
  write_bytes(dirs.media + "/empty.jpg", "");

  std::uint64_t total = 0;
  std::uint64_t scanned = 0;
  hyperpix::ScanProgressFn progress{[&](const hyperpix::ScanProgress& event) {
    if (event.total == 0) {
      return;
    }
    total = event.total;
    scanned = event.scanned;
  }};
  const auto report = hyperpix::scan_library_wait(config, *db, user, &progress);
  REQUIRE(report.has_value());
  CHECK(total == 1);       // counted as a candidate
  CHECK(scanned == total); // inspected, then discarded
  CHECK(report->added == 0);
  CHECK(report->skipped == 0);
  CHECK(db->stats(user.id).assets == 0);
}

TEST_CASE("scan: more candidates than the 64-slot bound pause and resume the walk") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "parallel");
  hyperpix::User user = create_empty_user(config, *db, "parallel", dirs);

  const auto png = hyperpix::read_file(reference("fixtures/tiny.png"));
  REQUIRE(png.has_value());
  for (std::uint32_t i = 0; i < 80; i += 1) { // 80 > 64: the walk must pause
    REQUIRE(hyperpix::write_file(fmt::format("{}/pic_{:03}.png", dirs.media, i), *png).has_value());
  }

  const auto report = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(report.has_value());
  CHECK(report->added == 80);
  CHECK(db->stats(user.id).assets == 80);
  std::uint64_t with_thumbnail = 0;
  for (const auto& asset : db->all_assets(user.id)) {
    if (!asset.thumbnail_path.empty()) {
      with_thumbnail += 1;
    }
  }
  CHECK(with_thumbnail == 80);

  // A second pass skips all of them: the pause/resume never lost or repeated a
  // file.
  const auto again = hyperpix::scan_library_wait(config, *db, user);
  REQUIRE(again.has_value());
  CHECK(again->added == 0);
  CHECK(again->updated == 0);
  CHECK(again->skipped == 80);
}

namespace {

void feed_all(imagekit::DecodeSession& session, std::string_view bytes, std::size_t chunk) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const std::size_t count = std::min(chunk, bytes.size() - offset);
    const bool complete = session.feed(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(bytes.data() + offset), count));
    CHECK(complete);
    offset += count;
  }
}

/// Feeds a reference picture through a DecodeSession in `chunk`-sized pieces
/// and checks the streamed result matches the whole-buffer decode byte for byte.
void check_stream_matches(const std::string& name, const std::string& mime, std::size_t chunk) {
  const auto bytes = hyperpix::read_file(reference(name));
  REQUIRE(bytes.has_value());
  const hyperpix::DerivedImages whole = hyperpix::derive_images(*bytes, mime);
  REQUIRE(whole.ok());

  imagekit::DecodeSession session(bytes->size(), mime);
  REQUIRE(session.valid());
  feed_all(session, *bytes, chunk);
  const imagekit::DerivedImages streamed = session.finish();

  CHECK(streamed.info.width == whole.info.width);
  CHECK(streamed.info.height == whole.info.height);
  CHECK(streamed.thumbnail_webp == whole.thumbnail_webp);
  CHECK(streamed.preview_webp == whole.preview_webp);
}

} // namespace

TEST_CASE("imagekit: the streaming session matches the whole-buffer decode") {
  // A real 5 MiB JPEG fed in modest chunks, a 3 MiB HEIC in 64 KiB chunks (the
  // scan's read size) and a tiny PNG fed a few bytes at a time.
  check_stream_matches("test_android.jpg", "image/jpeg", 64 * 1024);
  check_stream_matches("test_android.jpg", "image/jpeg", 4093); // odd chunk
  check_stream_matches("test_iphone.heic", "image/heic", 64 * 1024);
  check_stream_matches("fixtures/tiny.png", "image/png", 3);
}

TEST_CASE("imagekit: a truncated or overfed session stays bounded") {
  const auto jpeg = hyperpix::read_file(reference("test_android.jpg"));
  REQUIRE(jpeg.has_value());

  // Only the first 100 bytes: the decoder must give up cleanly, not crash.
  {
    imagekit::DecodeSession session(100, "image/jpeg");
    REQUIRE(session.valid());
    const bool complete = session.feed(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(jpeg->data()), 100));
    CHECK(complete);
    const imagekit::DerivedImages result = session.finish();
    CHECK(result.thumbnail_webp.empty());
    CHECK(session.bytes().size() == 100);
  }

  // A chunk larger than the announced size: the extra bytes are refused and the
  // staged prefix is still what gets decoded.
  {
    imagekit::DecodeSession session(16, "image/jpeg");
    REQUIRE(session.valid());
    const bool complete = session.feed(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(jpeg->data()), 64));
    CHECK_FALSE(complete);
    CHECK(session.bytes().size() == 16);
  }

  // Zero size disables the staging area; finish() is a clean empty result.
  {
    imagekit::DecodeSession session(0, "image/jpeg");
    CHECK_FALSE(session.valid());
    CHECK(session.finish().thumbnail_webp.empty());
  }
}

TEST_CASE("scan: a missing directory is reported as an error") {
  hyperpix::test::TempDir dir;
  hyperpix::Config config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "missing");
  hyperpix::User user = create_empty_user(config, *db, "missing", dirs);

  const auto report = hyperpix::scan_directory_wait(config, *db, user, dirs.media + "/does-not-exist");
  CHECK_FALSE(report.has_value());
  CHECK_FALSE(report.error().empty());
}
