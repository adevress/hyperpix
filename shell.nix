{ pkgs ? import <nixpkgs> {} }:

let
  rocksdb = pkgs.rocksdb;
  libexif = pkgs.libexif;
in
pkgs.mkShell {
  name = "hyperpix";
  packages = with pkgs; [
    cmake
    ninja
    gcc
    git
    pkg-config
    python3
    rocksdb
    libexif
    libwebp
    openssl
    zlib
    fmt
    doctest
  ];
  env = {
    ROCKSDB_ROOT = "${rocksdb}";
    PKG_CONFIG_PATH = "${rocksdb}/lib/pkgconfig:${libexif}/lib/pkgconfig:${pkgs.libwebp}/lib/pkgconfig:${pkgs.openssl.dev}/lib/pkgconfig:${pkgs.zlib.dev}/lib/pkgconfig";
    CMAKE_PREFIX_PATH = "${rocksdb}:${libexif}:${pkgs.libwebp}:${pkgs.openssl.dev}:${pkgs.zlib.dev}";
  };
  shellHook = ''
    echo "hyperpix dev shell: cmake -G Ninja -B build-agent . && ninja -C build-agent"
  '';
}
