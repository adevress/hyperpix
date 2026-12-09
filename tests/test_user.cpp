#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "crypto.hpp"
#include "file_io.hpp"
#include "imaging.hpp"
#include "library.hpp"
#include "test_fixtures.hpp"

using hyperpix::User;

namespace {

void write_demo_jpeg(const std::string& path, std::uint32_t seed) {
  (void)hyperpix::write_file(path, hyperpix::render_demo_image(24, 24, seed));
}

/// A media directory and a distinct data directory, both created under base.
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

} // namespace

TEST_CASE("user: the media directory is indexed in place; deletion keeps every file") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "alice");

  write_demo_jpeg(dirs.media + "/a.jpg", 1);
  write_demo_jpeg(dirs.media + "/b.jpg", 2);
  (void)hyperpix::write_file(dirs.media + "/notes.txt", "not a picture\n");

  const auto created = hyperpix::create_user(config, *db, "alice@test.local", dirs.media, dirs.data, false);
  REQUIRE(created.has_value());
  CHECK(created->password_pending());
  CHECK(created->name == "alice@test.local"); // names are email addresses
  CHECK(created->media_dir == dirs.media);
  CHECK(created->data_dir == dirs.data);
  CHECK(db->stats(created->id).assets == 2); // the .txt file is ignored
  for (const auto& asset : db->all_assets(created->id)) {
    CHECK(asset.original_path.rfind(dirs.media, 0) == 0); // indexed in place, not copied
    // thumbnails and previews live in the account's data directory
    CHECK(asset.thumbnail_path.rfind(dirs.data + "/thumbs", 0) == 0);
    CHECK(asset.preview_path.rfind(dirs.data + "/thumbs", 0) == 0);
    CHECK(std::filesystem::exists(asset.thumbnail_path));
  }

  // An upload is written into the account's media directory.
  const std::string jpeg = hyperpix::render_demo_image(20, 20, 7);
  const auto upload = hyperpix::store_asset_bytes(config, *db, created->id, created->media_dir, created->data_dir,
                                                  "upload.jpg", jpeg);
  REQUIRE(upload.has_value());
  CHECK(upload->asset.original_path.rfind(dirs.media, 0) == 0);
  CHECK(db->stats(created->id).assets == 3);

  // Legacy fallback: no account directories means the instance-wide ones.
  const std::string other_jpeg = hyperpix::render_demo_image(20, 20, 8);
  const auto managed = hyperpix::store_asset_bytes(config, *db, created->id, "", "", "managed.jpg", other_jpeg);
  REQUIRE(managed.has_value());
  CHECK(managed->asset.original_path.rfind(config.originals_dir, 0) == 0);

  const auto again = hyperpix::scan_directory_wait(config, *db, *created, dirs.media);
  REQUIRE(again.has_value());
  CHECK(again->added == 0); // already indexed
  CHECK(again->updated == 0);
  CHECK(again->skipped == 3); // a.jpg, b.jpg and the upload are unchanged and not re-read

  const auto removed = hyperpix::delete_user(config, *db, "alice@test.local");
  REQUIRE(removed.has_value());
  CHECK(*removed == 4);
  CHECK_FALSE(db->user_by_email("alice@test.local").has_value());
  CHECK(db->stats(created->id).assets == 0);
  // no file is ever deleted
  CHECK(std::filesystem::exists(dirs.media + "/a.jpg"));
  CHECK(std::filesystem::exists(dirs.media + "/b.jpg"));
  CHECK(std::filesystem::exists(dirs.media + "/notes.txt"));
  CHECK(std::filesystem::exists(upload->asset.original_path));
}

TEST_CASE("user: creating an account reports scan progress") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "scan");
  write_demo_jpeg(dirs.media + "/a.jpg", 21);
  write_demo_jpeg(dirs.media + "/b.jpg", 22);
  (void)hyperpix::write_file(dirs.media + "/readme.txt", "not a picture\n");

  bool saw_listing = false;
  std::uint64_t total = 0;
  std::uint64_t indexed = 0;
  std::uint64_t last_scanned = 0;
  hyperpix::ScanProgressFn progress{[&](const hyperpix::ScanProgress& event) {
    if (event.total == 0) { // the directory is still being listed
      saw_listing = true;
      CHECK(event.current == dirs.media);
      return;
    }
    CHECK(event.scanned >= last_scanned); // monotonic
    last_scanned = event.scanned;
    total = event.total;
    indexed = event.indexed;
  }};

  const auto created =
      hyperpix::create_user(config, *db, "scan@test.local", dirs.media, dirs.data, false, &progress);
  REQUIRE(created.has_value());
  CHECK(saw_listing);
  CHECK(total == 2); // only the media files are counted; the text file is ignored
  CHECK(indexed == 2);
  CHECK(last_scanned == total);
}

