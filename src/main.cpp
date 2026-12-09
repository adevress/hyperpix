#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <memory>
#include <sys/resource.h>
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
/// rescan_timer. Runtime::disarm() stops the wakeup read before this goes away.
struct ServerContext {
  const hyperpix::Config& config;
  hyperpix::Database& db;
  hyperpix::Runtime& runtime;
  dojio::RingEngine& engine;
  std::vector<kiwaii::http::HttpServer*> servers;
  dojio::OperationId rescan_timer{dojio::k_invalid_operation_id};
  bool stopping = false;

  /// Polls the stop flag every 200 ms and stops the server on a signal.
  void watch() {
    if (g_stop.load() || stopping) {
      for (kiwaii::http::HttpServer* server : servers) {
        if (server != nullptr) {
          server->stop();
        }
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

  /// Re-scans every account's media directory asynchronously on the event
  /// loop: one account at a time, the next one started when the previous scan
  /// completes, then the periodic timer is re-armed. No scan ever blocks the
  /// loop, so requests keep being served while a collection is indexed.
  void scan_accounts() { scan_accounts_from(db.users(), 0, hyperpix::ScanReport{}, 0); }

  void scan_accounts_from(std::vector<hyperpix::User> users, std::size_t index, hyperpix::ScanReport totals,
                          std::uint64_t accounts) {
    if (g_stop.load() || stopping) {
      finish_rescan(totals, accounts);
      return;
    }
    while (index < users.size() && users[index].media_dir.empty()) {
      index += 1;
    }
    if (index >= users.size()) {
      finish_rescan(totals, accounts);
      return;
    }
    const hyperpix::User user = users[index];
    const std::string media_dir = user.media_dir;
    hyperpix::ScanDoneFn on_done{
        [this, users = std::move(users), index, totals, accounts,
         media_dir](hyperpix::Result<hyperpix::ScanReport> report) mutable {
          hyperpix::ScanReport next = totals;
          if (report.has_value()) {
            next.added += report->added;
            next.updated += report->updated;
          } else {
            fmt::print(stderr, "hyperpix: rescan of {} failed: {}\n", media_dir, report.error());
          }
          scan_accounts_from(std::move(users), index + 1, next, accounts + 1);
        }};
    hyperpix::scan_library(engine, config, db, user, nullptr, std::move(on_done));
  }

  void finish_rescan(const hyperpix::ScanReport& totals, std::uint64_t accounts) {
    if (totals.added + totals.updated > 0) {
      fmt::print(stderr, "hyperpix: rescan indexed {} new and {} changed file(s) across {} account(s)\n",
                 totals.added, totals.updated, accounts);
    }
    // Re-arm the timer on the event-loop thread, now that the scan is over.
    runtime.post([this, interval = config.rescan_interval_seconds]() { arm_rescan(interval); });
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

/// Runs the single-threaded server: one dojio engine, one event loop, one
/// `hyperpix::Runtime`, and one HTTP listener per `--listen` endpoint (all on
/// the same engine), until a signal stops them.
std::int32_t run_server(const hyperpix::Config& config, hyperpix::Database& db,
                        const std::vector<dojio::Ipv4Endpoint>& endpoints) {
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 4096});
  if (!engine.has_value()) {
    fmt::print(stderr, "hyperpix: io_uring unavailable: {}\n", engine.error().message);
    return 1;
  }
  hyperpix::Runtime runtime{**engine};
  if (!runtime.start()) {
    return 1;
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

  std::vector<std::unique_ptr<kiwaii::http::HttpServer>> servers;
  servers.reserve(endpoints.size());
  for (const dojio::Ipv4Endpoint& endpoint : endpoints) {
    auto server = std::make_unique<kiwaii::http::HttpServer>(
        **engine, endpoint,
        [&app](const kiwaii::http::Request& request, kiwaii::http::RequestResponder respond) {
          app.handle(request, std::move(respond));
        },
        options);
    if (!server->start()) {
      fmt::print(stderr, "hyperpix: failed to listen on {}:{}\n", kiwaii::http::ipv4_to_string(endpoint.address),
                 endpoint.port);
      return 1;
    }
    fmt::print(stderr, "hyperpix listening on http://{}:{}\n", kiwaii::http::ipv4_to_string(endpoint.address),
               server->port());
    context.servers.push_back(server.get());
    servers.push_back(std::move(server));
  }

  runtime.arm();
  context.watch();
  // Queue the first rescan instead of running it inline: the loop starts
  // serving before the (potentially long) directory walk.
  runtime.post([&context]() { context.scan_accounts(); });

  (**engine).process(dojio::RingEngine::ProcessMode::Forever);
  // Cancel hyperpix's own long-lived operations before the HttpServer
  // destructor runs: kiwaii's shutdown drains every pending operation
  // (`process(Batch)`), so the wakeup read (which never completes on its own)
  // and a pending rescan timer (up to the full interval) would otherwise make
  // shutdown block.
  context.stopping = true;
  runtime.disarm();
  if (context.rescan_timer.value != 0) {
    (**engine).cancel(context.rescan_timer);
    context.rescan_timer = dojio::k_invalid_operation_id;
  }
  return 0;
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
    fmt::print("no password is set yet: the account cannot log in until one is defined with "
               "'hyperpix user passwd --email {}'\n",
               user->email);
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
    const auto report =
        hyperpix::scan_library_wait(config, db, *user, progress.active() ? &on_progress : nullptr);
    progress.finish();
    if (!report.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", report.error());
      return 1;
    }
    fmt::print("scanned {}: {} added, {} updated, {} unchanged\n", user->email, report->added,
               report->updated, report->skipped);
    return 0;
  }
  case hyperpix::Command::UserPasswd: {
    std::string password = cli.password;
    if (password.empty()) {
      const auto prompted = hyperpix::prompt_password("New password: ");
      if (!prompted.has_value()) {
        fmt::print(stderr, "hyperpix: {}\n", prompted.error());
        return 1;
      }
      password = *prompted;
    }
    const auto user = hyperpix::set_user_password(db, cli.email, password);
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", user.error());
      return 1;
    }
    fmt::print("password set for {}; the account can now log in\n", user->email);
    return 0;
  }
  case hyperpix::Command::UserReset: {
    const auto user = hyperpix::reset_user_password(db, cli.email);
    if (!user.has_value()) {
      fmt::print(stderr, "hyperpix: {}\n", user.error());
      return 1;
    }
    fmt::print("password cleared for {}: it cannot log in until a new one is set with 'hyperpix user passwd'\n",
               user->email);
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
                 stats.assets, user.password_pending() ? "no password" : "active");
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

  // Media directories are not scanned here: the server queues an immediate
  // rescan once it is listening (see run_server), so a large collection never
  // delays startup.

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
