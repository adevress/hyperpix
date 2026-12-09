# Hyperpix — setup and configuration reference

Hyperpix is a single binary. It is configured by **command-line options** plus a
small set of **`HYPERPIX_*` environment variables** read once at startup
(`src/config.cpp`). There is no configuration file.

- [Build and run](#build-and-run)
- [Command-line options](#command-line-options)
- [Environment variables](#environment-variables)
- [Directories and permissions](#directories-and-permissions)
- [First start](#first-start)
- [Full example](#full-example)

## Build and run

Build the packaged target with the flake (this runs the test suite as part of
the build), then run the installed binary:

```sh
nix build .#hyperpix
./result/bin/hyperpix --db /var/lib/hyperpix/db serve --listen 0.0.0.0:2283
```

Use `nix build .#hyperpix-clang` for the Clang toolchain and `nix develop` to
enter a shell for iterative `cmake -G Ninja -B build-agent .` builds.

Requirements: Linux with **io_uring** (used by dojio for I/O and by the
`--mediadir` / `--datadir` validation), RocksDB, OpenSSL, zlib, libwebp,
libexif, fmt and a C++20 toolchain. The flake (`nix develop`) provides all of them.

## Command-line options

`--db PATH` is **mandatory for every command**; it selects the RocksDB database
directory (see [schema.md](schema.md)). Options may appear before or after the
sub-command.

```
usage: hyperpix --db PATH <command> [options]

global options:
  --db PATH                 database directory (required)

commands:
  serve                     run the HTTP server
      --listen HOST:PORT    listen address (repeatable, e.g. 0.0.0.0:80)
  user add                  create an account
      --email EMAIL         account email; also the user name (required)
      --mediadir DIR        photos and media directory, indexed in place (required)
      --datadir DIR         internal content directory, e.g. thumbnails (required)
      --admin               grant administrator rights
  user modify               change the media and data directories
      --email EMAIL         account email (required)
      --mediadir DIR        new media directory, indexed in place (required)
      --datadir DIR         new internal content directory (required)
  user scan --email EMAIL   re-scan the account media directory (changed files
                            are re-indexed, unchanged ones are skipped)
  user passwd --email EMAIL define or change the account password
      --password PASSWORD   new password; omit it to be prompted
  user delete --email EMAIL delete an account (pictures are kept on disk)
  user reset --email EMAIL  remove the password (the account cannot log in
                            again until `user passwd` sets a new one)
  user list                 list accounts
```

| Option | Applies to | Required | Meaning |
| --- | --- | --- | --- |
| `--db PATH` | every command | **yes** | RocksDB database directory. Created if missing. |
| `--listen HOST:PORT` | `serve` | no | Listen address; repeatable. Defaults to `0.0.0.0:2283` when omitted. `HOST` may be empty (`:8080`) and the `PORT` may be given alone. |
| `--email EMAIL` | `user add/modify/scan/passwd/delete/reset` | yes | Account email; it is also the account name. |
| `--password PASSWORD` | `user passwd` | no | New account password. Omit it to be prompted on the terminal (twice, without echo); when stdin is not a terminal a single line is read from stdin. Must be at least 6 characters. |
| `--mediadir DIR` | `user add/modify` | yes | The account's **media directory**: all its photos and videos. Indexed in place. Validated as described below. |
| `--datadir DIR` | `user add/modify` | yes | The account's **data directory**: Hyperpix-internal content (thumbnails, previews, ...). Must be a different, non-overlapping directory from `--mediadir`. Validated as described below. |
| `--admin` | `user add` | no | Grants administrator rights (access to `/admin`). Without it the account is a regular user. |
| `-h`, `--help` | — | no | Print usage and exit 0. |

`user create` is accepted as an alias of `user add`.

### On-demand media scan

`user scan --email EMAIL` re-indexes one account's `media_dir` on the spot,
without waiting for the periodic rescan. It is incremental: a file whose
size, modification time and EXIF/metadata capture time (the change-detection
tuple stored in the database) still match is **skipped without being read**;
a file whose tuple changed is re-indexed in place (same asset id, so albums,
tags and favorites are kept, and thumbnails/previews are regenerated), while a
file dropped into the folder outside Hyperpix is added as new. The command
reports `added`, `updated` and `unchanged` counts. Picture files are never
deleted by a scan.

Exit codes: `0` success, `1` runtime error (database, validation), `2` command
line parsing error.

## Environment variables

All are optional; the defaults below are the built-in ones. Unset or empty
strings fall back to the default. Booleans accept `1`, `true`, `yes` or `on`
(anything else is false). Integers that fail to parse fall back to the default.

### Storage

| Variable | Type | Default | Meaning |
| --- | --- | --- | --- |
| `HYPERPIX_DATA_DIR` | path | `./data` | Base data directory. |
| `HYPERPIX_ORIGINALS_DIR` | path | `<data>/originals` | Fallback storage for uploaded originals of legacy accounts that have no `media_dir`. |
| `HYPERPIX_THUMBS_DIR` | path | `<data>/thumbs` | Fallback thumbnail / preview cache for legacy accounts that have no `data_dir`. |

### Runtime

| Variable | Type | Default | Meaning |
| --- | --- | --- | --- |
| `HYPERPIX_SESSION_TTL` | integer (s) | `2592000` (30 days) | Session lifetime. |
| `HYPERPIX_MAX_UPLOAD` | integer (bytes) | `536870912` (512 MiB) | Maximum accepted upload size. |
| `HYPERPIX_TRASH_DAYS` | integer | `30` | Trash retention before permanent purge. |
| `HYPERPIX_RESCAN_INTERVAL` | integer (s) | `600` (10 min) | How often every account's media directory is re-scanned for new files. `0` disables the periodic scan. |

### Instance

| Variable | Type | Default | Meaning |
| --- | --- | --- | --- |
| `HYPERPIX_INSTANCE_NAME` | string | `Hyperpix` | Instance display name. |
| `HYPERPIX_BASE_URL` | URL | `http://localhost:2283` | Public base URL, used to build share links. Never derived from the `Host` header. |
| `HYPERPIX_SEED_DEMO` | boolean | `true` | Seed a demo library on first boot. Only seeds into an **existing** account; it never creates one. |
| `HYPERPIX_REGISTRATION` | boolean | `false` | Allow self-registration. |
| `HYPERPIX_MAP_TILE_URL` | URL template | `https://tile.openstreetmap.org/{z}/{x}/{y}.png` | Map tile URL with `{z}`/`{x}`/`{y}` placeholders. |
| `HYPERPIX_MAP_ATTRIBUTION` | HTML | `&copy; OpenStreetMap contributors` | Map attribution text. |

The listen host and port are **not** environment variables: they are the
`--listen` option, defaulting to `0.0.0.0:2283`.

### Periodic media rescan

While the server runs, every account's `media_dir` is re-scanned for files added
or changed outside Hyperpix (an external copy, rsync, a camera import, ...).
New pictures and videos are indexed exactly like at account creation
(recursively, media extensions only; identity is a hash-free tuple of name,
mtime, size, resolution, capture time and optional camera unique id) and become
visible without a restart. The scan runs fully asynchronously on the event
loop: a first listing counts the media files, then a second interruptible
listing indexes them at most 64 at a time, reading every picture in 256 KiB
chunks. A file already in the library is skipped without being opened when its
size and modification time still match the stored tuple; when the tuple changed
it is re-indexed in place (same asset id). The same incremental scan can be
triggered on demand with `user scan`.

- Interval: `HYPERPIX_RESCAN_INTERVAL` seconds (default **600**, i.e. 10 min;
  `0` disables it).
- The scan runs **inline on the event loop**: hyperpix is single-threaded, so a
  large scan briefly stalls request handling.
- The timer is re-armed only **after** a scan completes (or fails), so a slow
  scan of a very large collection never overlaps the next one — the effective
  period is `max(interval, scan duration)`.
- The scanner is armed once, not per listener, so several `--listen` addresses
  never scan the collections twice in parallel.
- The **first** scan is queued (not run on the startup path) once the servers
  are listening, so a large collection does not delay startup; subsequent scans
  follow every `HYPERPIX_RESCAN_INTERVAL` seconds.

Removed variables (no longer read): `HYPERPIX_DB_PATH` (use `--db`),
`HYPERPIX_HOST`, `HYPERPIX_PORT`, `HYPERPIX_ADMIN_EMAIL`,
`HYPERPIX_ADMIN_PASSWORD`, `HYPERPIX_ADMIN_NAME`, and all `HYPERPIX_OIDC_*`.

## Directories and permissions

- `--db PATH` — the RocksDB directory. Created automatically; must be writable
  by the process. Back it up by copying the whole directory (or with a RocksDB
  checkpoint) while the server is stopped.
Each account owns **two** directories, both mandatory and both created by the
operator before `user add`:

- `--mediadir DIR` — the account's photos and videos. Existing media is
  indexed in place (recursively) and new uploads are written here.
- `--datadir DIR` — Hyperpix-internal content for the account. Derived images
  are written to `<datadir>/thumbs/<asset-id>_{thumb,preview}.jpg`; the
  directory is reserved for internal content, not for user media.

Both directories must:

1. already exist and be directories the process can **read, write and search**
   (mode `rwx` for the effective user/group), checked with dojio
   (`openat` + `fstat`); a failure reads e.g.
   `media directory: … is not a usable directory: read, write and search rights are required`;
2. be **different and non-overlapping** — neither may be the other or contain
   it (canonical paths are compared). This keeps the generated thumbnails from
   ever being re-indexed as media.

The instance-wide `HYPERPIX_ORIGINALS_DIR` and `HYPERPIX_THUMBS_DIR` are only
fallbacks for legacy accounts whose `media_dir` / `data_dir` are empty; new
accounts always use their own two directories.

Deleting an account never deletes picture files; see the README.

## First start

Hyperpix ships **no account and no administrator**. Create the first
administrator before (or after) starting the server:

```sh
mkdir -p /srv/pics /srv/hyperpix-data/admin
./build-agent/hyperpix --db /var/lib/hyperpix/db user add \
    --email admin@example.com --mediadir /srv/pics --datadir /srv/hyperpix-data/admin --admin
```

Every new account starts with **no password** and therefore **cannot log in**.
An operator defines (or later changes) it with `user passwd --email …`:

```sh
./build-agent/hyperpix --db /var/lib/hyperpix/db user passwd \
    --email admin@example.com --password 'a-strong-secret'
```

Omit `--password` to be prompted instead. `user reset --email …` removes the
password again, locking the account until a new one is set.

## Full example

```sh
# directories: media (photos) and per-account internal data
mkdir -p /srv/hyperpix/data /srv/pics /srv/hyperpix-data/admin /srv/alice /srv/hyperpix-data/alice

# first administrator (media in /srv/pics, internal data in /srv/hyperpix-data/admin)
./build-agent/hyperpix --db /srv/hyperpix/data/db user add \
    --email admin@example.com --mediadir /srv/pics --datadir /srv/hyperpix-data/admin --admin

# a regular user with their own media and data directories
./build-agent/hyperpix --db /srv/hyperpix/data/db user add \
    --email alice@example.com --mediadir /srv/alice --datadir /srv/hyperpix-data/alice

# list accounts
./build-agent/hyperpix --db /srv/hyperpix/data/db user list

# run the server on port 8080
HYPERPIX_DATA_DIR=/srv/hyperpix/data \
HYPERPIX_BASE_URL=https://photos.example.com \
./build-agent/hyperpix --db /srv/hyperpix/data/db serve --listen 0.0.0.0:8080
```
