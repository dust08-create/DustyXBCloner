/*
 * DustyXBCloner - oxb-v1 block-hashed incremental sync + LZ4/sparse streamer
 * Copyright (C) DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Slice 2 core (see docs/OXB_V1_SYNC.md for the wire protocol).
 *
 * Design constraints honoured by every function in this module:
 *  - Zero dynamic allocation. All work buffers are caller-provided and
 *    fixed-size, so the module fits the 64 MB stock Xbox budget and has
 *    no allocation-failure or leak paths.
 *  - Freestanding-friendly: only <stdint.h>/<stddef.h>/<stdbool.h> and
 *    the existing oxb_format.h / handoff.h headers. No libc calls.
 *  - Verify-before-write: decoders check SHA-256 of the stored payload
 *    and of the expanded raw bytes before returning success, and scrub
 *    the output buffer on failure so partial data cannot be used by
 *    accident. Callers must still only write to disk on success.
 */
#ifndef DUSTYXBCLONER_FORMAT_OXB_SYNC_H
#define DUSTYXBCLONER_FORMAT_OXB_SYNC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "oxb_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4), streaming, no allocation                     */
/* ------------------------------------------------------------------ */

#define OXB_SHA256_DIGEST_SIZE 32u
#define OXB_SHA256_BLOCK_SIZE  64u

typedef struct {
    uint32_t state[8];
    uint64_t total_len;                     /* bytes fed so far */
    uint8_t  block[OXB_SHA256_BLOCK_SIZE];  /* partial block */
    uint32_t block_len;                     /* valid bytes in block */
} oxb_sha256_ctx_t;

void oxb_sha256_init(oxb_sha256_ctx_t *ctx);
void oxb_sha256_update(oxb_sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void oxb_sha256_final(oxb_sha256_ctx_t *ctx, uint8_t out[OXB_SHA256_DIGEST_SIZE]);
/* One-shot convenience wrapper. */
void oxb_sha256(const uint8_t *data, size_t len, uint8_t out[OXB_SHA256_DIGEST_SIZE]);
/* Constant-time digest comparison (true if equal). */
bool oxb_sha256_equal(const uint8_t a[OXB_SHA256_DIGEST_SIZE],
                      const uint8_t b[OXB_SHA256_DIGEST_SIZE]);

/* ------------------------------------------------------------------ */
/* LZ4 block codec (standard LZ4 block format, no frame header)       */
/* ------------------------------------------------------------------ */

/*
 * Caller-provided compressor scratch: a 4096-entry hash table of
 * 32-bit positions (16 KiB). Allocate it statically or inside an
 * existing work pool; it is fully overwritten on each compress call.
 */
#define OXB_LZ4_HASH_ENTRIES 4096u
typedef struct {
    uint32_t table[OXB_LZ4_HASH_ENTRIES];
} oxb_lz4_scratch_t;

/* Worst-case compressed size for an input of n bytes (LZ4 bound). */
#define OXB_LZ4_COMPRESS_BOUND(n) ((n) + ((n) / 255u) + 16u)

/*
 * Compress src[0..src_len) as one LZ4 block into dst[0..dst_cap).
 * Returns the compressed length, or 0 if it does not fit / input is
 * invalid. A return value >= src_len means "store raw instead"; the
 * segment encoder applies the >=98% raw-fallback rule from DESIGN.md.
 */
uint32_t oxb_lz4_compress_block(oxb_lz4_scratch_t *scratch,
                                const uint8_t *src, uint32_t src_len,
                                uint8_t *dst, uint32_t dst_cap);

/*
 * Decompress one LZ4 block. Strictly bounds-checked: any malformed
 * sequence (offset 0, offset beyond bytes produced, length overrun,
 * trailing garbage) returns false. On success dst holds exactly
 * dst_len bytes and the whole input was consumed.
 */
bool oxb_lz4_decompress_block(const uint8_t *src, uint32_t src_len,
                              uint8_t *dst, uint32_t dst_len);

/* ------------------------------------------------------------------ */
/* Segment encode/decode (4 MiB raw = 64 x 64 KiB blocks)             */
/* ------------------------------------------------------------------ */

/*
 * Stored payload framing (normative, docs/OXB_V1_SYNC.md section 3):
 * for each block i in 0..blocks_present-1, in order:
 *   - zero-mask bit set:  no payload bytes at all;
 *   - otherwise:          uint32 little-endian stored_block_len,
 *                         followed by that many bytes (raw block bytes
 *                         if the raw-mask bit is set, else one LZ4
 *                         block that expands to the block's raw length).
 */
#define OXC_SEGMENT_STORED_MAX (OXC_SEGMENT_RAW_MAX + \
                                OXC_BLOCKS_PER_SEGMENT * 4u)

bool oxb_block_is_zero(const uint8_t *data, uint32_t len);

