# `oxb-v1` Block-Hashed Incremental Sync + LZ4/Sparse Streaming (Slice 2)

> Companion to [`DESIGN.md`](DESIGN.md) §5. This document is the normative
> Slice 2 wire/file protocol; the Xbox-side implementation is
> `src/format/oxb_sync.{h,c}`, host tests are `tests/host/test_oxb_sync.c`,
> and the browser client is the embedded page at `GET /sync`
> (`src/net/web_ui_sync.h`).

## 1. Decisions

| Question | Decision | Why |
| :--- | :--- | :--- |
| Block size | **64 KiB** (not 128 KiB) | Already fixed by the Slice 1 `.oxc` segment format (64 blocks × 64 KiB = 4 MiB segment). 128 KiB would halve table size but double re-transfer granularity and fork the format. |
| Block hash | **SHA-256** (not xxHash) | Restore integrity is the point: a block hash doubles as the verify-before-write check, SHA-256 is already required for segment hashes, and the browser has it built in (`SubtleCrypto`). xxHash would be faster but adds a second hash implementation and gives no integrity against a corrupt/malicious source. `hash_alg` is versioned in the manifest if this ever changes. |
| Table shape | **Two-level**: per-segment table, then per-block table only for changed segments | A flat per-block table for a 2 TB partition is 33.5 M × 32 B ≈ **1 GiB** — unusable. The segment table is 524,288 records × 40 B = **20 MiB** for 2 TB, streamed in chunks; each changed segment then costs a 2 KiB block table. |
| Compression | **LZ4 block format** (no frame), per 64 KiB block, raw fallback at ≥98% of raw size | Matches DESIGN §5.3. Blocks stay independently decodable, which is what makes single-block sync possible. |
| Sparse | All-zero blocks emit **zero payload bytes** (zero-mask bit) | DESIGN §5.3. FATX free-cluster skipping feeds the same mask when it lands; the format does not distinguish "zero" from "free", and restore writes zeros either way. |
| Commit point | **`manifest.json` is written/uploaded last** | A backup is only valid once its manifest exists. Interrupted syncs leave the previous manifest (and its volumes) authoritative. |

## 2. Sizes at a glance

| Unit | Size |
| :--- | :--- |
| Block | 64 KiB raw |
| Segment | 4 MiB raw = 64 blocks; stored payload ≤ 4 MiB + 256 B framing |
| Volume (`.oxc`) | ≤ 64 segments = 256 MiB raw |
| Segment-table record | 40 B: `sha256_raw[32]` + `zero_mask` u64 LE |
| Block table (one segment) | 64 × 32 B = 2,048 B |
| Block transfer record | 64 B header + payload (0 B payload if zero block) |
| Segment table, 500 MiB `C:` | 125 records = 5,000 B |
| Segment table, 2 TB `F:` | 524,288 records = 20 MiB (streamed, never held whole) |

## 3. Segment payload framing (normative)

Slice 1 defined the segment header (masks + `sha256_raw` + `sha256_stored`)
but not how variable-length LZ4 blocks are delimited inside the payload.
Slice 2 fixes that framing; decoders must implement exactly this:

For each block `i` in `0 .. blocks_present-1`, in order:

- zero-mask bit set → **no payload bytes**;
- otherwise → `uint32` little-endian `stored_block_len`, followed by that
  many bytes: the raw block bytes if the raw-mask bit is set
  (`stored_block_len` must equal the block's raw length), else one LZ4
  block that expands to exactly the block's raw length.

The final block of a partition may be short; its raw length is derived
from the segment `raw_len`. Mask bits at or beyond `blocks_present`, a
block in both masks, a payload that does not end exactly at
`stored_len`, or any hash mismatch are all hard errors. On any error the
decoder scrubs its output buffer and the caller writes nothing to disk
for that segment (**verify-before-write**).

## 4. Block transfer record (`OBK1`)

The incremental unit. 64-byte header (`oxb_block_record_header_t`):
magic `"OBK1"`, flags (exactly one of ZERO / RAW / LZ4), segment index,
block index, raw length, stored length, header CRC32, and
`sha256_raw[32]` of the expanded block; followed by `stored_len` payload
bytes (none for a zero block). The receiver expands, verifies
`sha256_raw`, and only then writes that one 64 KiB block.

## 5. HTTP protocol (browser path, zero bespoke PC app)

Implemented now: `GET /sync` (UI) and `GET /api/v1/sync/descriptor`.
The data endpoints below are specified here and implemented at the
format layer (`oxb_sync.c`); wiring them to the socket/disk transport
is the remaining integration step (the transport and ATA reader were
not part of the Slice 2 bundle).

| Endpoint | Meaning |
| :--- | :--- |
| `GET /api/v1/sync/descriptor?scope=C\|E\|F\|G\|full` | JSON: block/segment sizes, hash algorithm, per-partition segment counts and segment-table sizes. |
| `GET /api/v1/sync/segments?scope=..&offset=N&count=M` | `M` segment-table records (40 B each) starting at segment `N`. Chunked so neither side buffers the whole table; `Range` resume also applies. |
| `GET /api/v1/sync/blocks?scope=..&segment=N` | 2,048 B block hash table for segment `N`. |
| `GET /api/v1/sync/block?scope=..&segment=N&block=B` | One `OBK1` block record. |
| `PUT /api/v1/restore/block` | One `OBK1` record; `403` until physically unlocked (unchanged Slice 1 guard), verify-before-write per block. |

**Incremental backup flow (browser):** fetch descriptor → load the
previous backup's `sync-segments.bin` in the page → fetch the current
segment table in 4,096-record chunks and diff locally → for each changed
segment, fetch its block table, diff against the previous bundle's, and
download only changed blocks (or the whole segment from its `.oxc`
volume when most blocks changed) → write the new `sync-segments.bin`,
then `manifest.json` last. The `/sync` page implements the descriptor,
table-diff, and plan-generation steps today.

**Incremental restore flow:** the browser uploads the target manifest +
segment table; the console hashes its current disk segment-by-segment
(streaming, O(chunk) RAM), replies with the changed-segment list, and
accepts `OBK1` records only for those blocks. Unchanged regions are
never rewritten, which also minimises wear/time on the target drive.

## 6. Google Drive / local-file flow

The bundle gains one file: **`sync-segments.bin`** (the segment table,
§2) beside `manifest.json` and the `.oxc` volumes. For an incremental
Drive backup the console streams the previous `sync-segments.bin` from
Drive while hashing the disk, so RAM stays O(chunk) regardless of drive
size; only volumes containing changed segments are re-uploaded (as new
Drive file revisions), then `sync-segments.bin`, then `manifest.json`
last as the commit point. If the upload dies mid-way, the old manifest
still describes a complete, restorable backup. Local restore from a
bundle uses the same files with no network involved.

Atomicity is **per segment** (4 MiB) on restore and **per manifest** on
backup: a power cut mid-restore can leave earlier segments new and later
segments old, never a half-written segment, because a segment is only
written after both its stored and raw SHA-256 verify in RAM.

## 7. RAM budget (64 MB stock console)

| Buffer | Size | Notes |
| :--- | :--- | :--- |
| Raw segment buffer | 4 MiB | Already in the DESIGN §2.3 double-buffer budget |
| Stored segment buffer | 4 MiB + 256 B | The other half of that pipeline |
| LZ4 scratch (hash table) | 16 KiB | Caller-provided; no heap |
| SHA-256 context | ~112 B | Stack/static |
| Segment-table chunk | 32 KiB per side @ 1,024 records | Caller-chosen chunk size |
| Block table | 2 KiB | One segment at a time |

No function in `oxb_sync.c` allocates memory, so there are no leak or
allocation-failure paths to audit.

## 8. Safety notes

- Hashes give integrity, not confidentiality or authenticity against an
  attacker who can rewrite the whole bundle; that is unchanged from
  Slice 1 and out of scope here.
- EEPROM remains strictly read-only; nothing in this protocol writes it.
- The physical restore-unlock guard (`L+R+START` + PIN) applies to every
  restore endpoint above, exactly as in Slice 1.
- No secrets, local paths, keys, or stock bytes appear in any structure
  defined here; segment/block hashes are of the user's own disk data and
  stay inside their bundle.