TEST_CASE("user: scan re-indexes changed pictures and skips unchanged ones") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "rescan");
  write_demo_jpeg(dirs.media + "/a.jpg", 31);
  write_demo_jpeg(dirs.media + "/b.jpg", 32);

  const auto created = hyperpix::create_user(config, *db, "scan@test.local", dirs.media, dirs.data, false);
  REQUIRE(created.has_value());
  CHECK(db->stats(created->id).assets == 2);

  // Every already-indexed picture keeps its tuple: nothing is read again.
  const auto unchanged = hyperpix::scan_library_wait(config, *db, *created);
  REQUIRE(unchanged.has_value());
  CHECK(unchanged->added == 0);
  CHECK(unchanged->updated == 0);
  CHECK(unchanged->skipped == 2);

  const auto asset_for = [&](std::string_view name) {
    for (const auto& asset : db->all_assets(created->id)) {
      if (asset.original_name == name) {
        return asset;
      }
    }
    return hyperpix::Asset{};
  };
  const hyperpix::Asset before = asset_for("a.jpg");
  REQUIRE_FALSE(before.id.empty());

  // Rewrite a.jpg with different bytes and a pushed-forward mtime: the tuple
  // changed, so the record is re-indexed in place (same id, new mtime).
  write_demo_jpeg(dirs.media + "/a.jpg", 33);
  std::filesystem::last_write_time(dirs.media + "/a.jpg",
                                   std::filesystem::file_time_type::clock::now() + std::chrono::seconds{5});
  const auto changed = hyperpix::scan_library_wait(config, *db, *created);
  REQUIRE(changed.has_value());
  CHECK(changed->added == 0);
  CHECK(changed->updated == 1);
  CHECK(changed->skipped == 1);
  const hyperpix::Asset after = asset_for("a.jpg");
  CHECK(after.id == before.id); // updated in place, not re-created
  CHECK(after.source_mtime_ns != before.source_mtime_ns);
  CHECK(after.updated_at >= before.updated_at);

  // A picture dropped into the folder outside Hyperpix is picked up as new.
  write_demo_jpeg(dirs.media + "/c.jpg", 34);
  const auto extended = hyperpix::scan_library_wait(config, *db, *created);
  REQUIRE(extended.has_value());
  CHECK(extended->added == 1);
  CHECK(extended->updated == 0);
  CHECK(extended->skipped == 2);
  CHECK(db->stats(created->id).assets == 3);
}

TEST_CASE("user: the media and data directories can be changed with modify") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs first = make_dirs(dir.path, "first");
  const Dirs second = make_dirs(dir.path, "second");
  write_demo_jpeg(first.media + "/a.jpg", 11);
  write_demo_jpeg(second.media + "/b.jpg", 12);
  write_demo_jpeg(second.media + "/c.jpg", 13);

  const auto created = hyperpix::create_user(config, *db, "dave@test.local", first.media, first.data, false);
  REQUIRE(created.has_value());
  CHECK(db->stats(created->id).assets == 1);

  // Same data directory, new media directory: the media directory is re-indexed.
  const auto moved = hyperpix::modify_user(config, *db, "dave@test.local", second.media, first.data);
  REQUIRE(moved.has_value());
  CHECK(moved->media_dir == second.media);
  CHECK(moved->data_dir == first.data);
  CHECK(moved->name == "dave@test.local");
  CHECK(db->stats(created->id).assets == 3); // the second folder is indexed on top of the first
  CHECK(hyperpix::scan_library_wait(config, *db, *moved)->added == 0);

  // Moving the data directory is persisted without re-indexing.
  const auto relocated = hyperpix::modify_user(config, *db, "dave@test.local", second.media, second.data);
  REQUIRE(relocated.has_value());
  CHECK(relocated->data_dir == second.data);
  CHECK(db->stats(created->id).assets == 3);

  CHECK_FALSE(hyperpix::modify_user(config, *db, "dave@test.local", "/does/not/exist", second.data).has_value());
  CHECK_FALSE(hyperpix::modify_user(config, *db, "ghost@test.local", second.media, second.data).has_value());
}

TEST_CASE("user: passwd sets and changes the password of an existing account") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "paula");
  const auto created = hyperpix::create_user(config, *db, "paula@test.local", dirs.media, dirs.data, false);
  REQUIRE(created.has_value());
  CHECK(created->password_pending());
  CHECK(created->password_hash.empty());

  // No password can be verified before one is set.
  CHECK_FALSE(hyperpix::verify_password("secret", created->password_hash));

  const auto set = hyperpix::set_user_password(*db, "paula@test.local", "secret");
  REQUIRE(set.has_value());
  CHECK_FALSE(set->password_pending());
  CHECK(hyperpix::verify_password("secret", set->password_hash));

  // A second call changes the password in place.
  const auto changed = hyperpix::set_user_password(*db, "paula@test.local", "another");
  REQUIRE(changed.has_value());
  CHECK(hyperpix::verify_password("another", changed->password_hash));
  CHECK_FALSE(hyperpix::verify_password("secret", changed->password_hash));

  CHECK_FALSE(hyperpix::set_user_password(*db, "paula@test.local", "short").has_value()); // too short
  CHECK_FALSE(hyperpix::set_user_password(*db, "paula@test.local", "").has_value());      // empty
  CHECK_FALSE(hyperpix::set_user_password(*db, "ghost@test.local", "secret").has_value()); // unknown user
}

