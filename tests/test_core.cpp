#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <string_view>
#include <unistd.h>

#include "cli.hpp"
#include "crypto.hpp"
#include "models.hpp"
#include "progress.hpp"
#include "util.hpp"

using hyperpix::Asset;
using hyperpix::AssetKind;
using hyperpix::decode_asset;
using hyperpix::encode_asset;
using hyperpix::file_extension;
using hyperpix::hash_password;
using hyperpix::html_escape;
using hyperpix::k_asset_favorite;
using hyperpix::mime_type_for;
using hyperpix::parse_cookies;
using hyperpix::parse_form;
using hyperpix::random_uuid;

using hyperpix::verify_password;

namespace {

hyperpix::Result<hyperpix::CliOptions> run_cli(std::vector<std::string> args) {
  std::vector<char*> argv;
  argv.reserve(args.size());
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  return hyperpix::parse_cli(static_cast<std::int32_t>(argv.size()), argv.data());
}

/// Feeds `input` to stdin through a pipe for the lifetime of the object, then
/// restores the original descriptor. A non-terminal stdin makes prompt_password
/// take its scriptable single-line path.
struct StdinPipe {
  int saved = -1;

  explicit StdinPipe(std::string_view input) {
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) {
      return;
    }
    saved = ::dup(STDIN_FILENO);
    (void)::dup2(fds[0], STDIN_FILENO);
    ::close(fds[0]);
    // The input is tiny; a short or failed write just makes the reader see EOF
    // once the write end is closed below.
    if (!input.empty() && ::write(fds[1], input.data(), input.size()) < 0) {
      // Nothing to do: the reader still reaches EOF.
    }
    ::close(fds[1]);
  }
  ~StdinPipe() {
    if (saved >= 0) {
      (void)::dup2(saved, STDIN_FILENO);
      ::close(saved);
    }
  }
  StdinPipe(const StdinPipe&) = delete;
  StdinPipe& operator=(const StdinPipe&) = delete;
};

} // namespace

TEST_CASE("cli: serve accepts repeated --listen and a mandatory --db") {
  const auto cli = run_cli({"hyperpix", "serve", "--listen", "0.0.0.0:80", "--listen", "127.0.0.1:8080", "--db",
                            "/var/lib/hyperpix"});
  REQUIRE(cli.has_value());
  CHECK(cli->command == hyperpix::Command::Serve);
  REQUIRE(cli->listens.size() == 2);
  CHECK(cli->listens[0] == "0.0.0.0:80");
  CHECK(cli->listens[1] == "127.0.0.1:8080");
  CHECK(cli->db_path == "/var/lib/hyperpix");
  // --db is mandatory for every command.
  CHECK_FALSE(run_cli({"hyperpix", "serve"}).has_value());
  CHECK_FALSE(run_cli({"hyperpix", "user", "list"}).has_value());
}

