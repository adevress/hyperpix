#pragma once

/// Whole-file I/O through dojio (io_uring). Used by the CLI and the inline
/// server path; HTTP media serving uses Runtime::read_file_async (dojio)
/// instead.

#include <string>
#include <string_view>
#include <vector>

#include "util.hpp"

namespace hyperpix {

/// The size and modification time of a file, obtained without reading it.
/// Used by the media scan to decide whether an already-indexed picture must be
/// re-read.
struct FileStat {
  std::uint64_t size = 0;
  /// Modification time in nanoseconds since the Unix epoch (`st_mtim`).
  std::int64_t mtime_ns = 0;
};

/// Stats `path` through dojio (openat/fstat/close).
[[nodiscard]] Result<FileStat> stat_file(const std::string& path);

/// Reads a whole file into memory.
[[nodiscard]] Result<std::string> read_file(const std::string& path);
/// Writes (creating/truncating) a whole file.
[[nodiscard]] VoidResult write_file(const std::string& path, std::string_view data);

/// Creates a directory and every missing parent through dojio mkdir_recursive.
/// Idempotent on an existing tree.
[[nodiscard]] VoidResult create_directories(const std::string& path);

/// Recursively lists the regular files below root through dojio list_recursive
/// (opendir/readdir, like find(1)). Paths are absolute when root is absolute.
[[nodiscard]] Result<std::vector<std::string>> list_directory_recursive(const std::string& root);

} // namespace hyperpix
