#pragma once

/// Synchronous file I/O through the POSIX C API (never iostreams). Used by the
/// worker pool and the CLI, where no dojio engine is available. HTTP media
/// serving uses Runtime::read_file_async (dojio) instead.

#include <string>
#include <string_view>

#include "util.hpp"

namespace hyperpix {

/// Reads a whole file into memory.
[[nodiscard]] Result<std::string> read_file(const std::string& path);
/// Writes (creating/truncating) a whole file.
[[nodiscard]] VoidResult write_file(const std::string& path, std::string_view data);

} // namespace hyperpix
