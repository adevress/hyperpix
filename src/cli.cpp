#include "cli.hpp"

#include <cxxopts.hpp>

#include <fmt/format.h>

namespace hyperpix {

std::string cli_usage() {
  return
      "usage: hyperpix --db PATH <command> [options]\n"
      "\n"
      "global options:\n"
      "  --db PATH                 database directory (required)\n"
      "\n"
      "commands:\n"
      "  serve                     run the HTTP server\n"
      "      --listen HOST:PORT    listen address (repeatable, e.g. 0.0.0.0:80)\n"
      "  user add                  create an account\n"
      "      --email EMAIL         account email; also the user name (required)\n"
      "      --mediadir DIR        photos and media directory, indexed in place (required)\n"
      "      --datadir DIR         internal content directory, e.g. thumbnails (required)\n"
      "      --admin               grant administrator rights\n"
      "  user modify               change the media and data directories\n"
      "      --email EMAIL         account email (required)\n"
      "      --mediadir DIR        new media directory, indexed in place (required)\n"
      "      --datadir DIR         new internal content directory (required)\n"
      "  user scan --email EMAIL   re-scan the account media directory (changed\n"
      "                            files are re-indexed, unchanged ones are skipped)\n"
      "  user delete --email EMAIL delete an account (pictures are kept on disk)\n"
      "  user reset --email EMAIL  clear the password so it is chosen on next login\n"
      "  user list                 list accounts\n";
}

Result<CliOptions> parse_cli(std::int32_t argc, char** argv) {
  cxxopts::Options options("hyperpix", "Hyperpix self-hosted photo library");
  options.add_options()
      ("command", "subcommand", cxxopts::value<std::string>())
      ("action", "subcommand action", cxxopts::value<std::string>())
      ("listen", "listen address HOST:PORT (repeatable)", cxxopts::value<std::vector<std::string>>())
      ("db", "path to the database directory (required)", cxxopts::value<std::string>())
      ("email", "account email (used as the user name)", cxxopts::value<std::string>())
      ("mediadir", "account media (photos) directory", cxxopts::value<std::string>())
      ("datadir", "account internal content directory", cxxopts::value<std::string>())
      ("admin", "grant administrator rights", cxxopts::value<bool>()->default_value("false"))
      ("h,help", "show this help");
  options.parse_positional({"command", "action"});
  options.positional_help("<command> [action]");

  cxxopts::ParseResult result;
  try {
    result = options.parse(static_cast<int>(argc), argv); // C API boundary: cxxopts takes an int
  } catch (const std::exception& error) {
    return tl::unexpected(fmt::format("{}\n{}", error.what(), cli_usage()));
  }

  CliOptions cli;
  if (result.count("listen") != 0) {
    cli.listens = result["listen"].as<std::vector<std::string>>();
  }
  if (result.count("db") != 0) {
    cli.db_path = result["db"].as<std::string>();
  }
  if (result.count("email") != 0) {
    cli.email = result["email"].as<std::string>();
  }
  if (result.count("mediadir") != 0) {
    cli.media_dir = result["mediadir"].as<std::string>();
  }
  if (result.count("datadir") != 0) {
    cli.data_dir = result["datadir"].as<std::string>();
  }
  cli.admin = result.count("admin") != 0 && result["admin"].as<bool>();

  if (result.count("help") != 0) {
    cli.command = Command::Help;
    return cli;
  }
  const std::string command = result.count("command") != 0 ? result["command"].as<std::string>() : "";
  const std::string action = result.count("action") != 0 ? result["action"].as<std::string>() : "";

  if (command.empty() || command == "help") {
    cli.command = Command::Help;
    return cli;
  }
  if (command != "serve" && command != "user") {
    return tl::unexpected(fmt::format("unknown command '{}'\n{}", command, cli_usage()));
  }
  if (cli.db_path.empty()) {
    return tl::unexpected(fmt::format("{} requires --db PATH\n{}", command, cli_usage()));
  }
  if (command == "serve") {
    cli.command = Command::Serve;
    return cli;
  }
  if (action == "add" || action == "create") { // `create` kept as an alias
    cli.command = Command::UserCreate;
    if (cli.email.empty()) {
      return tl::unexpected("user add requires --email");
    }
    if (cli.media_dir.empty()) {
      return tl::unexpected("user add requires --mediadir");
    }
    if (cli.data_dir.empty()) {
      return tl::unexpected("user add requires --datadir");
    }
    return cli;
  }
  if (action == "modify") {
    cli.command = Command::UserModify;
    if (cli.email.empty()) {
      return tl::unexpected("user modify requires --email");
    }
    if (cli.media_dir.empty()) {
      return tl::unexpected("user modify requires --mediadir");
    }
    if (cli.data_dir.empty()) {
      return tl::unexpected("user modify requires --datadir");
    }
    return cli;
  }
  if (action == "delete") {
    cli.command = Command::UserDelete;
    if (cli.email.empty()) {
      return tl::unexpected("user delete requires --email");
    }
    return cli;
  }
  if (action == "reset") {
    cli.command = Command::UserReset;
    if (cli.email.empty()) {
      return tl::unexpected("user reset requires --email");
    }
    return cli;
  }
  if (action == "scan") {
    cli.command = Command::UserScan;
    if (cli.email.empty()) {
      return tl::unexpected("user scan requires --email");
    }
    return cli;
  }
  if (action == "list" || action.empty()) {
    cli.command = Command::UserList;
    return cli;
  }
  return tl::unexpected(fmt::format("unknown user action '{}'\n{}", action, cli_usage()));
}

} // namespace hyperpix
