#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <sys/resource.h>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include <dojio/dojio.hpp>
#include <kiwaii/http/server.hpp>
#include <kiwaii/http/url.hpp>

#include "app.hpp"
#include "cli.hpp"
#include "config.hpp"
#include "db.hpp"
#include "file_io.hpp"
#include "library.hpp"
#include "progress.hpp"
#include "runtime.hpp"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop.store(true); } // C API boundary: signal handler signature

/// Parses a `HOST:PORT` (or `:PORT` / `PORT`) listen value.
hyperpix::Result<dojio::Ipv4Endpoint> parse_listen(std::string_view value) {
  std::string host = "0.0.0.0";
  std::string port_text{value};
  const auto colon = value.rfind(':');
  if (colon != std::string_view::npos) {
    host = std::string{value.substr(0, colon)};
    if (host.empty()) {
      host = "0.0.0.0";
    }
    port_text = std::string{value.substr(colon + 1)};
  }
  char* end = nullptr;
  const unsigned long port = std::strtoul(port_text.c_str(), &end, 10); // C API boundary
  if (end == port_text.c_str() || *end != '\0' || port == 0 || port > 65535) {
    return tl::unexpected(fmt::format("invalid listen address '{}'", value));
  }
  auto endpoint = dojio::Ipv4Endpoint::parse(host, static_cast<std::uint16_t>(port));
  if (!endpoint.has_value()) {
    return tl::unexpected(fmt::format("invalid listen address '{}'", value));
  }
  return *endpoint;
}

/// Long-lived state shared by the watchdog timer and the periodic rescan. It is
/// declared before the HttpServer so it outlives the server's shutdown drain:
/// a cancelled rescan timer's callback still runs during that drain and writes
/// rescan_timer. Runtime::disarm() joins the worker pool before this goes away.
struct ServerContext {
  const hyperpix::Config& config;
  hyperpix::Database& db;
  hyperpix::Runtime& runtime;
  dojio::RingEngine& engine;
  kiwaii::http::HttpServer* server = nullptr;
  dojio::OperationId rescan_timer{dojio::k_invalid_operation_id};
  bool stopping = false;

  /// Accounts of the periodic rescan currently in flight, the index of the one
  /// being scanned, and the accumulated report. They live here (on the event
  /// loop) so the scan continuations can walk the list without blocking.
  std::vector<hyperpix::User> rescan_users;
  std::size_t rescan_index = 0;
  hyperpix::ScanReport rescan_totals;

  /// Polls the stop flag every 200 ms and stops the server on a signal.
  void watch() {
    if (g_stop.load() || stopping) {
      if (server != nullptr) {
        server->stop();
      }
      return;
    }
    engine.submit(dojio::Timer{std::chrono::milliseconds{200}},
                  [this](dojio::RingEngine&, dojio::Result<dojio::TimeoutResult>) { watch(); });
  }

  /// Re-arms the rescan timer once a scan has completed (or failed), so two
  /// scans never overlap and the effective period is max(interval, scan time).
  void arm_rescan(std::int64_t delay_seconds) {
    if (g_stop.load() || stopping || config.rescan_interval_seconds <= 0) {
      return;
    }
    rescan_timer = engine.submit(dojio::Timer{std::chrono::seconds{delay_seconds}},
                                 [this](dojio::RingEngine&, dojio::Result<dojio::TimeoutResult>) {
                                   rescan_timer = dojio::k_invalid_operation_id;
                                   if (g_stop.load() || stopping) {
                                     return;
                                   }
                                   scan_accounts();
                                 });
  }

  /// Re-scans every account's media directory. The scan itself is asynchronous
  /// (dojio continuations on this engine, CPU work on the scan's own threads),
  /// so the event loop is never blocked; accounts are scanned one after the
  /// other so two scans never overlap.
  void scan_accounts() {
    rescan_users.clear();
    for (const auto& user : db.users()) {
      if (!user.media_dir.empty()) {
        rescan_users.push_back(user);
      }
    }
    rescan_index = 0;
    rescan_totals = {};
    scan_next_account();
  }