TEST_CASE("user: a password change survives a database reopen and keeps the account intact") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  const Dirs dirs = make_dirs(dir.path, "persist");
  {
    auto db = hyperpix::test::open_db(config);
    const auto created = hyperpix::create_user(config, *db, "persist@test.local", dirs.media, dirs.data, true);
    REQUIRE(created.has_value());
    REQUIRE(hyperpix::set_user_password(*db, "persist@test.local", "first-secret").has_value());
    db->close();
  }

  // A fresh handle on the same database reads back the new credential.
  auto db = hyperpix::test::open_db(config);
  const auto loaded = db->user_by_email("persist@test.local");
  REQUIRE(loaded.has_value());
  CHECK_FALSE(loaded->password_pending());
  CHECK(hyperpix::verify_password("first-secret", loaded->password_hash));
  CHECK_FALSE(hyperpix::verify_password("second-secret", loaded->password_hash));

  // Changing the password leaves the email, name, directories and admin flag alone.
  REQUIRE(hyperpix::set_user_password(*db, "persist@test.local", "second-secret").has_value());
  const auto changed = db->user_by_email("persist@test.local");
  REQUIRE(changed.has_value());
  CHECK(hyperpix::verify_password("second-secret", changed->password_hash));
  CHECK_FALSE(hyperpix::verify_password("first-secret", changed->password_hash));
  CHECK(changed->is_admin());
  CHECK(changed->email == "persist@test.local");
  CHECK(changed->name == "persist@test.local");
  CHECK(changed->media_dir == dirs.media);
  CHECK(changed->data_dir == dirs.data);

  // Six characters is the minimum; five are refused without disturbing the
  // current password.
  CHECK_FALSE(hyperpix::set_user_password(*db, "persist@test.local", "abcde").has_value());
  CHECK(hyperpix::verify_password("second-secret", db->user_by_email("persist@test.local")->password_hash));
  REQUIRE(hyperpix::set_user_password(*db, "persist@test.local", "abcdef").has_value());
  CHECK(hyperpix::verify_password("abcdef", db->user_by_email("persist@test.local")->password_hash));
}

TEST_CASE("user: reset locks the account and passwd unlocks it again") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "lock");
  (void)hyperpix::create_user(config, *db, "lock@test.local", dirs.media, dirs.data, false);

  REQUIRE(hyperpix::set_user_password(*db, "lock@test.local", "unlock-me").has_value());
  CHECK(hyperpix::verify_password("unlock-me", db->user_by_email("lock@test.local")->password_hash));

  // reset removes the credential: there is no password to verify against.
  const auto locked = hyperpix::reset_user_password(*db, "lock@test.local");
  REQUIRE(locked.has_value());
  CHECK(locked->password_pending());
  CHECK_FALSE(hyperpix::verify_password("unlock-me", locked->password_hash));
  CHECK_FALSE(hyperpix::set_user_password(*db, "lock@test.local", "bad").has_value()); // still validated

  // passwd defines a new one and clears the pending flag.
  const auto unlocked = hyperpix::set_user_password(*db, "lock@test.local", "unlock-me-2");
  REQUIRE(unlocked.has_value());
  CHECK_FALSE(unlocked->password_pending());
  CHECK(hyperpix::verify_password("unlock-me-2", unlocked->password_hash));
  CHECK_FALSE(hyperpix::verify_password("unlock-me", unlocked->password_hash));
}

TEST_CASE("user: changing one account's password leaves the other untouched") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs first = make_dirs(dir.path, "alpha");
  const Dirs second = make_dirs(dir.path, "bravo");
  (void)hyperpix::create_user(config, *db, "alpha@test.local", first.media, first.data, false);
  (void)hyperpix::create_user(config, *db, "bravo@test.local", second.media, second.data, false);

  REQUIRE(hyperpix::set_user_password(*db, "alpha@test.local", "alpha-secret").has_value());
  REQUIRE(hyperpix::set_user_password(*db, "bravo@test.local", "bravo-secret").has_value());
  const auto alpha = db->user_by_email("alpha@test.local");
  const auto bravo = db->user_by_email("bravo@test.local");
  REQUIRE(alpha.has_value());
  REQUIRE(bravo.has_value());
  CHECK(hyperpix::verify_password("alpha-secret", alpha->password_hash));
  CHECK_FALSE(hyperpix::verify_password("bravo-secret", alpha->password_hash));
  CHECK(hyperpix::verify_password("bravo-secret", bravo->password_hash));
  CHECK_FALSE(hyperpix::verify_password("alpha-secret", bravo->password_hash));

  // Locking one account does not affect the other.
  REQUIRE(hyperpix::reset_user_password(*db, "alpha@test.local").has_value());
  CHECK_FALSE(hyperpix::verify_password("alpha-secret", db->user_by_email("alpha@test.local")->password_hash));
  CHECK(hyperpix::verify_password("bravo-secret", db->user_by_email("bravo@test.local")->password_hash));
}

