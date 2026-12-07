# Non-flake entry point for hyperpix (see misc/PACKAGING_GUIDELINES.md).
#
#   nix-build . -A hyperpix
#   nix-build . -A hyperpix-clang
#   nix build -f . hyperpix
#   nix-shell            # development shell
#
# It returns the nixpkgs package collection with the locally defined packages
# added on top, so every nixpkgs package stays reachable from the same entry
# point (`nix-build . -A hello` also works).
#
# `nixpkgs` is optional: dependencies.nix falls back to its pinned nixpkgs when
# it is omitted. Pass `pkgs` (an already imported package set) to keep the
# caller's overlays and configuration.
{
  nixpkgs ? null,
  system ? builtins.currentSystem,
  pkgs ? null,
  dojio ? null,
  kiwaii ? null,
  dojio-clang ? null,
  kiwaii-clang ? null,
}:
let
  args = {
    inherit system;
  }
  // (if nixpkgs == null then { } else { inherit nixpkgs; })
  // (if pkgs == null then { } else { inherit pkgs; })
  // (if dojio == null then { } else { inherit dojio; })
  // (if kiwaii == null then { } else { inherit kiwaii; });

  dependencies = import ./dependencies.nix args;
  # the resolved package set (never bind it as `pkgs`: that is the lambda
  # parameter the args above are built from)
  deps_pkgs = dependencies.pkgs;
  inherit (deps_pkgs) lib;

  # hyperpix uses C23 `#embed` (src/render.cpp), which requires GCC >= 15 or
  # Clang >= 19. On nixpkgs revisions whose default GCC is older than 15
  # (such as nixos-25.11 with GCC 14), select gcc15Stdenv.
  gcc_stdenv =
    if
      deps_pkgs.stdenv.cc.isGNU
      && lib.versionOlder deps_pkgs.stdenv.cc.version "15"
      && (deps_pkgs ? gcc15Stdenv)
    then
      deps_pkgs.gcc15Stdenv
    else
      deps_pkgs.stdenv;

  # Clang >= 19 (llvmPackages.stdenv is Clang 21 on nixos-25.11).
  clang_stdenv = deps_pkgs.llvmPackages.stdenv;

  # Resolve the dojio/kiwaii packages selected by dependencies.nix (or pkgs).
  base_dojio = dependencies.extra_deps.dojio or deps_pkgs.dojio;
  base_kiwaii = dependencies.extra_deps.kiwaii or deps_pkgs.kiwaii;

  # The dojio MPMC redesign (merge #20) renamed SharedValue/BoxPtr::make(resource,
  # ...) to make_with_allocator(resource, ...). No kiwaii revision has migrated to
  # it yet, so apply the mechanical rename to the pinned sources here.
  patch_kiwaii =
    pkg:
    pkg.overrideAttrs (prev: {
      patches = (prev.patches or [ ]) ++ [ ./misc/kiwaii-dojio-make-with-allocator.patch ];
    });

  # GCC 15 cannot link GCC 14 LTO bytecode from upstream dojio's default
  # GCC-14+LTO archive; when we upgraded stdenv to gcc15Stdenv, disable LTO on
  # dojio so its archive links cleanly with GCC 15 (and also with clang in the
  # devShell).
  gcc_dojio =
    if gcc_stdenv != deps_pkgs.stdenv then
      base_dojio.override { dojio_lto = false; }
    else
      base_dojio;

  gcc_kiwaii = patch_kiwaii (
    if gcc_stdenv != deps_pkgs.stdenv then
      base_kiwaii.override { dojio = gcc_dojio; }
    else
      base_kiwaii
  );

  hyperpix = deps_pkgs.callPackage ./package.nix (
    dependencies.extra_deps
    // {
      stdenv = gcc_stdenv;
      dojio = gcc_dojio;
      kiwaii = gcc_kiwaii;
    }
  );

  resolved_dojio_clang =
    if dojio-clang != null then
      dojio-clang
    else
      base_dojio.override {
        stdenv = clang_stdenv;
        dojio_lto = false;
      };

  resolved_kiwaii_clang = patch_kiwaii (
    if kiwaii-clang != null then
      kiwaii-clang
    else
      base_kiwaii.override {
        stdenv = clang_stdenv;
        dojio = resolved_dojio_clang;
      }
  );

  hyperpix-clang = hyperpix.override {
    stdenv = clang_stdenv;
    dojio = resolved_dojio_clang;
    kiwaii = resolved_kiwaii_clang;
  };

  # Development shell (also exposed by flake.nix as `nix develop` and by
  # `nix-shell` on this non-flake entry point): external dependencies come from
  # `inputsFrom`
  # (so pkg-config and CMake hooks set PKG_CONFIG_PATH / CMAKE_PREFIX_PATH
  # automatically), and embedded FetchContent dependencies (cxxopts, doctest)
  # are pointed at their nixpkgs source trees so a plain
  # `cmake -G Ninja -B build-agent .` configures completely offline.
  devShell = (deps_pkgs.mkShell.override { stdenv = gcc_stdenv; }) {
    name = "hyperpix";

    inputsFrom = [ hyperpix ];

    packages = with deps_pkgs; [
      git
      nodejs
    ];

    env = {
      FETCHCONTENT_SOURCE_DIR_CXXOPTS = toString hyperpix.passthru.fetchContentSources.cxxopts;
      FETCHCONTENT_SOURCE_DIR_DOCTEST = toString hyperpix.passthru.fetchContentSources.doctest;
    };

    shellHook = ''
      echo "hyperpix dev shell: cmake -G Ninja -B build-agent . && ninja -C build-agent"
    '';
  };
in
deps_pkgs
// {
  inherit hyperpix hyperpix-clang devShell;

  # `nix-shell` and `nix-shell .` open the development shell
  shell = devShell;

  default = hyperpix;
}