TEST_CASE("cli: user add/delete/list and validation") {
  const auto create = run_cli({"hyperpix", "user", "add", "--db", "/db", "--email", "a@b.c", "--mediadir",
                               "/pics", "--datadir", "/var"});
  REQUIRE(create.has_value());
  CHECK(create->command == hyperpix::Command::UserCreate);
  CHECK(create->email == "a@b.c");
  CHECK(create->media_dir == "/pics");
  CHECK(create->data_dir == "/var");
  CHECK_FALSE(create->admin); // accounts are plain users unless --admin is given
  CHECK(run_cli({"hyperpix", "user", "add", "--db", "/db", "--email", "a@b.c", "--mediadir", "/pics",
                 "--datadir", "/var", "--admin"})
            ->admin);
  // `create` stays accepted as an alias of `add`.
  CHECK(run_cli({"hyperpix", "user", "create", "--db", "/db", "--email", "a@b.c", "--mediadir", "/pics",
                 "--datadir", "/var"})
            ->command == hyperpix::Command::UserCreate);

  CHECK_FALSE(run_cli({"hyperpix", "user", "add", "--db", "/db"}).has_value()); // email+dirs required
  CHECK_FALSE(run_cli({"hyperpix", "user", "add", "--db", "/db", "--email", "a@b.c", "--datadir", "/var"})
                  .has_value()); // needs --mediadir
  CHECK_FALSE(run_cli({"hyperpix", "user", "add", "--db", "/db", "--email", "a@b.c", "--mediadir", "/pics"})
                  .has_value()); // needs --datadir
  CHECK_FALSE(run_cli({"hyperpix", "user", "add", "--email", "a@b.c"}).has_value()); // --db required
  CHECK_FALSE(run_cli({"hyperpix", "user", "delete", "--db", "/db"}).has_value());   // email required
  CHECK_FALSE(run_cli({"hyperpix", "bogus", "--db", "/db"}).has_value());             // unknown command
  CHECK(run_cli({"hyperpix", "user", "list", "--db", "/db"})->command == hyperpix::Command::UserList);
  const auto modify = run_cli({"hyperpix", "user", "modify", "--db", "/db", "--email", "a@b.c", "--mediadir",
                               "/new", "--datadir", "/var2"});
  REQUIRE(modify.has_value());
  CHECK(modify->command == hyperpix::Command::UserModify);
  CHECK(modify->media_dir == "/new");
  CHECK(modify->data_dir == "/var2");
  CHECK_FALSE(run_cli({"hyperpix", "user", "modify", "--db", "/db", "--email", "a@b.c"}).has_value()); // needs dirs
  CHECK_FALSE(run_cli({"hyperpix", "user", "add", "--db", "/db", "--email", "a@b.c"}).has_value());    // needs dirs
  CHECK_FALSE(run_cli({"hyperpix", "user", "modify", "--db", "/db", "--mediadir", "/new", "--datadir",
                       "/var2"})
                  .has_value()); // needs --email
  const auto passwd = run_cli({"hyperpix", "user", "passwd", "--db", "/db", "--email", "a@b.c", "--password", "secret123"});
  REQUIRE(passwd.has_value());
  CHECK(passwd->command == hyperpix::Command::UserPasswd);
  CHECK(passwd->email == "a@b.c");
  CHECK(passwd->password == "secret123");
  // The password may be omitted and prompted for instead.
  const auto spaced = run_cli({"hyperpix", "user", "passwd", "--db", "/db", "--email", "a@b.c", "--password", "with space"});
  REQUIRE(spaced.has_value());
  CHECK(spaced->password == "with space");
  const auto prompt = run_cli({"hyperpix", "user", "passwd", "--db", "/db", "--email", "a@b.c"});
  REQUIRE(prompt.has_value());
  CHECK(prompt->command == hyperpix::Command::UserPasswd);
  CHECK(prompt->password.empty());
  CHECK_FALSE(run_cli({"hyperpix", "user", "passwd", "--db", "/db"}).has_value()); // email required
  const auto reset = run_cli({"hyperpix", "user", "reset", "--db", "/db", "--email", "a@b.c"});
  REQUIRE(reset.has_value());
  CHECK(reset->command == hyperpix::Command::UserReset);
  CHECK_FALSE(run_cli({"hyperpix", "user", "reset", "--db", "/db"}).has_value());
  const auto scan = run_cli({"hyperpix", "user", "scan", "--db", "/db", "--email", "a@b.c"});
  REQUIRE(scan.has_value());
  CHECK(scan->command == hyperpix::Command::UserScan);
  CHECK(scan->email == "a@b.c");
  CHECK_FALSE(run_cli({"hyperpix", "user", "scan", "--db", "/db"}).has_value()); // email required
  CHECK(run_cli({"hyperpix", "--help"})->command == hyperpix::Command::Help);
}

TEST_CASE("cli: prompt_password reads a piped password without a terminal") {
  {
    StdinPipe pipe{"correct horse\n"};
    const auto result = hyperpix::prompt_password("Password: ");
    REQUIRE(result.has_value());
    CHECK(*result == "correct horse"); // the trailing newline is not part of it
  }
  {
    StdinPipe pipe{"abcdef\nignored remainder\n"};
    const auto result = hyperpix::prompt_password("Password: ");
    REQUIRE(result.has_value());
    CHECK(*result == "abcdef"); // only the first line is read
  }
  {
    StdinPipe pipe{""}; // immediate EOF: no password available
    const auto result = hyperpix::prompt_password("Password: ");
    CHECK_FALSE(result.has_value());
  }
}

TEST_CASE("password hashing round-trips") {
  const std::string encoded = hash_password("correct horse battery staple");
  CHECK(verify_password("correct horse battery staple", encoded));
  CHECK_FALSE(verify_password("wrong password", encoded));
  CHECK_FALSE(verify_password("", encoded));
}

