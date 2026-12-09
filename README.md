# Hyperpix

A single-binary C++20 reimplementation of [Immich](https://github.com/immich-app/immich):
a self-hosted photo and video library with an Immich-style web interface, built on
the [dojio](https://github.com/adevress/dojio) io_uring runtime and the
[kiwaii](https://github.com/adevress/kiwaii) HTTP server, rendered server-side
with HTMX/progressive-enhancement markup.

## Why ?

Hyperpix is a fork & reimplementation of Immich with the following objectives:

- Ability to self host on small embedded devices (Raspberry PI )
- Easy to maintain (Single binary, embedded)
- Fast (HTMX + end to end Async I/O)


## Architecture

- Dojio -  fast asynchronous I/O - https://github.com/radiostreams/dojio
- Kiwaii - for HTTP server - https://github.com/adevress/kiwaii/tree/master
- RockDB - Embedded key value store - https://rocksdb.org/
- HTMX - HTML rendering - https://htmx.org/

## Tests

```sh
cd build-agent && ctest -V                 # full suite (hyperpix + dojio + kiwaii)
cd build-agent && ctest -L hyperpix -V     # hyperpix only (fast, < 1s)
```

| Target | Label | Coverage |
| --- | --- | --- |
| `hyperpix_tests` | `unit` | crypto, model codec, util helpers, CLI parsing |
| `hyperpix_user_tests` | `unit` | user add/scan/import/delete service, change detection |
| `hyperpix_db_tests` | `unit` | RocksDB indexes, state transitions, pagination, counters, albums, shares |
| `hyperpix_http_tests` | `integration` | routing, auth/session, IDOR, upload/multi-add, public links |
| `hyperpix_runtime_tests` | `integration` | dojio async whole-file read (chunked), error handling |
| `hyperpix_ui_tests` | `ui` | CSS `[hidden]` invariant, HTML/JS contract, escaping, `node --check` |

```sh
# optional AddressSanitizer + UndefinedBehaviorSanitizer run
cmake -G Ninja -B build-agent-asan . -DHYPERPIX_SANITIZER=ON
ninja -C build-agent-asan hyperpix_db_tests hyperpix_http_tests hyperpix_ui_tests hyperpix_tests
cd build-agent-asan && ctest -L hyperpix --output-on-failure
```
## Run

The binary is `hyperpix` and takes subcommands (parsed with cxxopts):

`--db PATH` is **mandatory for every command** (there is no `HYPERPIX_DB_PATH`
environment variable).

```sh
# run the server (defaults to 0.0.0.0:2283; use --listen to change it)
./build-agent/hyperpix --db /var/lib/hyperpix/db serve

# listen on several addresses
./build-agent/hyperpix --db /var/lib/hyperpix/db serve --listen 0.0.0.0:80 --listen 0.0.0.0:8080

# manage users (--mediadir holds the photos, --datadir the internal content;
# the account name is the email address itself)
./build-agent/hyperpix --db /var/lib/hyperpix/db user add --email alice@example.com --mediadir /srv/pics --datadir /srv/hyperpix-data/alice
./build-agent/hyperpix --db /var/lib/hyperpix/db user add --email admin@example.com --mediadir /srv/pics --datadir /srv/hyperpix-data/admin --admin
./build-agent/hyperpix --db /var/lib/hyperpix/db user modify --email alice@example.com --mediadir /srv/new-pics --datadir /srv/hyperpix-data/alice
./build-agent/hyperpix --db /var/lib/hyperpix/db user passwd --email alice@example.com   # set or change the password
./build-agent/hyperpix --db /var/lib/hyperpix/db user reset  --email alice@example.com   # remove the password (lock the account)
./build-agent/hyperpix --db /var/lib/hyperpix/db user scan   --email alice@example.com   # re-index changed photos
./build-agent/hyperpix --db /var/lib/hyperpix/db user list
./build-agent/hyperpix --db /var/lib/hyperpix/db user delete --email alice@example.com
```

`--mediadir` and `--datadir` are both mandatory and are checked with
[dojio](https://github.com/adevress/dojio) (openat + fstat): each must be a
directory the process may **read, write and search**, and the two must be
different, non-overlapping directories. `--mediadir` holds the account's photos
(indexed in place, new uploads land there); `--datadir` holds Hyperpix-internal
content such as thumbnails.

### Accounts and administrators

Hyperpix creates **no account by default** — in particular there is no
bootstrap administrator. Add the first administrator explicitly with
`user add --admin`:

```sh
./build-agent/hyperpix --db /var/lib/hyperpix/db user add --email admin@example.com --mediadir /srv/pics --datadir /srv/hyperpix-data/admin --admin
```

Without `--admin` the account is a regular user and cannot reach the `/admin`
console. Every account starts with **no password** and cannot log in until an
operator defines one with `user passwd` (which both sets and changes the
password of an existing account). `user reset` removes the password again,
locking the account until a new one is set. Login is throttled (8 failed
attempts per account per 15 minutes → `429`), and unknown or password-less
accounts still run a dummy PBKDF2 so the response time does not reveal whether
an account exists.

### Deleting a user never deletes photos

`hyperpix user delete` removes only the account's database records (assets,
albums, shared links, sessions). **The picture files are never deleted** —
neither the ones in the user's media directory nor the ones Hyperpix stored
for them. Files are unlinked only by an explicit per-picture permanent delete,
or by the explicit admin actions *Empty trash* / *Remove duplicates*.


## Configuration

All configuration is read **once at startup** from `HYPERPIX_*` environment
variables (`src/config.cpp`). `--db` is the only path not taken from the
environment: it is a mandatory command-line option.

| Variable | Type | Default | Description |
| --- | --- | --- | --- |
| `HYPERPIX_DATA_DIR` | path | `./data` | Base data directory; the defaults of the two paths below are derived from it. |
| `HYPERPIX_ORIGINALS_DIR` | path | `<data>/originals` | Fallback storage for uploaded originals of legacy accounts without a `media_dir`. |
| `HYPERPIX_THUMBS_DIR` | path | `<data>/thumbs` | Fallback thumbnail / preview cache for legacy accounts without a `data_dir`. |
| `HYPERPIX_SESSION_TTL` | integer (s) | `2592000` (30 days) | Session lifetime. |
| `HYPERPIX_MAX_UPLOAD` | integer (bytes) | `536870912` (512 MiB) | Maximum accepted upload size. |
| `HYPERPIX_TRASH_DAYS` | integer | `30` | Trash retention before permanent purge. |
| `HYPERPIX_RESCAN_INTERVAL` | integer (s) | `600` (10 min) | How often every account's media directory is re-scanned for new files (asynchronously on the event loop, at most 64 pictures at a time; the timer re-arms after each scan). `0` disables it. |
| `HYPERPIX_SEED_DEMO` | boolean | `true` | Seed a demo library on first boot; only seeds into an **existing** account (never creates one). |
| `HYPERPIX_REGISTRATION` | boolean | `false` | Allow self-registration. |
| `HYPERPIX_INSTANCE_NAME` | string | `Hyperpix` | Instance display name. |
| `HYPERPIX_BASE_URL` | URL | `http://<host>:<port>` (`localhost` when host is `0.0.0.0`) | Public base URL, used to build share links (never the `Host` header). |
| `HYPERPIX_MAP_TILE_URL` | URL template | OpenStreetMap tiles | Map tile URL with `{z}/{x}/{y}` placeholders. |
| `HYPERPIX_MAP_ATTRIBUTION` | HTML | `&copy; OpenStreetMap contributors` | Map attribution shown on the map. |

Booleans accept `1`, `true`, `yes` or `on` (anything else is false); integers
that fail to parse fall back to the default. There is **no** `HYPERPIX_DB_PATH`
anymore — pass `--db PATH` on the command line.


## Limitations

This is an early, functional slice, expected bugs.
machine learning (smart search, faces, duplicate detection heuristics),
video transcoding/streaming, WebSockets, mobile apps, partners, folders, tags
UI beyond a read-only list, and the full Immich REST API.

hyperpix is **single-threaded**: one dojio event loop owns the whole process and
blocking work (RocksDB, disk, EXIF, image decoding) runs inline on it, so a long
operation briefly stalls other requests. Thumbnails and previews are rendered as
**lossy WebP** by the internal `imagekit` library (memory-safe Wuffs decoding for
JPEG/PNG, libwebp for WebP, a hand-written ISO-BMFF parser plus libde265 for
HEIC); the full-resolution decoded frame is staged in a `TMPDIR` scratch file
instead of process memory, pictures are streamed into the decoder in 256 KiB
chunks, and identity is a hash-free tuple (name, mtime, size, resolution,
capture time and optional camera unique id) so a rescan never re-hashes a file.
If you want a full mature implementation of a photo collection management, use [Immich](https://github.com/immich-app/immich)
