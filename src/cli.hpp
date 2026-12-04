#pragma once

/// Command line parsing (cxxopts): `hyperpix serve` runs the server and
/// `hyperpix user create|delete|list` manages accounts.

#include <cstdint>
#include <string>
#include <vector>

#include "util.hpp"

namespace hyperpix {

enum class Command : std::uint8_t { Help, Serve, UserCreate, UserModify, UserDelete, UserList, UserReset };

struct CliOptions {
  Command command = Command::Help;
  std::vector<std::string> listens; // "host:port" values (serve)
  std::string db_path;              // overrides HYPERPIX_DB_PATH when set
  std::string email;  // user create/modify/delete/reset (also the user name)
  std::string folder; // user create/modify (collection folder on the server)
  bool admin = false;               // user create
};

/// Parses argv. On error returns the message (already suitable for stderr).
[[nodiscard]] Result<CliOptions> parse_cli(int argc, char** argv);
/// Usage text printed for help/errors.
[[nodiscard]] std::string cli_usage();

} // namespace hyperpix
