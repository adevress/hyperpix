# Hyperpix

A single-binary C++20 reimplementation of [Immich](https://github.com/immich-app/immich):
a self-hosted photo and video library with an Immich-style web interface, built on
the [dojio](https://github.com/adevress/dojio) io_uring runtime and the
[kiwaii](https://github.com/adevress/kiwaii) HTTP server, rendered server-side
with HTMX/progressive-enhancement markup.

## Build

```sh
nix-shell --run 'cmake -G Ninja -B build-agent . && ninja -C build-agent'
```

The build reuses the sibling `../dojio` and `../kiwaii` checkouts when present,
otherwise it fetches them from GitHub. RocksDB, libexif, OpenSSL and zlib come
from Nix (`shell.nix`).

## Run

The binary is `hyperpix` and takes subcommands (parsed with cxxopts):

```sh
# run the server (defaults to HYPERPIX_HOST:HYPERPIX_PORT, or 0.0.0.0:2283)
./build-agent/hyperpix serve

# listen on several addresses and use a specific database
./build-agent/hyperpix serve --listen 0.0.0.0:80 --listen 0.0.0.0:8080 --db /var/lib/hyperpix/db

# manage users (--folder is the user's collection on the server)
./build-agent/hyperpix user create --email alice@example.com --name Alice --folder /srv/pics
./build-agent/hyperpix user create --email admin@example.com --folder /srv/pics --admin
./build-agent/hyperpix user modify --email alice@example.com --folder /srv/new-pics
./build-agent/hyperpix user reset  --email alice@example.com   # force the welcome page again
./build-agent/hyperpix user list
./build-agent/hyperpix user delete --email alice@example.com
```

### Collection folders

A user can be bound to a folder on the server (their **collection**):

- `user create --folder DIR` indexes every image/video already in `DIR`
  (recursively) **in place** — the files are not copied or moved, Hyperpix just
  reads them. On restart any file added to the folder while the server was down
  is indexed automatically.
- Uploads for that user are written **into `DIR`** (a short suffix is added if a
  file of the same name exists, so the existing collection is never overwritten).
- `user modify --email EMAIL --folder DIR` switches the collection (the new
  folder is indexed on top of the existing library; existing files keep their
  paths) and/or updates `--name`.
- Users without a folder fall back to the managed originals directory.
 The account starts without a password; the user chooses one on the **welcome
page** at their first login. `--db` overrides `HYPERPIX_DB_PATH`; the other
paths come from the `HYPERPIX_*` environment.

Then open `http://localhost:2283` and log in with the seeded administrator
(`admin@hyperpix.local` / `admin`). On first start a small synthetic demo
library is generated (disable with `HYPERPIX_SEED_DEMO=0`).

## Configuration (environment variables)

| Variable | Default | Description |
| --- | --- | --- |
| `HYPERPIX_HOST` | `0.0.0.0` | Listen address |
| `HYPERPIX_PORT` | `2283` | Listen port |
| `HYPERPIX_BASE_URL` | `http://localhost:<port>` | Public base URL |
| `HYPERPIX_DATA_DIR` | `./data` | Data root |
| `HYPERPIX_DB_PATH` | `<data>/db` | RocksDB directory |
| `HYPERPIX_ORIGINALS_DIR` | `<data>/originals` | Original files |
| `HYPERPIX_THUMBS_DIR` | `<data>/thumbs` | Generated thumbnails/previews |
| `HYPERPIX_ADMIN_EMAIL` | `admin@hyperpix.local` | Seeded admin account |
| `HYPERPIX_ADMIN_PASSWORD` | `admin` | Seeded admin password |
| `HYPERPIX_WORKER_THREADS` | `4` | Blocking worker pool size |
| `HYPERPIX_SESSION_TTL` | `2592000` | Session lifetime (seconds) |
| `HYPERPIX_MAX_UPLOAD` | `536870912` | Max upload size (bytes) |
| `HYPERPIX_TRASH_DAYS` | `30` | Trash retention |
| `HYPERPIX_SEED_DEMO` | `1` | Generate a demo library on first start |
| `HYPERPIX_REGISTRATION` | `0` | Reserved |
| `HYPERPIX_INSTANCE_NAME` | `Hyperpix` | Instance name |
| `HYPERPIX_MAP_TILE_URL` | `https://tile.openstreetmap.org/{z}/{x}/{y}.png` | Leaflet XYZ tile template |
| `HYPERPIX_MAP_ATTRIBUTION` | `&copy; OpenStreetMap contributors` | Map attribution HTML |
| `HYPERPIX_OIDC_ISSUER` | | OIDC issuer (reserved) |
| `HYPERPIX_OIDC_CLIENT_ID` | | OIDC client id (reserved) |
| `HYPERPIX_OIDC_CLIENT_SECRET` | | OIDC client secret (reserved) |

## Features

- **Authentication**: local password login (web form and JSON API) with
  PBKDF2-HMAC-SHA256, session cookies, admin/user roles. Login is mandatory:
  the root `/` shows the login page, every page redirects to
  `/auth/login?next=…` and every library/media/API endpoint returns 401 for
  guests. The `next` target is validated and honored after login. Only public
  `/share/<key>` pages and `/api/share/<key>/…` media stay reachable without an
  account. OIDC configuration space is wired (`/auth/oidc/*`) but the code
  exchange is not implemented yet.
- **Upload**: multipart upload, SHA-256 de-duplication, EXIF extraction, JPEG
  thumbnail (400px) and preview (1600px) generation, disk storage. Pictures are
  streamed back through the dojio io_uring async path, never with blocking
  standard I/O.
- **Timeline**: date-grouped grid with infinite scroll, favorites, archive and
  trash views, full-screen asset viewer with EXIF details, map link, download,
  favorite/archive/trash/restore actions and keyboard navigation.
- **Albums**: create, cover art, add/remove photos, delete, share.
- **Sharing**: create public links from the viewer (single photo) or an album
  page; `/sharing/links` lists them with an absolute, copyable URL, optional
  expiry and delete. Public `/share/<key>` pages and their media endpoints need
  no account.
- **Upload**: the navbar Upload button is a `<label>` for a real file input, so
  it works without JavaScript (posting to `/upload`) and with JavaScript (async,
  progress bar, drag-and-drop).
- **Explore / search**: full-library search plus camera and place cards.
- **Map**: an OpenStreetMap (Leaflet + MarkerCluster) world map tinted for the
  dark UI, with clustered markers, thumbnail popups and links into the viewer.
  Locations come from GPS EXIF and can be set/removed by hand from any photo's
  info panel (map picker). Tile URL/attribution are configurable.
- **Memories / people / tags / utilities / settings / admin**: on-this-day
  memories, honest empty states for machine-learning features, duplicate
  detection, storage statistics and user management.
- **API**: a subset of the Immich REST surface (`/api/assets`, `/api/server-info`,
  `/api/server-stats`, `/api/auth/login`, thumbnails/previews/originals).

## Architecture

- `src/runtime.*` — worker pool plus a dojio wakeup pipe. All blocking work
  (RocksDB, disk I/O, EXIF, thumbnails) runs on the pool; completions execute on
  the event-loop thread, the only thread allowed to complete a kiwaii response.
  `Runtime::read_file_async` reads a whole file with dojio
  (`openat`/`fstat`/`pread`/`close`, 1 MiB chunks) on the event loop — this is
  how every picture is served over HTTP.
- `src/file_io.*` — synchronous file I/O for the worker pool and the CLI
  (POSIX `open`/`read`/`write`; no iostreams or fstream anywhere).
- `src/db.*` — RocksDB schema: users, sessions, assets with dedicated timeline
  indexes (`ao` active, `af` favorites, `ag` archived, `at` trash), albums,
  shared links, activities and aggregate counters.
- `src/imaging.*` — stb_image/stb_image_resize2/stb_image_write plus libexif.
- `embed/` — the real frontend assets (`app.css`, `app.js`, `icon.svg`),
  pulled into `src/render.cpp` at compile time with the C23 `#embed` directive
  (GCC 15+). Editing an asset triggers a rebuild; the bytes served are exactly
  the files on disk. Change the CSS/JS there, not in C++.
- `src/render.*` — Immich-style markup; CSS/JS come from `embed/`. HTMX
  (vendored `embed/htmx.min.js`) drives page navigation (`hx-boost`), the
  infinite timeline (`hx-get`/`hx-trigger="revealed"`), modals
  (`hx-get` into `#modal-root`), every form/action (`hx-post` + `HX-Redirect`)
  and confirmations (`hx-confirm`). `embed/app.js` is a small (~5 KB)
  progressive layer only for what HTMX cannot do: theming, the upload
  overlay/progress + drag & drop, the clipboard, the viewer keyboard and modal
  dismissal.
- `src/app.*` — request routing and services.

### kiwaii async handler

The application relies on the deferred `AsyncRequestHandler` /
`RequestResponder` extension added to the sibling kiwaii checkout: each request
is answered later, from a worker completion, while kiwaii preserves response
order. That extension is covered by `kiwaii_unit_tests` (see
`server: deferred responses are sent in request order`).

## Tests

```sh
cd build-agent && ctest -V                 # full suite (hyperpix + dojio + kiwaii)
cd build-agent && ctest -L hyperpix -V     # hyperpix only (fast, < 1s)
```

| Target | Label | Coverage |
| --- | --- | --- |
| `hyperpix_tests` | `unit` | crypto, model codec, util helpers, CLI parsing |
| `hyperpix_user_tests` | `unit` | user create/import/delete service |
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

## Limitations

This is an early, functional slice rather than full Immich parity. Notable gaps:
machine learning (smart search, faces, duplicate detection heuristics),
video transcoding/streaming, OIDC code exchange, WebSockets, mobile apps,
partners, folders, tags UI beyond a read-only list, and the full Immich REST
API. Blocking work (RocksDB, disk, EXIF, thumbnails) runs on the worker pool,
so the dojio event loop never blocks; a request is merely completed a few
microseconds later through the wakeup pipe.
