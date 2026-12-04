#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <filesystem>

#include "crypto.hpp"
#include "file_io.hpp"
#include "imaging.hpp"
#include "library.hpp"
#include "test_fixtures.hpp"

using hyperpix::User;

namespace {

void write_demo_jpeg(const std::string& path, std::uint32_t seed) {
  (void)hyperpix::write_file(path, hyperpix::render_demo_jpeg(24, 24, seed));
}

} // namespace

TEST_CASE("user: a folder is indexed in place; deletion keeps every file") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);

  const std::string folder = dir.path + "/incoming";
  std::filesystem::create_directories(folder);
  write_demo_jpeg(folder + "/a.jpg", 1);
  write_demo_jpeg(folder + "/b.jpg", 2);
  (void)hyperpix::write_file(folder + "/notes.txt", "not a picture\n");

  const auto created = hyperpix::create_user(config, *db, "alice@test.local", folder, false);
  REQUIRE(created.has_value());
  CHECK(created->password_pending());
  CHECK(created->name == "alice@test.local"); // names are email addresses
  CHECK(created->library_dir == folder);
  CHECK(db->stats(created->id).assets == 2); // the .txt file is ignored
  for (const auto& asset : db->all_assets(created->id)) {
    CHECK(asset.original_path.rfind(folder, 0) == 0); // indexed in place, not copied
  }

  // An upload for a user without its own folder goes to the managed directory.
  const std::string managed_jpeg = hyperpix::render_demo_jpeg(20, 20, 7);
  const auto managed = hyperpix::store_asset_bytes(config, *db, created->id, "", "upload.jpg", managed_jpeg);
  REQUIRE(managed.has_value());
  CHECK(managed->asset.original_path.rfind(config.originals_dir, 0) == 0);
  CHECK(db->stats(created->id).assets == 3);

  const auto again = hyperpix::import_directory(config, *db, *created, folder);
  REQUIRE(again.has_value());
  CHECK(*again == 0); // already indexed

  const auto removed = hyperpix::delete_user(config, *db, "alice@test.local");
  REQUIRE(removed.has_value());
  CHECK(*removed == 3);
  CHECK_FALSE(db->user_by_email("alice@test.local").has_value());
  CHECK(db->stats(created->id).assets == 0);
  // no file is ever deleted
  CHECK(std::filesystem::exists(folder + "/a.jpg"));
  CHECK(std::filesystem::exists(folder + "/b.jpg"));
  CHECK(std::filesystem::exists(folder + "/notes.txt"));
  CHECK(std::filesystem::exists(managed->asset.original_path));
}

TEST_CASE("user: the collection folder can be changed with modify") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);

  const std::string first = dir.path + "/first";
  const std::string second = dir.path + "/second";
  std::filesystem::create_directories(first);
  std::filesystem::create_directories(second);
  write_demo_jpeg(first + "/a.jpg", 11);
  write_demo_jpeg(second + "/b.jpg", 12);
  write_demo_jpeg(second + "/c.jpg", 13);

  const auto created = hyperpix::create_user(config, *db, "dave@test.local", first, false);
  REQUIRE(created.has_value());
  CHECK(db->stats(created->id).assets == 1);

  const auto moved = hyperpix::modify_user(config, *db, "dave@test.local", second);
  REQUIRE(moved.has_value());
  CHECK(moved->library_dir == second);
  CHECK(moved->name == "dave@test.local");
  CHECK(db->stats(created->id).assets == 3); // the second folder is indexed on top of the first
  CHECK(*hyperpix::sync_library(config, *db, *moved) == 0);

  CHECK_FALSE(hyperpix::modify_user(config, *db, "dave@test.local", "/does/not/exist").has_value());
  CHECK_FALSE(hyperpix::modify_user(config, *db, "ghost@test.local", second).has_value());
}

TEST_CASE("user: reset clears the password and re-arms first-login setup") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  (void)hyperpix::create_user(config, *db, "carol@test.local", dir.path, false);
  {
    User user = *db->user_by_email("carol@test.local");
    user.password_hash = hyperpix::hash_password("secret");
    user.set_flag(hyperpix::k_user_password_pending, false);
    REQUIRE(db->put_user(user).has_value());
  }
  const auto reset = hyperpix::reset_user_password(*db, "carol@test.local");
  REQUIRE(reset.has_value());
  CHECK(reset->password_pending());
  CHECK(reset->password_hash.empty());
  CHECK_FALSE(hyperpix::reset_user_password(*db, "ghost@test.local").has_value());
}

TEST_CASE("user: email and folder are mandatory and validated") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const std::string folder = dir.path + "/pics";
  std::filesystem::create_directories(folder);

  REQUIRE(hyperpix::create_user(config, *db, "bob@test.local", folder, false).has_value());
  CHECK_FALSE(hyperpix::create_user(config, *db, "bob@test.local", folder, false).has_value()); // duplicate
  CHECK_FALSE(hyperpix::create_user(config, *db, "not-an-email", folder, false).has_value());   // bad email
  CHECK_FALSE(hyperpix::create_user(config, *db, "a@b", folder, false).has_value());           // no dotted domain
  CHECK_FALSE(hyperpix::create_user(config, *db, "x@test.local", "", false).has_value());      // folder required
  CHECK_FALSE(hyperpix::create_user(config, *db, "y@test.local", "/no/such/dir", false).has_value());
  CHECK_FALSE(hyperpix::delete_user(config, *db, "ghost@test.local").has_value());
}

TEST_CASE("user: legacy display names are normalized to the email") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  User user;
  user.id = hyperpix::random_uuid();
  user.email = "legacy@test.local";
  user.name = "Legacy Person";
  user.password_hash = hyperpix::hash_password("secret");
  user.created_at = hyperpix::now_ms();
  REQUIRE(db->put_user(user).has_value());
  CHECK(hyperpix::normalize_user_names(*db) == 1);
  CHECK(db->user_by_email("legacy@test.local")->name == "legacy@test.local");
  CHECK(hyperpix::normalize_user_names(*db) == 0);
}