TEST_CASE("user: reset removes the password so the account can no longer log in") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "carol");
  (void)hyperpix::create_user(config, *db, "carol@test.local", dirs.media, dirs.data, false);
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
  CHECK_FALSE(hyperpix::verify_password("secret", reset->password_hash));
  CHECK_FALSE(hyperpix::reset_user_password(*db, "ghost@test.local").has_value());
}

TEST_CASE("user: no account, and no administrator, exists by default") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  CHECK(db->users().empty()); // booting hyperpix creates nothing

  // Administrators only exist when explicitly requested with --admin.
  const Dirs dirs = make_dirs(dir.path, "root");
  const auto plain = hyperpix::create_user(config, *db, "user@test.local", dirs.media, dirs.data, false);
  REQUIRE(plain.has_value());
  CHECK_FALSE(plain->is_admin());
  const auto root = hyperpix::create_user(config, *db, "root@test.local", dirs.media, dirs.data, true);
  REQUIRE(root.has_value());
  CHECK(root->is_admin());
  CHECK(root->password_pending()); // no password yet: it cannot log in
  CHECK(root->password_hash.empty());
}

TEST_CASE("user: email, media directory and data directory are mandatory and validated") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "bob");

  REQUIRE(hyperpix::create_user(config, *db, "bob@test.local", dirs.media, dirs.data, false).has_value());
  CHECK_FALSE(
      hyperpix::create_user(config, *db, "bob@test.local", dirs.media, dirs.data, false).has_value()); // duplicate
  CHECK_FALSE(hyperpix::create_user(config, *db, "not-an-email", dirs.media, dirs.data, false).has_value()); // bad email
  CHECK_FALSE(hyperpix::create_user(config, *db, "a@b", dirs.media, dirs.data, false).has_value()); // no dotted domain
  CHECK_FALSE(hyperpix::create_user(config, *db, "x@test.local", "", dirs.data, false).has_value()); // mediadir required
  CHECK_FALSE(hyperpix::create_user(config, *db, "x@test.local", dirs.media, "", false).has_value()); // datadir required
  CHECK_FALSE(hyperpix::create_user(config, *db, "y@test.local", "/no/such/dir", dirs.data, false).has_value());
  CHECK_FALSE(hyperpix::create_user(config, *db, "y@test.local", dirs.media, "/no/such/dir", false).has_value());
  CHECK_FALSE(hyperpix::delete_user(config, *db, "ghost@test.local").has_value());
}

TEST_CASE("user: the directories are inspected with dojio (existence, rights, distinctness)") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const Dirs dirs = make_dirs(dir.path, "ok");

  // A regular file is not a directory.
  const std::string file = dir.path + "/a-file";
  REQUIRE(hyperpix::write_file(file, "not a directory\n").has_value());
  CHECK_FALSE(hyperpix::create_user(config, *db, "a@test.local", file, dirs.data, false).has_value());
  CHECK_FALSE(hyperpix::create_user(config, *db, "a@test.local", dirs.media, file, false).has_value());

  // The two directories must be different and must not be nested.
  CHECK_FALSE(hyperpix::create_user(config, *db, "same@test.local", dirs.media, dirs.media, false).has_value());
  const std::string nested = dirs.media + "/inner";
  std::filesystem::create_directories(nested);
  CHECK_FALSE(hyperpix::create_user(config, *db, "nested@test.local", dirs.media, nested, false).has_value());
  CHECK_FALSE(hyperpix::create_user(config, *db, "nested@test.local", nested, dirs.media, false).has_value());

  // A directory without write (and search) rights cannot be used.
  if (::geteuid() != 0) { // root bypasses the mode bits
    const std::string locked = dir.path + "/locked";
    std::filesystem::create_directories(locked);
    std::filesystem::permissions(locked, std::filesystem::perms::owner_read);
    CHECK_FALSE(hyperpix::create_user(config, *db, "b@test.local", locked, dirs.data, false).has_value());
    CHECK_FALSE(hyperpix::create_user(config, *db, "b@test.local", dirs.media, locked, false).has_value());
  }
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
