#include "progress.hpp"

#include <sys/ioctl.h>
#include <unistd.h>

#include <cstdio>
#include <utility>

#include <fmt/format.h>

namespace hyperpix {

namespace {

/// Columns of the terminal used by the progress stream, or a sane default.
std::size_t terminal_width() {
  struct winsize size {};
  if (::ioctl(STDERR_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) { // C API boundary
    return size.ws_col;
  }
  return 80;
}

/// Keeps `text` within `max_width` columns, dropping characters from the front
/// so the informative tail of a file name survives.
std::string shorten(std::string_view text, std::size_t max_width) {
  if (text.size() <= max_width) {
    return std::string{text};
  }
  if (max_width <= 3) {
    return std::string{text.substr(text.size() - max_width)};
  }
  return fmt::format("...{}", text.substr(text.size() - (max_width - 3)));
}

constexpr std::string_view k_spinner = "|/-\\";
constexpr std::size_t k_bar_width = 24;

} // namespace

ProgressBar::ProgressBar(std::string label) // C API boundary: isatty
    : active_(::isatty(STDERR_FILENO) != 0), label_(std::move(label)) {
  if (active_) {
    width_ = terminal_width();
  }
}

ProgressBar::~ProgressBar() {
  if (active_ && !finished_ && drawn_) {
    // Leave the cursor at the start of a clean line for the caller's message.
    fmt::print(stderr, "\r\033[K");
    (void)std::fflush(stderr);
  }
}

void ProgressBar::begin(std::uint64_t total, std::string_view info) {
  total_ = total;
  done_ = 0;
  indexed_ = 0;
  finished_ = false;
  render(info);
}

void ProgressBar::update(std::uint64_t scanned, std::uint64_t total, std::uint64_t indexed,
                         std::string_view info) {
  done_ = scanned;
  total_ = total;
  indexed_ = indexed;
  render(info);
}

void ProgressBar::finish() {
  if (active_ && !finished_ && drawn_) {
    fmt::print(stderr, "\r\033[K");
    (void)std::fflush(stderr);
  }
  finished_ = true;
}

void ProgressBar::render(std::string_view info) {
  if (!active_ || finished_) {
    return;
  }
  tick_ += 1;
  const auto now = std::chrono::steady_clock::now();
  // Throttle the redraws: a folder holding many non-media files must not turn
  // every inspected file into a terminal write. The first and last steps are
  // always drawn.
  const bool first_frame = !drawn_;
  const bool complete = total_ != 0 && done_ >= total_;
  if (!first_frame && !complete && now - last_draw_ < std::chrono::milliseconds{33}) {
    return;
  }
  drawn_ = true;
  last_draw_ = now;
  std::string head;
  if (total_ == 0) {
    const char spinner = k_spinner[static_cast<std::size_t>(tick_ % k_spinner.size())];
    head = fmt::format("{} {} ", label_, spinner);
  } else {
    const std::uint64_t percent = done_ >= total_ ? 100 : done_ * 100 / total_;
    const std::size_t filled = static_cast<std::size_t>(percent * k_bar_width / 100);
    head = fmt::format("{} [{}{}] {:>3}% {}/{} ({} indexed)  ", label_, std::string(filled, '#'),
                       std::string(k_bar_width - filled, ' '), percent, done_, total_, indexed_);
  }
  const std::size_t room = width_ > head.size() ? width_ - head.size() : 0;
  fmt::print(stderr, "\r\033[K{}{}", head, shorten(info, room));
  (void)std::fflush(stderr);
}

} // namespace hyperpix
