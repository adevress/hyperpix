#pragma once

/// Single-line terminal progress bar for the long-running CLI operations (the
/// media-directory scan). Rendering only happens when stderr is an interactive
/// terminal; on a pipe or a file every method is a no-op, so scripted runs keep
/// exactly the output they had before.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hyperpix {

class ProgressBar {
public:
  /// `label` names the operation, e.g. "scanning".
  explicit ProgressBar(std::string label);
  ~ProgressBar();

  ProgressBar(const ProgressBar&) = delete;
  ProgressBar& operator=(const ProgressBar&) = delete;

  /// True when the bar writes to an interactive terminal.
  [[nodiscard]] bool active() const noexcept { return active_; }

  /// Starts the display. A `total` of 0 means the number of steps is not known
  /// yet and an indeterminate spinner is shown.
  void begin(std::uint64_t total, std::string_view info);
  /// Reports `scanned` processed steps out of `total` and `indexed` newly added
  /// assets, redrawing the line. A `total` of 0 keeps the spinner.
  void update(std::uint64_t scanned, std::uint64_t total, std::uint64_t indexed, std::string_view info);
  /// Clears the bar so the command's own output starts on a clean line.
  void finish();

private:
  void render(std::string_view info);

  bool active_;
  bool finished_ = false;
  bool drawn_ = false;
  std::string label_;
  std::uint64_t total_ = 0;
  std::uint64_t done_ = 0;
  std::uint64_t indexed_ = 0;
  std::uint64_t tick_ = 0;
  std::size_t width_ = 80;
  std::chrono::steady_clock::time_point last_draw_{};
};

} // namespace hyperpix
