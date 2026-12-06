#pragma once

/// Whole-file I/O through dojio (io_uring), with a POSIX C API fallback when
/// the ring cannot be created (e.g. a restricted sandbox). Used by the worker
/// pool and the CLI; HTTP media serving uses Runtime::read_file_async (dojio)
/// instead.

#include <string>
#include <string_view>

#include "util.hpp"

namespace hyperpix {

/// Reads a whole file into memory.
[[nodiscard]] Result<std::string> read_file(const std::string& path);
/// Writes (creating/truncating) a whole file.
[[nodiscard]] VoidResult write_file(const std::string& path, std::string_view data);

} // namespace hyperpix
