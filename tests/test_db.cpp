#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <set>

#include "test_fixtures.hpp"

using hyperpix::Asset;
using hyperpix::AssetKind;
using hyperpix::AssetView;
using hyperpix::Database;
using hyperpix::User;

TEST_CASE("db: users, email index and sessions") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);

  const auto user = hyperpix::test::make_user(*db, "Alice@Example.com");
  const auto by_email = db->user_by_email("alice@example.com");
  REQUIRE(by_email.has_value());
  CHECK(by_email->id == user.id);
  CHECK(db->user(user.id).has_value());

  const auto token = hyperpix::test::make_session(*db, user.id, 60);
  const auto session = db->session(token);
  REQUIRE(session.has_value());
  CHECK(session->user_id == user.id);
  db->delete_session(token);
  CHECK_FALSE(db->session(token).has_value());
}

TEST_CASE("db: asset state transitions and index views") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "owner@example.com");
  auto asset = hyperpix::test::make_asset(config, *db, user.id);

  const auto contains = [&](AssetView view) {
    const auto list = db->assets(user.id, view, "", 100);
    return std::any_of(list.begin(), list.end(), [&](const Asset& a) { return a.id == asset.id; });
  };

  CHECK(contains(AssetView::Active));
  CHECK_FALSE(contains(AssetView::Favorites));

  Asset favorite = asset;
  favorite.set_flag(hyperpix::k_asset_favorite, true);
  REQUIRE(db->put_asset(favorite, asset).has_value());
  CHECK(contains(AssetView::Active)); // favorites stay in the timeline
  CHECK(contains(AssetView::Favorites));

  Asset archived = favorite;
  archived.set_flag(hyperpix::k_asset_archived, true);
  REQUIRE(db->put_asset(archived, favorite).has_value());
  CHECK_FALSE(contains(AssetView::Active));
  CHECK_FALSE(contains(AssetView::Favorites));
  CHECK(contains(AssetView::Archived));

  Asset restored = archived;
  restored.set_flag(hyperpix::k_asset_archived, false);
  REQUIRE(db->put_asset(restored, archived).has_value());
  CHECK(contains(AssetView::Active));
  CHECK(contains(AssetView::Favorites));

  Asset trashed = restored;
  trashed.set_flag(hyperpix::k_asset_trashed, true);
  REQUIRE(db->put_asset(trashed, restored).has_value());
  CHECK_FALSE(contains(AssetView::Active));
  CHECK(contains(AssetView::Trashed));

  Asset untrashed = trashed;
  untrashed.set_flag(hyperpix::k_asset_trashed, false);
  REQUIRE(db->put_asset(untrashed, trashed).has_value());
  CHECK(contains(AssetView::Active));
}

TEST_CASE("db: timeline ordering and cursor pagination") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "owner@example.com");
  constexpr std::int64_t base = 1'700'000'000'000;
  for (std::int32_t i = 0; i < 30; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "p" + std::to_string(i) + ".jpg", base - i * 1000);
  }

  std::set<std::string> seen;
  std::int64_t previous_taken = base + 1;
  std::string cursor;
  std::uint64_t pages = 0;
  for (;;) {
    const auto page = db->assets(user.id, AssetView::Active, cursor, 7);
    if (page.empty()) {
      break;
    }
    pages += 1;
    for (const auto& asset : page) {
      CHECK(seen.insert(asset.id).second);      // no duplicates across pages
      CHECK(asset.taken_at < previous_taken);   // strict descending ordering
      previous_taken = asset.taken_at;
    }
    cursor = page.back().id;
    if (page.size() < 7) {
      break;
    }
  }
  CHECK(seen.size() == 30);
  CHECK(pages == 5); // 7 * 4 + 2
}

TEST_CASE("db: day_asset_count counts a single UTC day within a view") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "days@example.com");
  constexpr std::int64_t k_day_ms = 86'400'000;
  constexpr std::int64_t base = 1'700'000'000'000; // 2023-11-14 22:13:20 UTC
  for (std::int32_t i = 0; i < 3; i += 1) {
    hyperpix::test::make_asset(config, *db, user.id, "a" + std::to_string(i) + ".jpg", base - i * 1000);
  }
  auto favorite = hyperpix::test::make_asset(config, *db, user.id, "b0.jpg", base - k_day_ms);
  favorite.flags |= static_cast<std::uint8_t>(1U << hyperpix::k_asset_favorite);
  REQUIRE(db->update_asset(favorite).has_value());
  hyperpix::test::make_asset(config, *db, user.id, "b1.jpg", base - k_day_ms - 1000);

  CHECK(db->day_asset_count(user.id, hyperpix::AssetView::Active, base) == 3);
  CHECK(db->day_asset_count(user.id, hyperpix::AssetView::Active, base - k_day_ms) == 2);
  // Favorites are a separate view: only the favorite is counted.
  CHECK(db->day_asset_count(user.id, hyperpix::AssetView::Favorites, base) == 0);
  CHECK(db->day_asset_count(user.id, hyperpix::AssetView::Favorites, base - k_day_ms) == 1);
}

