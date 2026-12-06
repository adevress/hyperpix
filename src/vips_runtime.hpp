#pragma once

/// Process-wide libvips initialisation.
///
/// libvips keeps global state (GLib type system, loader cache, thread pool) and
/// must be initialised once before any image operation. Hyperpix supplies the
/// concurrency through its own worker pool, so libvips is pinned to a single
/// worker per operation and its operation cache is disabled. Image work itself
/// lives in imaging.hpp; this type only owns the lifecycle.

namespace hyperpix {

class VipsRuntime {
public:
  VipsRuntime();
  ~VipsRuntime();
  VipsRuntime(const VipsRuntime&) = delete;
  VipsRuntime& operator=(const VipsRuntime&) = delete;

  /// True when libvips initialised successfully.
  [[nodiscard]] bool ok() const { return ok_; }

private:
  bool ok_ = false;
};

/// Initialises libvips once for the whole process; safe to call from any thread
/// (the first call performs the initialisation, later calls are no-ops). Every
/// image operation depends on it, so callers do not need to manage lifetime.
void vips_ensure();

} // namespace hyperpix
