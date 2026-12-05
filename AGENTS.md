# Hyperpix coding guidelines

- Follow `AGENTS.md` of dojio and its `misc/CODE_GUIDELINES.md`.
- C++20, `pragma once`, CamelCase types, snake_case functions/variables.
- Fixed-size integer types except at C API boundaries.
- No `using namespace`, no iostreams, use fmt for all formatting.
- Use `tl::expected<T, Error>` for fallible operations, exceptions only for logic errors.
- All blocking work (RocksDB, disk I/O, EXIF, thumbnails) runs on the worker pool;
  the dojio event loop only dispatches completions through the wakeup pipe.
- Never use iostreams/fstream: use `fmt` for formatting and the `src/file_io.*`
  POSIX helpers (or `Runtime::read_file_async`, dojio, when an engine is available).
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
