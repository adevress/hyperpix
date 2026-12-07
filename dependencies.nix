# Dependency listing for hyperpix (see misc/PACKAGING_GUIDELINES.md).
#
# External dependencies (RocksDB, libexif, libwebp, OpenSSL, zlib, fmt,
# tl-expected) and embedded CMake sources (cxxopts, doctest) are resolved from
# the nixpkgs collection. Dependencies are provided here ONLY if the selected
# nixpkgs does not already contain them (currently dojio and kiwaii, which are
# not packaged in nixpkgs yet).
#
# The pinned nixos-25.11 revision below is the default for non-flake consumers
# (`nix-build . -A hyperpix`); a `nixpkgs` passed in the lambda (flake input or
# path) takes precedence, and an already imported `pkgs` set is used as-is so
# that overlays and configuration of the caller are preserved.
{
  # nixpkgs source; ignored when `pkgs` is provided
  nixpkgs ? builtins.fetchTarball {
    # nixos-25.11 revision, matching flake.lock
    url = "https://github.com/NixOS/nixpkgs/archive/b6018f87da91d19d0ab4cf979885689b469cdd41.tar.gz";
    sha256 = "sha256-twXPFqFsrrY5r28Zh7Homgcp2gUMBgQ6WDS98Q/3xFI=";
  },
  system ? builtins.currentSystem,
  # already imported package set (overlays, config, cross compilation)
  pkgs ? import nixpkgs {
    inherit system;
    # nixpkgs classifies the Boost Software License (used by dojio) as unfree;
    # allow it for dojio only so plain `nix-build` / `nix build` work without
    # global nix configuration (same predicate as dojio/dependencies.nix)
    config.allowUnfreePredicate = pkg: (pkg.pname or "") == "dojio";
  },
  # optional pre-built derivations (passed by flake.nix or caller)
  dojio ? null,
  kiwaii ? null,
}:
let
  inherit (pkgs) lib;

  # Upstream dojio main: MPMC queue + AtomicSharedValue (merge #20), the API
  # hyperpix scans on.
  dojio_src = builtins.fetchTarball {
    url = "https://github.com/radiostreams/dojio/archive/909f620c338c23d4b220e9f6ffa123201a4a9eb0.tar.gz";
    sha256 = "0nd0ji884rdlr0qhv0q9bjikzwzivxi641y54hd8iwwsc8na11ka";
  };

  # Upstream kiwaii "packaging" branch commit (same revision locked in flake.lock).
  kiwaii_src = builtins.fetchTarball {
    url = "https://github.com/adevress/kiwaii/archive/54b342fdeca9f5580aa44c42a3aec1a892d3d4ac.tar.gz";
    sha256 = "sha256-wI96eQr8dwBoJgW+AEiu3vu5pSDb/z4g9CKCDiuvTQE=";
  };

  resolved_dojio =
    if dojio != null then
      dojio
    else if pkgs ? dojio then
      pkgs.dojio
    else
      (import dojio_src { inherit system pkgs; }).dojio;

  resolved_kiwaii =
    if kiwaii != null then
      kiwaii
    else if pkgs ? kiwaii then
      pkgs.kiwaii
    else
      let
        kiwaii_deps = import "${kiwaii_src}/dependencies.nix" {
          inherit system pkgs;
          dojio = resolved_dojio;
        };
      in
      pkgs.callPackage "${kiwaii_src}/package.nix" (builtins.removeAttrs kiwaii_deps [ "pkgs" ]);
in
{
  inherit pkgs;

  # Extra dependencies passed to `pkgs.callPackage ./package.nix`: ONLY include
  # attributes that are not already provided by `pkgs` (or were explicitly
  # overridden by the caller, e.g. from flake inputs).
  extra_deps =
    lib.optionalAttrs (dojio != null || !(pkgs ? dojio)) {
      dojio = resolved_dojio;
    }
    // lib.optionalAttrs (kiwaii != null || !(pkgs ? kiwaii)) {
      kiwaii = resolved_kiwaii;
    }
    // lib.optionalAttrs (!(pkgs ? cxxopts)) {
      cxxopts = {
        src = pkgs.fetchFromGitHub {
          owner = "jarro2783";
          repo = "cxxopts";
          tag = "v3.3.1";
          sha256 = "1klmgh9yyydc3cg2ijsbnmv6mm2p2hjmz3qv5gmjgls3gw8km8vd";
        };
      };
    }
    // lib.optionalAttrs (!(pkgs ? doctest)) {
      doctest = {
        src = pkgs.fetchFromGitHub {
          owner = "doctest";
          repo = "doctest";
          tag = "v2.4.12";
          sha256 = "1bwywljm4lzgwl5mig0h4621z7lx3xz0lzhwq9ys71lxdh8ka6qp";
        };
      };
    };
}
