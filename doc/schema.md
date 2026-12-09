# Hyperpix — database schema

Hyperpix stores everything in a **single RocksDB instance**, one per Hyperpix
instance (not one per user). The directory is the `--db PATH` command-line
option. All users, assets, albums, shares, sessions and activities live in that
one database, namespaced by key prefix and, where relevant, by `owner_id`.

Relevant code: `src/db.cpp` (keys and indexes), `src/models.cpp` (value
encoding), `src/models.hpp` (record structs and flag bits).

- [Storage engine](#storage-engine)
- [Key encoding](#key-encoding)
- [Primitive value encoding](#primitive-value-encoding)
- [Record types](#record-types)
- [Key space](#key-space)
- [Counters](#counters)
- [Write batches and invariants](#write-batches-and-invariants)
- [Deletion cascades](#deletion-cascades)
- [Schema versioning](#schema-versioning)
- [Data outside the database](#data-outside-the-database)

## Storage engine

`Database::open()` (`src/db.cpp`) creates the directory if missing and opens
RocksDB with:

| Setting | Value |
| --- | --- |
| `create_if_missing` | `true` |
| `OptimizeForPointLookup(64)` | point-lookup-oriented configuration, 64 MiB block cache |
| `compression` | `kLZ4Compression` |

RocksDB manages its own files in the directory (`CURRENT`, `MANIFEST-*`,
`OPTIONS-*`, `*.sst`, `LOG`, …). Hyperpix never reads them directly.

The `Database` class is a thin wrapper: `get`, `write(WriteBatch)`, iteration.
Compound read-modify-write helpers are serialized with an in-process mutex;
RocksDB itself is thread-safe.

## Key encoding

Keys are UTF-8 strings built by concatenation with `:` separators. There is no
length prefix and no escaping: the components must therefore not contain `:`
(the code relies on `key_tail_id()` = substring after the **last** `:`).

Two helpers are used to build ordered index keys:

- `be_u64(x)` — `x` as **8 bytes, big-endian**.
- `inv(t)` = `be_u64(~(uint64_t)t)` — the bitwise complement, big-endian.

`inv()` makes lexicographic **ascending** order on the key equal **descending**
order on the signed 64-bit `t` (e.g. newest `taken_at` first). This is how the
timeline, album and activity indexes are sorted.

Throughout this document:

- `<id>` is a UUID string produced by `random_uuid()`.
- `<inv(t)>` is the 8-byte value described above (not printable).
- `<empty>` means the RocksDB value is the empty string `""`; the key alone
  carries the information.

## Primitive value encoding

Every record value begins with a **1-byte schema version** (`k_schema_version`,
currently `4`) followed by fields in a fixed order. There is no field tag and no
padding; decoding must consume exactly the whole value (`at_end()`), otherwise
the record is rejected as corrupt.

| Encoding | Size | Representation |
| --- | --- | --- |
| `u8` | 1 byte | unsigned byte |
| `bool` | 1 byte | `0` or `1` |
| `u32` | 4 bytes | unsigned, **little-endian** |
| `i32` | 4 bytes | two's-complement, little-endian |
| `u64` | 8 bytes | unsigned, little-endian |
| `i64` | 8 bytes | two's-complement, little-endian |
| `f64` | 8 bytes | IEEE-754 `double` bit pattern, little-endian |
| `str` | 4 + N | `u32` length, then N raw bytes (no terminator) |
| `strings` | 4 + Σ | `u32` count, then `count` × `str` (decoder rejects count > 65536) |

Note the two distinct integer encodings: **record fields** use little-endian,
while **key ranks** (`inv`) use big-endian. Counter values (see
[Counters](#counters)) are a third case: a raw 8-byte `uint64_t` copied with
`memcpy`, i.e. **native-endian**.

## Record types

### User — value of `u:<id>`

| # | Field | Encoding | Notes |
| --- | --- | --- | --- |
| 0 | version | `u8` | `3` |
| 1 | `id` | `str` | |
| 2 | `email` | `str` | |
| 3 | `name` | `str` | Always equal to `email` (accounts are named by email). |
| 4 | `password_hash` | `str` | PBKDF2; empty when the password is pending. |
| 5 | `flags` | `u8` | See [flag bits](#flag-bits). |
| 6 | `created_at` | `i64` | ms since epoch. |
| 7 | `storage_label` | `str` | Default `"Local"`. |
| 8 | `media_dir` | `str` | Photos/media directory; present for **version ≥ 2** (named `library_dir` in v2). |
| 9 | `data_dir` | `str` | Internal content directory (thumbnails, ...); present only for **version ≥ 3**. |

### Asset — value of `a:<id>`

| # | Field | Encoding | Notes |
| --- | --- | --- | --- |
| 0 | version | `u8` | `6` |
| 1 | `id` | `str` | |
| 2 | `owner_id` | `str` | User id. |
| 3 | `original_name` | `str` | |
| 4 | `original_path` | `str` | Absolute path on disk. |
| 5 | `mime_type` | `str` | |
| 6 | `thumbnail_path` | `str` | May be empty. |
| 7 | `preview_path` | `str` | May be empty. |
| 8 | `file_size` | `u64` | bytes |
| 9 | `width` | `i32` | |
| 10 | `height` | `i32` | |
| 11 | `taken_at` | `i64` | ms; **timeline sort key**, `0` = capture time unknown (the “Time unknown” bucket). |
| 12 | `uploaded_at` | `i64` | ms |
| 13 | `updated_at` | `i64` | ms; used by trash expiry. |
| 14 | `flags` | `u8` | See [flag bits](#flag-bits). |
| 15 | `kind` | `u8` | `AssetKind` |
| 16 | `exif` | see below | |
| 17 | `description` | `str` | |
| 18 | `rating` | `i32` | |
| 19 | `tags` | `strings` | |
| 20 | `source_mtime_ns` | `i64` | Present for **version ≥ 5**. Source-file modification time (`st_mtim`) at index time, ns since the epoch. |
| 21 | `source_created_ms` | `i64` | Present for **version ≥ 5**. EXIF/metadata capture time at index time, ms since the epoch (`0` = none). |
| 22 | `source_metadata_id` | `str` | Present for **version ≥ 6**. Optional camera-assigned unique id (EXIF ImageUniqueID); may be empty. |

Identities are hash-free: an asset is recognized by the tuple
`(original_name, source_mtime_ns, file_size, width, height, source_created_ms,
source_metadata_id)`, so a scan never re-hashes a payload. Records from before
version 6 carried a BLAKE2s `checksum` field at position 6; it is read and
discarded when decoding an older record.

Embedded `exif` (field 17), in order:

| Field | Encoding |
| --- | --- |
| `make` | `str` |
| `model` | `str` |
| `lens` | `str` |
| `software` | `str` |
| `exposure_time` | `str` |
| `f_number` | `f64` |
| `focal_length` | `f64` |
| `iso` | `i32` |
| `latitude` | `f64` |
| `longitude` | `f64` |
| `city` | `str` |
| `country` | `str` |
| `description` | `str` |
| `date_time_original` | `str` |
| `gps_valid` | `bool` | Present for **version ≥ 4**; distinguishes a real (0, 0) GPS point from “no location”. |

### Album — value of `al:<id>`

| # | Field | Encoding |
| --- | --- | --- |
| 0 | version | `u8` |
| 1 | `id` | `str` |
| 2 | `owner_id` | `str` |
| 3 | `name` | `str` |
| 4 | `description` | `str` |
| 5 | `cover_asset_id` | `str` |
| 6 | `created_at` | `i64` |
| 7 | `updated_at` | `i64` |
| 8 | `shared` | `bool` |

### SharedLink — value of `sl:<id>`

| # | Field | Encoding | Notes |
| --- | --- | --- | --- |
| 0 | version | `u8` | |
| 1 | `id` | `str` | |
| 2 | `key` | `str` | Public URL key. |
| 3 | `owner_id` | `str` | |
| 4 | `target_id` | `str` | Album or asset id, per `type`. |
| 5 | `description` | `str` | |
| 6 | `type` | `u8` | `ShareType` |
| 7 | `allow_upload` | `bool` | |
| 8 | `show_exif` | `bool` | |
| 9 | `created_at` | `i64` | |
| 10 | `expires_at` | `i64` | `0` = never. |
| 11 | `password_hash` | `str` | |

### Session — value of `se:<token>`

| # | Field | Encoding |
| --- | --- | --- |
| 0 | version | `u8` |
| 1 | `token` | `str` |
| 2 | `user_id` | `str` |
| 3 | `created_at` | `i64` |
| 4 | `expires_at` | `i64` |

### Activity — value of `act:<user_id>:<inv(created_at)>:<id>`

| # | Field | Encoding |
| --- | --- | --- |
| 0 | version | `u8` |
| 1 | `id` | `str` |
| 2 | `user_id` | `str` |
| 3 | `action` | `str` |
| 4 | `entity_type` | `str` |
| 5 | `entity_id` | `str` |
| 6 | `detail` | `str` |
| 7 | `created_at` | `i64` |

### Flag bits

`User.flags` (bit positions):

| Bit | Constant | Meaning |
| --- | --- | --- |
| 0 | `k_user_admin` | Administrator (access to `/admin`). |
| 1 | `k_user_password_pending` | No password yet; the account cannot log in until an operator sets one with `user passwd`. |

`Asset.flags` (bit positions):

| Bit | Constant | Meaning |
| --- | --- | --- |
| 0 | `k_asset_favorite` | Favorite. |
| 1 | `k_asset_archived` | Archived. |
| 2 | `k_asset_trashed` | In trash. |
| 3 | `k_asset_live` | Live photo. |

### Enumerations

| Enum | Value | Meaning |
| --- | --- | --- |
| `AssetKind` | 0 | Image |
| | 1 | Video |
| | 2 | Other |
| `ShareType` | 0 | Album |
| | 1 | Asset |

## Key space

| Key | Value | Purpose |
| --- | --- | --- |
| `u:<id>` | User record | Primary user record. |
| `ue:<lower(email)>` | `<id>` | Email → user id (unique email index). |
| `se:<token>` | Session record | Session lookup by cookie token. |
| `a:<id>` | Asset record | Primary asset record. |
| `ao:<owner>:<inv(taken_at)>:<id>` | `<empty>` | Active timeline (not archived, not trashed). |
| `af:<owner>:<inv(taken_at)>:<id>` | `<empty>` | Favorites timeline. |
| `ag:<owner>:<inv(taken_at)>:<id>` | `<empty>` | Archived timeline. |
| `at:<owner>:<inv(taken_at)>:<id>` | `<empty>` | Trash timeline. |
| `al:<id>` | Album record | Primary album record. |
| `alo:<owner>:<inv(created_at)>:<id>` | `<empty>` | Albums of an owner, newest first. |
| `aa:<album>:<inv(taken_at)>:<id>` | `<empty>` | Album membership, ordered by asset `taken_at`. |
| `ax:<asset>:<album>` | `<empty>` | Reverse membership (asset → album). |
| `sl:<id>` | SharedLink record | Primary shared-link record. |
| `slk:<key>` | `<id>` | Public key → shared-link id. |
| `slo:<owner>:<inv(created_at)>:<id>` | `<empty>` | Shared links of an owner, newest first. |
| `act:<user>:<inv(created_at)>:<id>` | Activity record | Per-user activity feed, newest first. |

Notes:

- **Timeline views.** An asset is written to exactly one of `ao`/`ag`/`at`,
  selected by its `trashed`/`archived` flags (`ao` when neither is set). It is
  additionally written to `af` when it is an active (non-trashed, non-archived)
  favorite. `remove_index()` deletes all four ranks before re-adding the new one,
  so moving an asset between views is atomic within a write batch.
- **Duplicate detection** is hash-free: `duplicate_assets(owner)` keeps the
  first asset per `(file_size, width, height, source_created_ms,
  source_metadata_id, kind)` key and reports the rest. No index is maintained.
- **Album membership** is stored twice (`aa` and `ax`) so that both "assets of an
  album, in order" and "is this asset in this album" are O(1)/range scans.
- **`all_assets(owner)`** is a full scan of the `a:` prefix filtered by
  `owner_id` (used by account deletion and duplicate detection); it is not an
  index.
- **`expired_trash_count`** scans the `at:` prefix and compares `updated_at`.

## Counters

Counters are **not** versioned records: the value is a raw 8-byte `uint64_t`
(`memcpy`, native-endian). Missing keys read as `0`. Updates never underflow
(decrements clamp at 0). They are maintained inside the same write batch as the
asset change.

Per owner:

| Key | Meaning |
| --- | --- |
| `ct:<owner>:assets` | Total owned assets (including archived and trashed). |
| `ci:<owner>` | Owned images. |
| `cv:<owner>` | Owned videos. |
| `cr:<owner>` | Owned trashed assets. |
| `cb:<owner>:bytes` | Total owned bytes. |

Global (instance-wide):

| Key | Meaning |
| --- | --- |
| `cg:assets` | Total assets. |
| `cg:bytes` | Total bytes. |
| `cgi` | Total images. |
| `cgv` | Total videos. |
| `cgr` | Total trashed assets. |

`Database::stats(owner)` reads `ct`, `ci`, `cv`, `cr`, `cb` and counts albums by
scanning `alo:<owner>:`. The global `cg*` counters are written but not currently
exposed by any read API.

## Write batches and invariants

Each mutation is one RocksDB `WriteBatch` (atomic):

| Operation | Keys written / deleted |
| --- | --- |
| `put_user` | put `u:<id>`, put `ue:<lower(email)>` |
| `erase_user` | delete `u:<id>`, `ue:<lower(email)>`, all `se:*` whose `user_id` matches; also cascades albums and shares (see below) |
| `put_session` / `delete_session` | put / delete `se:<token>` |
| `put_asset` | delete old ranks + old `ac`; put `a:<id>`, new rank(s) + `ac`, counter updates |
| `remove_asset` | delete `a:<id>`, all ranks, `ac`, all `aa`/`ax` memberships, counter updates |
| `put_album` | put `al:<id>`, put `alo:<owner>:<inv(created_at)>:<id>` (delete the previous `alo` rank when updating) |
| `delete_album` | delete `al:<id>`, its `alo` rank, all `aa` entries and matching `ax` entries |
| `add_to_album` / `remove_from_album` | put / delete `aa:<album>:<inv(taken_at)>:<asset>` and `ax:<asset>:<album>` |
| `put_share` | put `sl:<id>`, `slk:<key>`, `slo:<owner>:<inv(created_at)>:<id>` |
| `delete_share` | delete `sl:<id>`, `slk:<key>`, `slo` rank |
| `log` (activity) | put `act:<user>:<inv(created_at)>:<id>` |

Invariants the code relies on:

- `ue:` is unique per lower-cased email; user creation rejects duplicates.
- Every asset has exactly one `a:` record and exactly one of the `ao/ag/at`
  ranks (plus an `af` rank iff active favorite).
- `aa` and `ax` membership entries are created and removed together.
- `inv()` key ranks and the record's own timestamp are kept in sync on update
  (the previous rank is deleted using the previously stored value).

## Deletion cascades

- **`remove_asset`** removes the asset record, its timeline ranks, and every
  album membership (`aa`/`ax`) referencing it. It does **not** unlink files.
- **`delete_album`** removes the album, its owner rank, and every membership
  entry.
- **`erase_user`** removes the user record, email index and that user's
  sessions, and cascades `delete_album` for each owned album and `delete_share`
  for each owned share. Owned assets must be removed by the caller first
  (`delete_user` does this via `all_assets` + `remove_asset`).

## Schema versioning

- `k_schema_version` is `5`; every record starts with this byte.
- The decoder accepts any version in `[1, k_schema_version]` and only rejects a
  record whose version is out of that range or whose length does not match the
  expected field layout exactly.
- Version 1 → 2 added `User.library_dir` (the account's media directory).
- Version 2 → 3 **renamed** `library_dir` to `User.media_dir` and added
  `User.data_dir` (the account's internal content directory). `decode_user`
  reads `media_dir` for `version >= 2` and `data_dir` only for `version >= 3`,
  so v1/v2 user records still decode (their `data_dir` stays empty and the
  instance-wide fallback directories are used).
- Version 3 → 4 added `Exif.gps_valid` (distinguishes a real (0, 0) GPS point
  from “no location”).
- Version 4 → 5 added `Asset.source_mtime_ns` and `Asset.source_created_ms`, the
  source-file change-detection tuple used by the media scan. Older asset records
  decode with both at `0`, so the first rescan after the upgrade re-indexes them
  once and fills the tuple in.
- There is no in-place migration pass; new fields are handled at decode time.

## Data outside the database

The database stores **metadata and paths only**. The picture files live on disk,
in two directories per account:

- `User.media_dir` (`--mediadir`): the account's photos and videos. The
  absolute path of each file is stored in `Asset.original_path`; it is indexed
  in place, never copied.
- `User.data_dir` (`--datadir`): Hyperpix-internal content for the account.
  Derived images are written to `<data_dir>/thumbs/<asset-id>_thumb.jpg` and
  `<data_dir>/thumbs/<asset-id>_preview.jpg`, and their absolute paths are
  stored in `Asset.thumbnail_path` / `Asset.preview_path`.

For legacy accounts whose two fields are empty, the instance-wide
`HYPERPIX_ORIGINALS_DIR` and `HYPERPIX_THUMBS_DIR` are used instead.

Consequently, deleting records never deletes pictures, and restoring a backup
requires the RocksDB directory **and** the referenced media and data
directories.