TEST_CASE("db: counters never underflow when trashing then deleting") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "owner@example.com");
  auto asset = hyperpix::test::make_asset(config, *db, user.id, "a.jpg", 1'700'000'000'000, AssetKind::Image, true);

  CHECK(db->stats(user.id).assets == 1);
  CHECK(db->stats(user.id).images == 1);
  CHECK(db->stats(user.id).trashed == 0);

  Asset trashed = asset;
  trashed.set_flag(hyperpix::k_asset_trashed, true);
  REQUIRE(db->put_asset(trashed, asset).has_value());
  CHECK(db->stats(user.id).trashed == 1);
  CHECK(db->stats(user.id).assets == 1);

  REQUIRE(db->remove_asset(trashed).has_value());
  CHECK(db->stats(user.id).trashed == 0); // would be UINT64_MAX before the fix
  CHECK(db->stats(user.id).assets == 0);
  CHECK(db->stats(user.id).images == 0);
  CHECK(db->stats(user.id).bytes == 0);
}

TEST_CASE("db: album membership and cascading deletes") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "owner@example.com");

  const auto first = hyperpix::test::make_asset(config, *db, user.id, "1.jpg", 1'700'000'000'000);
  const auto second = hyperpix::test::make_asset(config, *db, user.id, "2.jpg", 1'700'000'001'000);

  hyperpix::Album album;
  album.id = hyperpix::random_uuid();
  album.owner_id = user.id;
  album.name = "Trip";
  album.created_at = hyperpix::now_ms();
  album.updated_at = album.created_at;
  REQUIRE(db->put_album(album).has_value());

  REQUIRE(db->add_to_album(album.id, first.id).has_value());
  REQUIRE(db->add_to_album(album.id, second.id).has_value());
  CHECK(db->album_assets(album.id).size() == 2);
  CHECK(db->album_contains(album.id, first.id));
  const auto cover = db->album_cover(album);
  REQUIRE(cover.has_value());

  REQUIRE(db->remove_from_album(album.id, first.id).has_value());
  CHECK(db->album_assets(album.id).size() == 1);
  CHECK_FALSE(db->album_contains(album.id, first.id));

  REQUIRE(db->remove_asset(second).has_value());
  CHECK(db->album_assets(album.id).empty());

  REQUIRE(db->delete_album(album.id).has_value());
  CHECK_FALSE(db->album(album.id).has_value());
  CHECK(db->albums(user.id).empty());
}

TEST_CASE("db: shared links and duplicate detection") {
  hyperpix::test::TempDir dir;
  const auto config = hyperpix::test::config_for(dir);
  auto db = hyperpix::test::open_db(config);
  const auto user = hyperpix::test::make_user(*db, "owner@example.com");

  hyperpix::SharedLink share;
  share.id = hyperpix::random_uuid();
  share.key = hyperpix::random_hex(8);
  share.owner_id = user.id;
  share.target_id = hyperpix::random_uuid();
  share.type = hyperpix::ShareType::Album;
  share.created_at = hyperpix::now_ms();
  REQUIRE(db->put_share(share).has_value());
  CHECK(db->share_by_key(share.key).has_value());
  CHECK(db->shares(user.id).size() == 1);
  db->delete_share(share.id);
  CHECK_FALSE(db->share_by_key(share.key).has_value());

  // Hash-free duplicate detection: same size, resolution, capture time and
  // optional camera id means the same picture, whatever the file name.
  hyperpix::Asset first = hyperpix::test::make_asset(config, *db, user.id, "x.jpg", 1'700'000'000'000);
  first.source_created_ms = 1'699'000'000'000;
  REQUIRE(db->put_asset(first, first).has_value());
  hyperpix::Asset second = hyperpix::test::make_asset(config, *db, user.id, "y.jpg", 1'700'000'001'000);
  second.source_created_ms = 1'699'000'000'000;
  REQUIRE(db->put_asset(second).has_value());
  CHECK(db->duplicate_assets(user.id).size() == 1);
}