  void scan_next_account() {
    if (g_stop.load() || stopping) {
      return;
    }
    if (rescan_index >= rescan_users.size()) {
      if (rescan_totals.added + rescan_totals.updated > 0) {
        fmt::print(stderr, "hyperpix: rescan indexed {} new and {} changed file(s) across {} account(s)\n",
                   rescan_totals.added, rescan_totals.updated, rescan_users.size());
      }
      arm_rescan(config.rescan_interval_seconds);
      return;
    }
    const std::size_t index = rescan_index;
    rescan_index += 1;
    hyperpix::scan_library_async(
        engine, config, db, rescan_users[index], nullptr,
        hyperpix::ScanDoneFn{[this, index](hyperpix::Result<hyperpix::ScanReport> report) {
          if (report.has_value()) {
            rescan_totals.added += report->added;
            rescan_totals.updated += report->updated;
          } else {
            fmt::print(stderr, "hyperpix: rescan of {} failed: {}\n", rescan_users[index].media_dir,
                       report.error());
          }
          scan_next_account();
        }});
  }
};

/// Size of every registered connection buffer; also the stride kiwaii uses to
/// compute the io_uring memory pool (`max_connections * read_buffer_size`).
constexpr std::uint32_t k_read_buffer_size = 16 * 1024;
constexpr std::uint32_t k_default_max_connections = 1024;

/// kiwaii registers one `read_buffer_size`-sized buffer per concurrent
/// connection with io_uring (IORING_REGISTER_BUFFERS). That memory counts
/// against RLIMIT_MEMLOCK, whose common default (8 MiB in containers and CI) is
/// smaller than the 16 MiB of the default 1024-connection pool, so
/// HttpServer::start() would fail there. Lower the pool to what the limit
/// actually allows, keeping the default maximum when nothing constrains it.
std::uint32_t effective_max_connections() {
  rlimit limit{};
  if (::getrlimit(RLIMIT_MEMLOCK, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) {
    return k_default_max_connections;
  }
  // Headroom for the ring itself and any other locked pages of the process.
  constexpr std::uint64_t k_reserve = 2ULL * 1024 * 1024;
  const std::uint64_t bytes = static_cast<std::uint64_t>(limit.rlim_cur);
  if (bytes <= k_reserve) {
    return 1;
  }
  const auto fits = static_cast<std::uint32_t>((bytes - k_reserve) / k_read_buffer_size);
  return std::min(k_default_max_connections, std::max<std::uint32_t>(fits, 1));
}

/// Runs one engine + server per listen endpoint (each engine has its own
/// worker pool but shares the RocksDB store), until a signal stops them.
std::int32_t run_server(const hyperpix::Config& config, hyperpix::Database& db,
                        const std::vector<dojio::Ipv4Endpoint>& endpoints) {
  std::atomic<bool> failed{false};
  std::vector<std::thread> threads;
  threads.reserve(endpoints.size());
  for (std::uint64_t index = 0; index < endpoints.size(); index += 1) {
    // The periodic rescan is armed by a single listener only, so several
    // --listen addresses never run overlapping scans of the same collection.
    const bool primary = index == 0;
    const dojio::Ipv4Endpoint endpoint = endpoints[static_cast<std::size_t>(index)];
    threads.emplace_back([&config, &db, &failed, endpoint, primary]() {
      auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 4096});
      if (!engine.has_value()) {
        fmt::print(stderr, "hyperpix: io_uring unavailable: {}\n", engine.error().message);
        failed.store(true);
        return;
      }
      hyperpix::Runtime runtime{**engine, config.worker_threads};
      if (!runtime.start()) {
        failed.store(true);
        return;
      }
      hyperpix::App app{config, db, runtime};
      ServerContext context{config, db, runtime, **engine};

      kiwaii::http::ServerOptions options;
      options.server_name = "hyperpix/0.1";
      options.max_body_size = config.max_upload_bytes + 1024 * 1024;
      options.max_header_size = 64 * 1024;
      options.read_buffer_size = k_read_buffer_size;
      options.max_connections = effective_max_connections();
      options.compression = true;
      options.compression_min_size = 2048;
      options.keep_alive_timeout = std::chrono::milliseconds{75000};

      kiwaii::http::HttpServer server{
          **engine, endpoint,
          [&app](const kiwaii::http::Request& request, kiwaii::http::RequestResponder respond) {
            app.handle(request, std::move(respond));
          },
          options};
      if (!server.start()) {
        fmt::print(stderr, "hyperpix: failed to listen on {}:{}\n", kiwaii::http::ipv4_to_string(endpoint.address),
                   endpoint.port);
        failed.store(true);
        return;
      }
      context.server = &server;
      runtime.arm();
      context.watch();
      if (primary) {
        context.scan_accounts();
      }

      fmt::print(stderr, "hyperpix listening on http://{}:{}\n", kiwaii::http::ipv4_to_string(endpoint.address),
                 server.port());
      (**engine).process(dojio::RingEngine::ProcessMode::Forever);
      // Cancel hyperpix's own long-lived operations before the HttpServer
      // destructor runs: kiwaii's shutdown drains every pending operation
      // (`process(Batch)`), so the wakeup read (which never completes on its
      // own) and a pending rescan timer (up to the full interval) would
      // otherwise make shutdown block. disarm() also joins the worker pool.
      context.stopping = true;
      runtime.disarm();
      if (context.rescan_timer.value != 0) {
        (**engine).cancel(context.rescan_timer);
        context.rescan_timer = dojio::k_invalid_operation_id;
      }
    });
  }
  for (auto& thread : threads) {
    if (thread.joinable()) {
      thread.join();
    }
  }
  return failed.load() ? 1 : 0;
}