/*
 * Encode one segment. raw_len is 1..OXC_SEGMENT_RAW_MAX (only the
 * final segment of a partition may be short / not block-aligned).
 * stored_cap should be OXC_SEGMENT_STORED_MAX for a guaranteed fit.
 * On success returns stored payload length and fills *hdr_out
 * (finalized, CRC included). On failure returns 0 and zeroes *hdr_out.
 * A return of 0 with an all-zero segment is NOT possible: that case
 * succeeds with stored length 0; distinguish via hdr_out->magic.
 * (Use oxb_segment_encode_ex if you need an unambiguous status.)
 */
uint32_t oxb_segment_encode(const uint8_t *raw, uint32_t raw_len,
                            uint64_t raw_lba, bool use_lz4,
                            uint8_t *stored, uint32_t stored_cap,
                            oxc_segment_header_t *hdr_out,
                            oxb_lz4_scratch_t *scratch);
bool oxb_segment_encode_ex(const uint8_t *raw, uint32_t raw_len,
                           uint64_t raw_lba, bool use_lz4,
                           uint8_t *stored, uint32_t stored_cap,
                           oxc_segment_header_t *hdr_out,
                           oxb_lz4_scratch_t *scratch);

/*
 * Decode and verify one segment (verify-before-write):
 * header CRC -> sha256_stored -> expand sparse/LZ4 -> sha256_raw.
 * raw_cap must be >= hdr->raw_len. On failure raw_out[0..raw_len)
 * is scrubbed to zero and false is returned; the caller must not
 * write anything to disk for this segment.
 */
bool oxb_segment_decode(const oxc_segment_header_t *hdr,
                        const uint8_t *stored, uint32_t stored_len,
                        uint8_t *raw_out, uint32_t raw_cap);

/* ------------------------------------------------------------------ */
/* Block hash table + incremental diff                                */
/* ------------------------------------------------------------------ */

/*
 * Per-block SHA-256 table for one segment: out[i] is the SHA-256 of
 * block i's raw bytes (the final partial block is hashed over its
 * actual length only; blocks past raw_len get the hash of empty
 * input and must be ignored by comparing raw_len first).
 * Table size is 64*32 = 2048 bytes per segment.
 */
void oxb_segment_block_hashes(const uint8_t *raw, uint32_t raw_len,
                              uint8_t out[OXC_BLOCKS_PER_SEGMENT]
                                         [OXB_SHA256_DIGEST_SIZE]);

/*
 * Bit i of the result is set when block i differs between the two
 * tables. Blocks at or beyond blocks_present are never reported.
 */
uint64_t oxb_sync_changed_blocks(
    const uint8_t old_table[OXC_BLOCKS_PER_SEGMENT][OXB_SHA256_DIGEST_SIZE],
    const uint8_t new_table[OXC_BLOCKS_PER_SEGMENT][OXB_SHA256_DIGEST_SIZE],
    uint32_t blocks_present);

/* Called once per changed segment, in ascending index order. */
typedef void (*oxb_sync_changed_fn)(void *user, uint64_t segment_index);

/*
 * Segment-level diff over one chunk of the segment hash table.
 * Callers stream the table in chunks (e.g. 1024 segments = 32 KiB
 * per side) so RAM stays O(chunk) even for multi-TB partitions;
 * base_index is the absolute index of old_hashes[0]/new_hashes[0].
 * Returns the number of changed segments in this chunk.
 */
uint64_t oxb_sync_diff_segments(
    const uint8_t (*old_hashes)[OXB_SHA256_DIGEST_SIZE],
    const uint8_t (*new_hashes)[OXB_SHA256_DIGEST_SIZE],
    uint64_t count, uint64_t base_index,
    oxb_sync_changed_fn on_changed, void *user);

/* Segments in volume vol_index for a partition of total_raw_len. */
uint32_t oxb_volume_segment_count(uint64_t total_raw_len, uint32_t vol_index);
uint64_t oxb_total_segment_count(uint64_t total_raw_len);
uint32_t oxb_total_volume_count(uint64_t total_raw_len);

/* ------------------------------------------------------------------ */
/* Single-block transfer record (incremental sync unit)               */
/* ------------------------------------------------------------------ */

#define OXB_BLOCK_RECORD_MAGIC 0x314B424Fu /* "OBK1" little-endian */
#define OXB_BLOCK_RECORD_HEADER_SIZE 64u
#define OXB_BLOCK_FLAG_ZERO (1u << 0) /* no payload; block is all zero */
#define OXB_BLOCK_FLAG_RAW  (1u << 1) /* payload is raw block bytes */
#define OXB_BLOCK_FLAG_LZ4  (1u << 2) /* payload is one LZ4 block */

