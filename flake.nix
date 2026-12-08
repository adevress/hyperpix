# Flake entry point for hyperpix (see misc/PACKAGING_GUIDELINES.md).
#
#   nix build .#hyperpix
#   nix build .#hyperpix-clang
#   nix develop
#   nix flake check
#
# Dependency resolution lives in dependencies.nix and the build recipe in
# package.nix, both shared with the non-flake entry point (default.nix), which
# also defines the development shell and local targets.
{
  description = "hyperpix - a single-binary, self-hosted photo and video library";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-25.11";
    # dojio master: adds the limiter (bounded concurrency) and the interruptible
    # recursive directory listing (readdir_recursive / RecursiveDirHandle) that
    # the asynchronous scan relies on.
    dojio = {
      url = "github:radiostreams/dojio/2a5591c432a4bdaf6b628229e38747c0f62f0ff8";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    # kiwaii "packaging" branch
    kiwaii = {
      url = "github:adevress/kiwaii/packaging";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.dojio.follows = "dojio";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      dojio,
      kiwaii,
    }:
    let
      # hyperpix is a Linux server: it relies on io_uring (through dojio)
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      for_all_systems = f: nixpkgs.lib.genAttrs systems f;

      # the nixpkgs package collection with the hyperpix packages added on top;
      # the same union default.nix returns for non-flake consumers
      packages_for =
        system:
        import ./default.nix {
          inherit nixpkgs system;
          dojio = dojio.packages.${system}.dojio;
          kiwaii = kiwaii.packages.${system}.kiwaii;
          dojio-clang = dojio.packages.${system}.dojio-clang;
          kiwaii-clang = kiwaii.packages.${system}.kiwaii-clang;
        };

      # the exact same local package targets exposed by default.nix
      local_targets =
        system:
        let
          all = packages_for system;
        in
        {
          inherit (all) hyperpix hyperpix-clang default;
        };
    in
    {
      # full inheritance: every nixpkgs package plus the hyperpix targets above,
      # e.g. `nix build .#legacyPackages.x86_64-linux.hello`
      legacyPackages = for_all_systems packages_for;

      # the local targets, e.g. `nix build .#hyperpix` or `nix build`
      packages = for_all_systems local_targets;

      checks = for_all_systems (
        system:
        let
          targets = local_targets system;
        in
        {
          inherit (targets) hyperpix hyperpix-clang;
        }
      );

      devShells = for_all_systems (system: {
        default = (packages_for system).devShell;
      });
    };
}