std::int32_t run_user_command(const hyperpix::Config& config, hyperpix::Database& db,
                              const hyperpix::CliOptions& cli) {
  switch (cli.command) {
  case hyperpix::Command::UserCreate: {
    hyperpix::ProgressBar progress{"scanning"};
    hyperpix::ScanProgressFn on_progress{[&progress](const hyperpix::ScanProgress& event) {
      if (event.total == 0) {
        progress.begin(0, event.current);
      } else {
        progress.update(event.scanned, event.total, event.indexed, event.current);
      }
    }};
    const auto user = hyperpix::create_user(config, db, cli.email, cli.media_dir, cli.data_dir, cli.admin,
                                            progress.active() ? &on_progress : nullptr);
    progress.finish();
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", user.error());
      return 1;
    }
    const auto stats = db.stats(user->id);
    fmt::print("created {} {} with {} imported asset(s)\n", user->is_admin() ? "administrator" : "user",
               user->email, stats.assets);
    fmt::print("the user will choose a password on first login at /auth/login\n");
    return 0;
  }
  case hyperpix::Command::UserModify: {
    hyperpix::ProgressBar progress{"scanning"};
    hyperpix::ScanProgressFn on_progress{[&progress](const hyperpix::ScanProgress& event) {
      if (event.total == 0) {
        progress.begin(0, event.current);
      } else {
        progress.update(event.scanned, event.total, event.indexed, event.current);
      }
    }};
    const auto user = hyperpix::modify_user(config, db, cli.email, cli.media_dir, cli.data_dir,
                                            progress.active() ? &on_progress : nullptr);
    progress.finish();
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", user.error());
      return 1;
    }
    const auto stats = db.stats(user->id);
    fmt::print("updated user {} (media: {}, data: {}, {} asset(s))\n", user->email,
               user->media_dir.empty() ? "managed" : user->media_dir,
               user->data_dir.empty() ? "managed" : user->data_dir, stats.assets);
    return 0;
  }
  case hyperpix::Command::UserScan: {
    const auto user = db.user_by_email(cli.email);
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: user {} not found\n", cli.email);
      return 1;
    }
    if (user->media_dir.empty()) {
      fmt::print(stderr, "hyperpix: user {} has no media directory to scan\n", user->email);
      return 1;
    }
    hyperpix::ProgressBar progress{"scanning"};
    hyperpix::ScanProgressFn on_progress{[&progress](const hyperpix::ScanProgress& event) {
      if (event.total == 0) {
        progress.begin(0, event.current);
      } else {
        progress.update(event.scanned, event.total, event.indexed, event.current);
      }
    }};
    auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 4096});
    if (!engine.has_value()) {
      fmt::print(stderr, "hyperpix: io_uring unavailable: {}\n", engine.error().message);
      return 1;
    }
    dojio::RingEngine* engine_ptr = engine->get();
    hyperpix::Result<hyperpix::ScanReport> report =
        tl::unexpected(std::string{"scan did not complete"});
    bool completed = false;
    hyperpix::scan_library_async(
        *engine_ptr, config, db, *user, progress.active() ? &on_progress : nullptr,
        hyperpix::ScanDoneFn{[&report, &completed, engine_ptr](
                                 hyperpix::Result<hyperpix::ScanReport> outcome) {
          report = std::move(outcome);
          completed = true;
          engine_ptr->request_stop();
        }});
    (*engine)->process(dojio::RingEngine::ProcessMode::Forever);
    progress.finish();
    if (!completed) {
      fmt::print(stderr, "hyperpix: scan did not complete\n");
      return 1;
    }
    if (!report.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", report.error());
      return 1;
    }
    fmt::print("scanned {}: {} added, {} updated, {} unchanged\n", user->email, report->added,
               report->updated, report->skipped);
    return 0;
  }
  case hyperpix::Command::UserReset: {
    const auto user = hyperpix::reset_user_password(db, cli.email);
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", user.error());
      return 1;
    }
    fmt::print("password cleared for {}: choose a new one on the next login at /auth/login\n", user->email);
    return 0;
  }
  case hyperpix::Command::UserDelete: {
    const auto removed = hyperpix::delete_user(config, db, cli.email);
    if (!removed.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", removed.error());
      return 1;
    }
    fmt::print("deleted user {} and {} asset record(s); the pictures are left on disk\n", cli.email, *removed);
    return 0;
  }
  case hyperpix::Command::UserList: {
    const auto users = db.users();
    if (users.empty()) {
      fmt::print("no users\n");
      return 0;
    }
    for (const auto& user : users) {
      const auto stats = db.stats(user.id);
      fmt::print("{:<40} {:<6} {:>6} asset(s)  {}\n", user.email, user.is_admin() ? "admin" : "user",
                 stats.assets, user.password_pending() ? "password pending" : "active");
    }
    return 0;
  }
  default:
    return 0;
  }
}

} // namespace

