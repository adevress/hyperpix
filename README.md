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


## Limitations

This is an early, functional slice rather than full Immich parity. Notable gaps:
machine learning (smart search, faces, duplicate detection heuristics),
video transcoding/streaming, OIDC code exchange, WebSockets, mobile apps,
partners, folders, tags UI beyond a read-only list, and the full Immich REST
API. Blocking work (RocksDB, disk, EXIF, thumbnails) runs on the worker pool,
so the dojio event loop never blocks; a request is merely completed a few
microseconds later through the wakeup pipe.
