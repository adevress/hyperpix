#include "cli.hpp"

#include <termios.h>
#include <unistd.h>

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
      "  user passwd --email EMAIL define or change the account password\n"
      "      --password PASSWORD   new password; omit it to be prompted\n"
      "  user delete --email EMAIL delete an account (pictures are kept on disk)\n"
      "  user reset --email EMAIL  remove the password (the account cannot log in\n"
      "                            again until `user passwd` sets a new one)\n"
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
      ("password", "new account password (user passwd)", cxxopts::value<std::string>())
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
  if (result.count("password") != 0) {
    cli.password = result["password"].as<std::string>();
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
  if (action == "passwd") {
    cli.command = Command::UserPasswd;
    if (cli.email.empty()) {
      return tl::unexpected("user passwd requires --email");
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

Result<std::string> prompt_password(std::string_view prompt) {
  // Read one line from the given descriptor, stopping at the newline.
  const auto read_line = [](std::string_view label) -> Result<std::string> {
    if (!label.empty()) {
      fmt::print(stderr, "{}", label);
    }
    std::string line;
    char buffer[256];
    ssize_t count = 0;
    bool complete = false;
    while (!complete && (count = ::read(STDIN_FILENO, buffer, sizeof(buffer))) > 0) {
      for (ssize_t i = 0; i < count; i += 1) {
        if (buffer[i] == '\n') {
          complete = true;
          break;
        }
        line.push_back(buffer[i]);
      }
    }
    if (!label.empty()) {
      fmt::print(stderr, "\n");
    }
    if (count < 0) {
      return tl::unexpected("failed to read the password");
    }
    return line;
  };

  if (::isatty(STDIN_FILENO) == 0) {
    // Non-interactive: a single piped line is the password (no confirmation).
    auto line = read_line({});
    if (!line.has_value()) {
      return line;
    }
    if (line->empty()) {
      return tl::unexpected("no password provided");
    }
    return line;
  }

  termios saved{};
  if (::tcgetattr(STDIN_FILENO, &saved) != 0) {
    return tl::unexpected("cannot read a password from the terminal");
  }
  termios quiet = saved;
  quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
  if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) != 0) {
    return tl::unexpected("cannot disable terminal echo");
  }
  auto first = read_line(prompt);
  auto second = first.has_value() ? read_line("Confirm password: ") : first;
  (void)::tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved); // restore echo before reporting
  if (!first.has_value()) {
    return first;
  }
  if (!second.has_value()) {
    return second;
  }
  if (first->empty()) {
    return tl::unexpected("no password provided");
  }
  if (*first != *second) {
    return tl::unexpected("passwords do not match");
  }
  return first;
}

} // namespace hyperpix
