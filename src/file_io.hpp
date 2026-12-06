#pragma once

/// Whole-file I/O through dojio (io_uring), with a POSIX C API fallback when
/// the ring cannot be created (e.g. a restricted sandbox). Used by the worker
/// pool and the CLI; HTTP media serving uses Runtime::read_file_async (dojio)
/// instead.

#include <string>
#include <string_view>
#include <vector>

#include "util.hpp"

namespace hyperpix {

/// Reads a whole file into memory.
[[nodiscard]] Result<std::string> read_file(const std::string& path);
/// Writes (creating/truncating) a whole file.
[[nodiscard]] VoidResult write_file(const std::string& path, std::string_view data);

/// Creates a directory and every missing parent through dojio mkdir_recursive
/// (the asynchronous counterpart of std::filesystem::create_directories).
/// Idempotent on an existing tree.
[[nodiscard]] VoidResult create_directories(const std::string& path);

/// Recursively lists the regular files below root through dojio list_recursive
/// (opendir/readdir, like find(1)) instead of the blocking recursive directory
/// iterator. Paths are absolute when root is absolute.
[[nodiscard]] Result<std::vector<std::string>> list_directory_recursive(const std::string& root);

} // namespace hyperpix