int main(int argc, char** argv) { // main() signature is the C runtime ABI
  const auto cli_result = hyperpix::parse_cli(static_cast<std::int32_t>(argc), argv);
  if (!cli_result.has_value()) {
    fmt::print(stderr, "hyperpix: {}\n", cli_result.error());
    return 2;
  }
  const hyperpix::CliOptions cli = *cli_result;
  if (cli.command == hyperpix::Command::Help) {
    fmt::print("{}", hyperpix::cli_usage());
    return 0;
  }

  hyperpix::Config config = hyperpix::load_config();
  config.db_path = cli.db_path; // --db is mandatory for every command
  if (cli.command != hyperpix::Command::Serve) {
    (void)hyperpix::create_directories(config.originals_dir);
    (void)hyperpix::create_directories(config.thumbs_dir);
  }

  hyperpix::Database db{config.db_path};
  if (const auto opened = db.open(); !opened.has_value()) {
    fmt::print(stderr, "hyperpix: {}\n", opened.error());
    return 1;
  }
  // Account names are email addresses; fix up any record created before this rule.
  if (const std::uint64_t normalized = hyperpix::normalize_user_names(db); normalized > 0) {
    fmt::print(stderr, "hyperpix: normalized {} user name(s) to their email address\n", normalized);
  }

  if (cli.command != hyperpix::Command::Serve) {
    return static_cast<int>(run_user_command(config, db, cli));
  }

  hyperpix::print_config(config);
  hyperpix::App seed_app{config, db};
  seed_app.seed_demo();

  // Media directories are not scanned here: the server triggers an immediate
  // rescan on its worker pool once it is listening (see run_server), so a large
  // collection never delays startup.

  std::vector<dojio::Ipv4Endpoint> endpoints;
  if (cli.listens.empty()) {
    auto endpoint = dojio::Ipv4Endpoint::parse(config.host, config.port);
    if (!endpoint.has_value()) {
      fmt::print(stderr, "hyperpix: invalid listen address {}:{}\n", config.host, config.port);
      return 1;
    }
    endpoints.push_back(*endpoint);
  } else {
    for (const auto& listen : cli.listens) {
      const auto endpoint = parse_listen(listen);
      if (!endpoint.has_value()) {
        fmt::print(stderr, "hyperpix: {}\n", endpoint.error());
        return 1;
      }
      endpoints.push_back(*endpoint);
    }
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  const auto users = db.users();
  const bool has_admin =
      std::any_of(users.begin(), users.end(), [](const hyperpix::User& user) { return user.is_admin(); });
  if (!has_admin) {
    fmt::print(stderr, "hyperpix: no administrator account yet; create one with "
                       "'hyperpix user add --db DB --email YOU@EXAMPLE --datadir DIR --admin'\n");
  }
  return static_cast<int>(run_server(config, db, endpoints));
}
