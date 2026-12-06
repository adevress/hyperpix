#include "vips_runtime.hpp"

#include <vips/vips.h>

namespace hyperpix {

VipsRuntime::VipsRuntime() {
  if (vips_init("hyperpix") != 0) {
    ok_ = false;
    return;
  }
  // The hyperpix worker pool already parallelises requests: keep each libvips
  // operation single-threaded so the two pools never oversubscribe the CPU and
  // to bound peak RSS on small boards.
  vips_concurrency_set(1);
  // No cross-request operation cache: hyperpix manages the lifetime of every
  // image itself, and a stale cache would retain decoded pixels between uploads.
  vips_cache_set_max(0);
  vips_cache_set_max_files(0);
  ok_ = true;
}

VipsRuntime::~VipsRuntime() {
  if (ok_) {
    vips_shutdown();
  }
}

void vips_ensure() {
  static const VipsRuntime runtime;
  (void)runtime;
}

} // namespace hyperpix
