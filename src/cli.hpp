#pragma once

/// Command line parsing (cxxopts): `hyperpix serve` runs the server and
/// `hyperpix user add|modify|delete|reset|scan|passwd|list` manages accounts.
/// Hyperpix never creates an administrator by itself: `user add --admin` does.
/// Accounts are created without a password and cannot log in until one is set
/// with `user passwd`.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "util.hpp"

namespace hyperpix {

enum class Command : std::uint8_t {
  Help,
  Serve,
  UserCreate,
  UserModify,
  UserDelete,
  UserList,
  UserPasswd,
  UserReset,
  UserScan
};

struct CliOptions {
  Command command = Command::Help;
  std::vector<std::string> listens; // "host:port" values (serve)
  std::string db_path; // mandatory for every command (--db PATH)
  std::string email;     // user add/modify/delete/passwd/reset/scan (also the user name)
  std::string password;  // user passwd: new password (--password); prompted when empty
  std::string media_dir; // user add/modify: media (photos) directory (--mediadir DIR)
  std::string data_dir;  // user add/modify: internal content directory (--datadir DIR)
  bool admin = false;    // user add --admin grants administrator rights
};

/// Parses argv. On error returns the message (already suitable for stderr).
[[nodiscard]] Result<CliOptions> parse_cli(std::int32_t argc, char** argv);
/// Usage text printed for help/errors.
[[nodiscard]] std::string cli_usage();

/// Reads a password without echoing it. When stdin is a terminal it prompts on
/// stderr and asks for confirmation; otherwise it reads a single line from
/// stdin so scripts can pipe the password in. Returns an error when no password
/// is available or the confirmation does not match.
[[nodiscard]] Result<std::string> prompt_password(std::string_view prompt);

} // namespace hyperpix
