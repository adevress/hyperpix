# Hyperpix coding guidelines

- Follow `AGENTS.md` of dojio and its `misc/CODE_GUIDELINES.md`.
- C++20, `pragma once`, CamelCase types, snake_case functions/variables.
- Fixed-size integer types except at C API boundaries.
- No `using namespace`, no iostreams, use fmt for all formatting.
- Use `tl::expected<T, Error>` for fallible operations, exceptions only for logic errors.
- hyperpix is **single-threaded**: there is no worker pool and no `std::thread`.
  All blocking work (RocksDB, disk I/O, EXIF, image decoding) runs inline on the
  dojio event loop; completions are queued and drained through the wakeup pipe
  so a completion never re-enters a dojio callback.
- Image work (JPEG/PNG/WebP/HEIC -> WebP thumbnails and previews) lives in the
  internal `imagekit/` shared library (Wuffs + libwebp + libde265); it owns no
  threads and stages the full decoded frame in a `TMPDIR` scratch file.
- Never use iostreams/fstream: use `fmt` for formatting and the `src/file_io.*`
  dojio helpers (or `Runtime::read_file_async` on the event loop).
- Frontend assets are real files under `embed/` (`app.css`, `app.js`,
  `htmx.min.js`, `icon.svg`) included with the C23 `#embed` directive; never
  inline CSS/JS as C++ strings.
- Prefer HTMX (`hx-*` attributes) for navigation, forms, modals and partial
  updates; keep `app.js` limited to behaviour HTMX cannot express.

## Build

Build the main flake targets with `nix build` (the derivation runs the test
suite in its check phase):

```sh
nix build .#hyperpix        # GCC
nix build .#hyperpix-clang  # Clang
```

For an iterative CMake build, use the flake development shell:

```sh
nix develop --command bash -c 'cmake -G Ninja -B build-agent . && ninja -C build-agent'
```

## Test

```sh
cd build-agent && ctest -V
```