TEST_CASE("malformed password hashes are rejected without throwing") {
  CHECK_FALSE(verify_password("x", ""));
  CHECK_FALSE(verify_password("x", "pbkdf2$abc$00$00"));
  CHECK_FALSE(verify_password("x", "pbkdf2$0$00$00"));
  CHECK_FALSE(verify_password("x", "pbkdf2$120000$abc$def"));
  CHECK_FALSE(verify_password("x", "scrypt$120000$00$00"));
  CHECK_FALSE(verify_password("x", "pbkdf2$120000$0$0"));
}

TEST_CASE("identifiers are stable") {
  const std::string id = random_uuid();
  CHECK(id.size() == 36);
  CHECK(id[8] == '-');
  CHECK(id[13] == '-');
}

TEST_CASE("asset records survive an encode/decode round-trip") {
  Asset asset;
  asset.id = random_uuid();
  asset.owner_id = random_uuid();
  asset.original_name = "test.jpg";
  asset.original_path = "/tmp/test.jpg";
  asset.mime_type = "image/jpeg";
  asset.file_size = 1234;
  asset.width = 640;
  asset.height = 480;
  asset.taken_at = 1'700'000'000'000;
  asset.uploaded_at = 1'700'000'100'000;
  asset.updated_at = asset.uploaded_at;
  asset.set_flag(k_asset_favorite, true);
  asset.kind = AssetKind::Image;
  asset.exif.make = "Sony";
  asset.exif.model = "ILCE-7M4";
  asset.exif.iso = 400;
  asset.tags = {"travel", "family"};
  asset.source_mtime_ns = 1'700'000'123'456'789;
  asset.source_created_ms = 1'699'999'000'000;
  asset.source_metadata_id = "camera-unique-id";

  const std::string encoded = encode_asset(asset);
  const auto decoded = decode_asset(encoded);
  REQUIRE(decoded.has_value());
  CHECK(decoded->id == asset.id);
  CHECK(decoded->owner_id == asset.owner_id);
  CHECK(decoded->file_size == asset.file_size);
  CHECK(decoded->favorite());
  CHECK(decoded->exif.model == "ILCE-7M4");
  CHECK(decoded->tags.size() == 2);
  CHECK(decoded->source_mtime_ns == asset.source_mtime_ns);
  CHECK(decoded->source_created_ms == asset.source_created_ms);
  CHECK(decoded->source_metadata_id == asset.source_metadata_id);
}

TEST_CASE("form, cookie and escaping helpers") {
  const auto form = parse_form("a=1&b=hello%20world&c=x%26y");
  CHECK(form.at("a") == "1");
  CHECK(form.at("b") == "hello world");
  CHECK(form.at("c") == "x&y");

  const auto cookies = parse_cookies("alpha=1; beta=two");
  CHECK(cookies.at("alpha") == "1");
  CHECK(cookies.at("beta") == "two");

  CHECK(html_escape("<b>\"x\"</b>") == "&lt;b&gt;&quot;x&quot;&lt;/b&gt;");
  // json_escape neutralizes an inlined </script> breakout
  const std::string escaped = hyperpix::json_escape("</script><x>");
  CHECK(escaped.find('<') == std::string::npos);
  CHECK(escaped.find(">") == std::string::npos);
  CHECK(escaped.find("\\u003c") != std::string::npos);
  CHECK(mime_type_for("photo.JPG") == "image/jpeg");
  CHECK(mime_type_for("image.jxl") == "image/jxl");
  CHECK(mime_type_for("image.heic") == "image/heic");
  CHECK(file_extension("archive.tar.gz") == "gz");
}

TEST_CASE("progress: the bar is silent unless stderr is a terminal") {
  hyperpix::ProgressBar bar{"scanning"};
  // ctest wires stderr to a pipe, so rendering must stay disabled there; when
  // the suite is run by hand on a terminal the bar is active but must not
  // throw or leak a partial line.
  CHECK(bar.active() == (::isatty(STDERR_FILENO) != 0));
  bar.begin(0, "listing");
  bar.begin(3, "a.jpg");
  bar.update(1, 3, 0, "a.jpg");
  bar.update(2, 3, 1, "b.jpg");
  bar.update(3, 3, 2, "c.jpg");
  bar.finish();
  bar.finish(); // idempotent
}