typedef struct {
    uint32_t magic;          /* OXB_BLOCK_RECORD_MAGIC */
    uint32_t flags;          /* OXB_BLOCK_FLAG_* (exactly one) */
    uint64_t segment_index;  /* segment within the partition */
    uint32_t block_index;    /* 0..63 within the segment */
    uint32_t raw_len;        /* expanded length, 1..OXC_BLOCK_SIZE */
    uint32_t stored_len;     /* payload bytes following this header */
    uint32_t header_crc32;   /* CRC32 with this field zeroed */
    uint8_t  sha256_raw[OXB_SHA256_DIGEST_SIZE];
} oxb_block_record_header_t;

_Static_assert(sizeof(oxb_block_record_header_t) ==
               OXB_BLOCK_RECORD_HEADER_SIZE,
               "oxb_block_record_header_t must be exactly 64 bytes");

/*
 * Encode one block as header+payload into out[0..out_cap).
 * Returns total record bytes, or 0 on failure. Zero blocks encode
 * as a bare 64-byte header with no payload.
 */
uint32_t oxb_block_record_encode(const uint8_t *raw, uint32_t raw_len,
                                 uint64_t segment_index, uint32_t block_index,
                                 bool use_lz4,
                                 uint8_t *out, uint32_t out_cap,
                                 oxb_lz4_scratch_t *scratch);

/*
 * Decode+verify one block record (exact length required).
 * On success *hdr_out (if non-NULL) receives the header and raw_out
 * holds hdr->raw_len verified bytes. On failure raw_out is scrubbed
 * (up to raw_cap) and false is returned.
 */
bool oxb_block_record_decode(const uint8_t *record, uint32_t record_len,
                             uint8_t *raw_out, uint32_t raw_cap,
                             oxb_block_record_header_t *hdr_out);

/* ------------------------------------------------------------------ */
/* Volume streamer (backup) and restore streamer (verify-then-write)  */
/* ------------------------------------------------------------------ */

/* Random-access raw source (ATA partition, file, fake disk in tests). */
typedef bool (*oxb_read_at_fn)(void *user, uint64_t offset_bytes,
                               uint8_t *dst, uint32_t len);
/* Sequential sink (HTTP socket, Drive resumable upload, file). */
typedef bool (*oxb_write_seq_fn)(void *user, const uint8_t *src, uint32_t len);
/* Sequential source (HTTP request body, Drive download, file). */
typedef bool (*oxb_read_seq_fn)(void *user, uint8_t *dst, uint32_t len);
/* Verified-raw sink at an absolute LBA (ATA write). Only ever called
 * with a segment whose stored+raw SHA-256 both verified. */
typedef bool (*oxb_write_at_lba_fn)(void *user, uint64_t raw_lba,
                                    const uint8_t *raw, uint32_t len);
/* Optional: a new .oxc volume is starting (open next file / upload). */
typedef bool (*oxb_volume_begin_fn)(void *user, uint32_t vol_index,
                                    uint32_t segment_count);

typedef struct {
    uint64_t raw_bytes;
    uint64_t stored_bytes;   /* headers + payloads emitted/consumed */
    uint64_t segments;
    uint64_t zero_blocks;
    uint64_t lz4_blocks;
    uint64_t raw_blocks;
} oxb_stream_stats_t;

/*
 * Stream a whole partition backup: for each 256 MiB volume, emit the
 * volume header, then each segment header + stored payload, reading
 * raw bytes via read_at and writing via write_seq. raw_buf must hold
 * OXC_SEGMENT_RAW_MAX and stored_buf OXC_SEGMENT_STORED_MAX; together
 * with the 16 KiB LZ4 scratch this is the entire RAM cost, matching
 * the double-buffered segment pipeline in the 64 MB budget.
 * start_lba is the partition's starting 512-byte LBA.
 */
bool oxb_backup_stream(oxb_read_at_fn read_at, oxb_write_seq_fn write_seq,
                       oxb_volume_begin_fn on_volume_begin, void *user,
                       uint32_t part_id, uint64_t total_raw_len,
                       uint64_t start_lba, bool use_lz4,
                       uint8_t *raw_buf, uint8_t *stored_buf,
                       oxb_lz4_scratch_t *scratch,
                       oxb_stream_stats_t *stats_out);

/*
 * Stream a restore: read volume/segment headers and payloads via
 * read_seq, verify each segment fully in RAM, and only then hand it
 * to write_at_lba. Stops at the first corrupt/short segment; earlier
 * segments are already written (atomicity is per 4 MiB segment, not
 * per volume - see docs/OXB_V1_SYNC.md section 6). part_id and
 * total_raw_len must match the volume headers or nothing is written
 * for that volume. The caller is responsible for the physical
 * restore-unlock guard before invoking this.
 */
bool oxb_restore_stream(oxb_read_seq_fn read_seq,
                        oxb_write_at_lba_fn write_at_lba, void *user,
                        uint32_t part_id, uint64_t total_raw_len,
                        uint64_t start_lba,
                        uint8_t *raw_buf, uint8_t *stored_buf,
                        oxb_stream_stats_t *stats_out);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_FORMAT_OXB_SYNC_H */
