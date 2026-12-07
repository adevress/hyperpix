#pragma once

/// Command line parsing (cxxopts): `hyperpix serve` runs the server and
/// `hyperpix user add|modify|delete|reset|list` manages accounts. Hyperpix never
/// creates an administrator by itself: `user add --admin` does.

#include <cstdint>
#include <string>
#include <vector>

#include "util.hpp"

namespace hyperpix {

enum class Command : std::uint8_t { Help, Serve, UserCreate, UserModify, UserDelete, UserList, UserReset, UserScan };

struct CliOptions {
  Command command = Command::Help;
  std::vector<std::string> listens; // "host:port" values (serve)
  std::string db_path; // mandatory for every command (--db PATH)
  std::string email;     // user add/modify/delete/reset (also the user name)
  std::string media_dir; // user add/modify: media (photos) directory (--mediadir DIR)
  std::string data_dir;  // user add/modify: internal content directory (--datadir DIR)
  bool admin = false;    // user add --admin grants administrator rights
};

/// Parses argv. On error returns the message (already suitable for stderr).
[[nodiscard]] Result<CliOptions> parse_cli(std::int32_t argc, char** argv);
/// Usage text printed for help/errors.
[[nodiscard]] std::string cli_usage();

} // namespace hyperpix
