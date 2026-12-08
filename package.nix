# Build recipe for hyperpix (see misc/PACKAGING_GUIDELINES.md).
#
# Every dependency is a lambda parameter and no dependency version or repository
# address appears here: external dependencies are resolved by dependencies.nix
# (or by the flake, which then calls nixpkgs' callPackage on this file) and
# embedded CMake FetchContent dependencies (cxxopts, doctest) arrive as
# packages whose `.src` trees are handed to FetchContent offline.
{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  python3,
  # external dependencies
  kiwaii,
  dojio,
  fmt,
  tl-expected,
  rocksdb,
  libexif,
  libwebp,
  # image codecs for imagekit: memory-safe JPEG/PNG decoding and HEVC
  wuffs,
  libde265,
  openssl,
  # kiwaii (static) links zlib for its HTTP compression support
  zlib,
  # reference implementation used by the metadata check phase
  exiftool,
  # embedded dependencies (CLI argument parsing and unit tests) whose source
  # trees are handed to CMake FetchContent so the sandboxed build never hits
  # the network
  cxxopts,
  doctest,
  # CMake options (CMakeLists.txt) exposed as build knobs
  hyperpix_lto ? false,
  hyperpix_sanitizer_address ? false,
  hyperpix_sanitizer_undefined ? false,
  # booting the real kiwaii HTTP server registers a 16 MiB io_uring buffer pool
  # (IORING_REGISTER_BUFFERS), which needs a matching RLIMIT_MEMLOCK not
  # guaranteed inside the Nix build sandbox; keep the server-booting GUI tests
  # opt-in (and run them from nix-shell / nix develop outside the sandbox)
  hyperpix_gui_tests ? false,
}:
let
  # The version is declared once in the VERSION file and propagated to CMake and
  # to the version endpoint of the server.
  version =
    let
      version_text = lib.trim (builtins.readFile ./VERSION);
      parsed = builtins.match "([0-9]+\\.[0-9]+\\.[0-9]+)[[:space:]]*" version_text;
    in
    if parsed == null then
      throw "VERSION must contain a single x.y.z string"
    else
      builtins.head parsed;

  # exposed through passthru so the dev shell can point CMake at the exact same
  # read-only source trees offline
  fetchContentSources = {
    cxxopts = cxxopts.src;
    doctest = doctest.src;
  };

  # the objects of an LTO static library need an LTO-aware ar/ranlib, otherwise
  # the archive index is unusable; only GCC ships those wrappers in its output.
  # With any other toolchain (clang, ...) CMake keeps the compiler defaults.
  lto_tools = lib.optionals (hyperpix_lto && stdenv.cc.isGNU) [
    (lib.cmakeFeature "CMAKE_AR" "${stdenv.cc.cc}/bin/gcc-ar")
    (lib.cmakeFeature "CMAKE_RANLIB" "${stdenv.cc.cc}/bin/gcc-ranlib")
  ];
in
stdenv.mkDerivation {
  pname = "hyperpix";
  inherit version;

  # the reference checkout (base/), the media library (data/), the static/ tree,
  # instructions/ and local build*/result* directories are not sources
  src = lib.cleanSourceWith {
    src = ./.;
    filter =
      path: type:
      let
        base = baseNameOf (toString path);
      in
      lib.cleanSourceFilter path type
      && !(builtins.elem base [
        "base"
        "data"
        "static"
        "instructions"
      ])
      && !(lib.hasPrefix "build" base)
      && !(lib.hasPrefix "result" base);
  };

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
  ];

  buildInputs = [
    kiwaii
    dojio
    fmt
    tl-expected
    rocksdb
    libexif
    libwebp
    wuffs
    libde265
    openssl
    zlib
  ];

  # the C++ tests are doctest binaries, the end-to-end tests are Python scripts,
  # and the metadata tests compare against the reference exiftool
  nativeCheckInputs = [
    python3
    exiftool
  ];

  cmakeFlags = [
    "-DCMAKE_INSTALL_BINDIR=bin"
    (lib.cmakeBool "HYPERPIX_LTO_OPT" hyperpix_lto)
    (lib.cmakeBool "HYPERPIX_SANITIZER_ADDRESS" hyperpix_sanitizer_address)
    (lib.cmakeBool "HYPERPIX_SANITIZER_UNDEFINED" hyperpix_sanitizer_undefined)
    (lib.cmakeFeature "FETCHCONTENT_SOURCE_DIR_CXXOPTS" (toString fetchContentSources.cxxopts))
    (lib.cmakeFeature "FETCHCONTENT_SOURCE_DIR_DOCTEST" (toString fetchContentSources.doctest))
    # every embedded dependency is provided above: the build must not download
    (lib.cmakeBool "FETCHCONTENT_FULLY_DISCONNECTED" true)
  ]
  ++ lto_tools;

  doCheck = true;

  # run all unit, integration and UI tests; the GUI tests boot the real server
  # (16 MiB io_uring RLIMIT_MEMLOCK) and stay opt-in for sandboxed builds
  checkPhase = ''
    runHook preCheck
    ctest --output-on-failure -L hyperpix ${
      lib.optionalString (!hyperpix_gui_tests) "--label-exclude gui"
    }
    runHook postCheck
  '';

  # With HYPERPIX_LTO_OPT the objects of the internal archives are LTO bytecode:
  # stripping them rebuilds their symbol index without the LTO plugin. Keep the
  # index written by gcc-ar.
  dontStrip = hyperpix_lto;

  passthru = {
    inherit fetchContentSources;
  };

  meta = {
    description = "A single-binary, self-hosted photo and video library";
    homepage = "https://github.com/adevress/hyperpix";
    platforms = lib.platforms.linux;
    mainProgram = "hyperpix";
  };
}
