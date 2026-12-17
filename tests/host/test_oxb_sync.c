/*
 * DustyXBCloner - host unit tests for oxb-v1 sync / LZ4 / sparse streamer
 * Copyright (C) DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Standalone (no test framework) so it runs anywhere a host C compiler
 * exists. From the repo root:
 *
 *   cc -std=c11 -Wall -Wextra -Werror -O2 -I src \
 *      tests/host/test_oxb_sync.c \
 *      src/format/oxb_sync.c src/format/oxb_format.c \
 *      -o /tmp/test_oxb_sync && /tmp/test_oxb_sync
 *
 * (oxb_format.c also needs src/util/mem.h from the full tree.)
 * Exit status 0 = all checks passed; failures print file:line.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "format/oxb_sync.h"

static int g_failures;
static int g_checks;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static uint32_t g_rng = 0x12345678u;
static uint8_t rng_byte(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return (uint8_t)(g_rng >> 24);
}
static void fill_random(uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) p[i] = rng_byte();
}
static void fill_pattern(uint8_t *p, uint32_t n) {
    static const char pat[] = "DustyXBCloner oxb-v1 segment payload! ";
    for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)pat[i % (sizeof(pat) - 1)];
}
static bool all_zero(const uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (p[i] != 0) return false;
    return true;
}
static bool digest_eq_hex(const uint8_t d[32], const char *hex) {
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(hex + i * 2, "%2x", &v) != 1 || d[i] != (uint8_t)v)
            return false;
    }
    return true;
}

/* ---------------- SHA-256 ---------------- */
static void test_sha256(void) {
    uint8_t d[32];
    oxb_sha256((const uint8_t *)"", 0, d);
    CHECK(digest_eq_hex(d,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    oxb_sha256((const uint8_t *)"abc", 3, d);
    CHECK(digest_eq_hex(d,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    /* FIPS 180-4 example: 1,000,000 x 'a', fed in odd-sized chunks. */
    oxb_sha256_ctx_t ctx;
    oxb_sha256_init(&ctx);
    uint8_t buf[999];
    memset(buf, 'a', sizeof(buf));
    uint32_t left = 1000000u;
    while (left > 0) {
        uint32_t take = left < sizeof(buf) ? left : (uint32_t)sizeof(buf);
        oxb_sha256_update(&ctx, buf, take);
        left -= take;
    }
    oxb_sha256_final(&ctx, d);
    CHECK(digest_eq_hex(d,
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    uint8_t d2[32];
    memcpy(d2, d, 32);
    CHECK(oxb_sha256_equal(d, d2));
    d2[31] ^= 1u;
    CHECK(!oxb_sha256_equal(d, d2));
}

/* ---------------- LZ4 ---------------- */
static oxb_lz4_scratch_t g_scratch;

static void lz4_roundtrip(const uint8_t *src, uint32_t len, bool expect_shrink) {
    uint8_t *comp = malloc(OXB_LZ4_COMPRESS_BOUND(len) + 64);
    uint8_t *back = malloc(len ? len : 1);
    CHECK(comp != NULL && back != NULL);
    uint32_t clen = oxb_lz4_compress_block(&g_scratch, src, len, comp,
                                           OXB_LZ4_COMPRESS_BOUND(len) + 64);
    CHECK(clen != 0);
    if (expect_shrink) CHECK(clen < len / 2);
    memset(back, 0xA5, len);
    CHECK(oxb_lz4_decompress_block(comp, clen, back, len));
    CHECK(memcmp(src, back, len) == 0);
    free(comp);
    free(back);
}

static void test_lz4(void) {
    uint8_t *buf = malloc(OXC_BLOCK_SIZE);
    CHECK(buf != NULL);

    fill_pattern(buf, OXC_BLOCK_SIZE);
    lz4_roundtrip(buf, OXC_BLOCK_SIZE, true);

    fill_random(buf, OXC_BLOCK_SIZE); /* incompressible: still round-trips */
    lz4_roundtrip(buf, OXC_BLOCK_SIZE, false);

    memset(buf, 0, OXC_BLOCK_SIZE);
    lz4_roundtrip(buf, OXC_BLOCK_SIZE, true);

    /* Small / boundary sizes (below the 12-byte match window too). */
    for (uint32_t len = 1; len <= 64; len++) {
        fill_pattern(buf, len);
        lz4_roundtrip(buf, len, false);
    }
    /* Long literal run then a match, and a match with big offset. */
    fill_random(buf, 40000);
    memcpy(buf + 40000, buf, 20000);
    lz4_roundtrip(buf, 60000, false);
    /* Overlapping match (run-length). */
    memset(buf, 'x', 5000);
    lz4_roundtrip(buf, 5000, true);

    /* Corrupt inputs must be rejected, not overrun. */
    uint8_t out[256];
    const uint8_t bad_offset0[] = {0x00, 0x00, 0x00};
    CHECK(!oxb_lz4_decompress_block(bad_offset0, sizeof(bad_offset0),
                                    out, sizeof(out)));
    const uint8_t bad_offset_far[] = {0x10, 'a', 0xFF, 0xFF};
    CHECK(!oxb_lz4_decompress_block(bad_offset_far, sizeof(bad_offset_far),
                                    out, 64));
    const uint8_t bad_lit_overrun[] = {0xF0, 0xFF, 0xFF, 'a'};
    CHECK(!oxb_lz4_decompress_block(bad_lit_overrun, sizeof(bad_lit_overrun),
                                    out, sizeof(out)));
    const uint8_t truncated[] = {0x40, 'a', 'b'};
    CHECK(!oxb_lz4_decompress_block(truncated, sizeof(truncated), out, 4));
    /* Valid stream but wrong expected output length. */
    fill_pattern(buf, 100);
    uint8_t comp[512];
    uint32_t clen = oxb_lz4_compress_block(&g_scratch, buf, 100, comp,
                                           sizeof(comp));
    CHECK(clen != 0);
    CHECK(!oxb_lz4_decompress_block(comp, clen, out, 99));
    CHECK(!oxb_lz4_decompress_block(comp, clen, out, 101));
    free(buf);
}

/* ---------------- Segment encode/decode ---------------- */
static uint8_t *g_raw;
static uint8_t *g_stored;
static uint8_t *g_back;

static void segment_roundtrip(uint32_t raw_len, bool use_lz4) {
    oxc_segment_header_t hdr;
    CHECK(oxb_segment_encode_ex(g_raw, raw_len, 12345, use_lz4, g_stored,
                                OXC_SEGMENT_STORED_MAX, &hdr, &g_scratch));
    CHECK(oxc_segment_header_validate(&hdr));
    CHECK(hdr.raw_len == raw_len && hdr.raw_lba == 12345);
    memset(g_back, 0xA5, raw_len);
    CHECK(oxb_segment_decode(&hdr, g_stored, hdr.stored_len, g_back,
                             OXC_SEGMENT_RAW_MAX));
    CHECK(memcmp(g_raw, g_back, raw_len) == 0);
}

static void test_segment(void) {
    /* All-zero segment: sparse, zero stored bytes. */
    memset(g_raw, 0, OXC_SEGMENT_RAW_MAX);
    oxc_segment_header_t hdr;
    CHECK(oxb_segment_encode_ex(g_raw, OXC_SEGMENT_RAW_MAX, 0, true,
                                g_stored, OXC_SEGMENT_STORED_MAX, &hdr,
                                &g_scratch));
    CHECK(hdr.stored_len == 0);
    CHECK(hdr.block_zero_mask == UINT64_MAX);
    CHECK((hdr.flags & OXC_FLAG_ZERO_SKIP) != 0);
    segment_roundtrip(OXC_SEGMENT_RAW_MAX, true);

    /* Mixed: compressible, zero, incompressible, partial tail block. */
    fill_pattern(g_raw, OXC_BLOCK_SIZE);                          /* LZ4 */
    memset(g_raw + OXC_BLOCK_SIZE, 0, OXC_BLOCK_SIZE);            /* zero */
    fill_random(g_raw + 2 * OXC_BLOCK_SIZE, OXC_BLOCK_SIZE);      /* raw */
    fill_pattern(g_raw + 3 * OXC_BLOCK_SIZE, 1000);               /* tail */
    uint32_t raw_len = 3 * OXC_BLOCK_SIZE + 1000;
    segment_roundtrip(raw_len, true);
    CHECK(oxb_segment_encode_ex(g_raw, raw_len, 7, true, g_stored,
                                OXC_SEGMENT_STORED_MAX, &hdr, &g_scratch));
    CHECK((hdr.block_zero_mask & (1ULL << 1)) != 0);
    CHECK((hdr.block_raw_mask & (1ULL << 2)) != 0); /* >=98% -> raw */
    CHECK((hdr.block_raw_mask & (1ULL << 0)) == 0); /* compressed */
    CHECK((hdr.flags & OXC_FLAG_LZ4) != 0);
    /* Without LZ4 everything non-zero is raw, still round-trips. */
    segment_roundtrip(raw_len, false);

    /* Single small block. */
    fill_pattern(g_raw, 37);
    segment_roundtrip(37, true);

    /* Corruption: payload bit-flip -> sha256_stored catches it,
       output scrubbed. */
    fill_pattern(g_raw, OXC_BLOCK_SIZE);
    CHECK(oxb_segment_encode_ex(g_raw, OXC_BLOCK_SIZE, 0, true, g_stored,
                                OXC_SEGMENT_STORED_MAX, &hdr, &g_scratch));
    g_stored[10] ^= 0xFFu;
    memset(g_back, 0xA5, OXC_BLOCK_SIZE);
    CHECK(!oxb_segment_decode(&hdr, g_stored, hdr.stored_len, g_back,
                              OXC_SEGMENT_RAW_MAX));
    CHECK(all_zero(g_back, OXC_BLOCK_SIZE));

    /* Corruption: lying zero-mask (header re-finalized so CRC passes)
       -> sha256_raw catches it. */
    CHECK(oxb_segment_encode_ex(g_raw, OXC_BLOCK_SIZE, 0, true, g_stored,
                                OXC_SEGMENT_STORED_MAX, &hdr, &g_scratch));
    oxc_segment_header_t lying = hdr;
    lying.block_zero_mask |= 1ULL;
    lying.block_raw_mask &= ~1ULL;
    lying.stored_len = 0;
    oxb_sha256(g_stored, 0, lying.sha256_stored);
    oxc_segment_header_finalize(&lying);
    CHECK(!oxb_segment_decode(&lying, g_stored, 0, g_back,
                              OXC_SEGMENT_RAW_MAX));

    /* Truncated / extended payload and bad lengths rejected. */
    CHECK(!oxb_segment_decode(&hdr, g_stored, hdr.stored_len - 1, g_back,
                              OXC_SEGMENT_RAW_MAX));
    CHECK(!oxb_segment_encode_ex(g_raw, 0, 0, true, g_stored,
                                 OXC_SEGMENT_STORED_MAX, &hdr, &g_scratch));
    CHECK(hdr.magic == 0);
    CHECK(!oxb_segment_encode_ex(g_raw, OXC_SEGMENT_RAW_MAX + 1, 0, true,
                                 g_stored, OXC_SEGMENT_STORED_MAX, &hdr,
                                 &g_scratch));
    /* Too-small stored buffer fails cleanly instead of overflowing. */
    fill_random(g_raw, OXC_BLOCK_SIZE);
    CHECK(!oxb_segment_encode_ex(g_raw, OXC_BLOCK_SIZE, 0, true, g_stored,
                                 16, &hdr, &g_scratch));
}

/* ---------------- Block table / diff / records ---------------- */
static uint64_t g_changed_seen[8];
static uint32_t g_changed_n;
static void on_changed(void *user, uint64_t idx) {
    (void)user;
    if (g_changed_n < 8) g_changed_seen[g_changed_n] = idx;
    g_changed_n++;
}

static void test_sync_diff(void) {
    fill_pattern(g_raw, 4 * OXC_BLOCK_SIZE);
    static uint8_t old_table[64][32], new_table[64][32];
    oxb_segment_block_hashes(g_raw, 4 * OXC_BLOCK_SIZE, old_table);
    memcpy(new_table, old_table, sizeof(old_table));
    CHECK(oxb_sync_changed_blocks(old_table, new_table, 4) == 0);
    g_raw[2 * OXC_BLOCK_SIZE + 5] ^= 1u; /* change block 2 only */
    oxb_segment_block_hashes(g_raw, 4 * OXC_BLOCK_SIZE, new_table);
    CHECK(oxb_sync_changed_blocks(old_table, new_table, 4) == (1ULL << 2));
    /* Blocks past blocks_present are ignored even if tables differ. */
    new_table[10][0] ^= 1u;
    CHECK(oxb_sync_changed_blocks(old_table, new_table, 4) == (1ULL << 2));

    /* Segment-level streaming diff with a base offset. */
    static uint8_t old_segs[5][32], new_segs[5][32];
    for (int i = 0; i < 5; i++) {
        memset(old_segs[i], i, 32);
        memset(new_segs[i], i, 32);
    }
    new_segs[1][0] ^= 1u;
    new_segs[4][0] ^= 1u;
    g_changed_n = 0;
    uint64_t n = oxb_sync_diff_segments(old_segs, new_segs, 5, 1000,
                                        on_changed, NULL);
    CHECK(n == 2 && g_changed_n == 2);
    CHECK(g_changed_seen[0] == 1001 && g_changed_seen[1] == 1004);

    /* Volume/segment arithmetic, including rollover boundaries. */
    CHECK(oxb_total_segment_count(1) == 1);
    CHECK(oxb_total_segment_count(OXC_SEGMENT_RAW_MAX) == 1);
    CHECK(oxb_total_segment_count((uint64_t)OXC_SEGMENT_RAW_MAX * 64) == 64);
    CHECK(oxb_total_volume_count((uint64_t)OXC_SEGMENT_RAW_MAX * 64) == 1);
    CHECK(oxb_total_volume_count((uint64_t)OXC_SEGMENT_RAW_MAX * 65) == 2);
    CHECK(oxb_volume_segment_count((uint64_t)OXC_SEGMENT_RAW_MAX * 65, 0) == 64);
    CHECK(oxb_volume_segment_count((uint64_t)OXC_SEGMENT_RAW_MAX * 65, 1) == 1);
    CHECK(oxb_volume_segment_count((uint64_t)OXC_SEGMENT_RAW_MAX * 65, 2) == 0);
    /* 2 TB partition: segment table is 16 MiB, streamed - not 1 GiB. */
    uint64_t segs_2tb = oxb_total_segment_count(2ULL * 1024 * 1024 * 1024 * 1024);
    CHECK(segs_2tb == 524288);
    CHECK(segs_2tb * OXB_SYNC_SEGMENT_RECORD_SIZE == 20ULL * 1024 * 1024);
}

static void test_block_record(void) {
    uint8_t *rec = malloc(OXB_BLOCK_RECORD_HEADER_SIZE +
                          OXB_LZ4_COMPRESS_BOUND(OXC_BLOCK_SIZE));
    uint8_t *back = malloc(OXC_BLOCK_SIZE);
    CHECK(rec != NULL && back != NULL);
    uint32_t cap = OXB_BLOCK_RECORD_HEADER_SIZE +
                   OXB_LZ4_COMPRESS_BOUND(OXC_BLOCK_SIZE);

    fill_pattern(g_raw, OXC_BLOCK_SIZE);
    uint32_t n = oxb_block_record_encode(g_raw, OXC_BLOCK_SIZE, 42, 3, true,
                                         rec, cap, &g_scratch);
    CHECK(n > OXB_BLOCK_RECORD_HEADER_SIZE && n < OXC_BLOCK_SIZE);
    oxb_block_record_header_t hdr;
    memset(back, 0xA5, OXC_BLOCK_SIZE);
    CHECK(oxb_block_record_decode(rec, n, back, OXC_BLOCK_SIZE, &hdr));
    CHECK(hdr.segment_index == 42 && hdr.block_index == 3);
    CHECK(hdr.flags == OXB_BLOCK_FLAG_LZ4);
    CHECK(memcmp(g_raw, back, OXC_BLOCK_SIZE) == 0);

    /* Zero block: bare header, no payload. */
    memset(g_raw, 0, OXC_BLOCK_SIZE);
    n = oxb_block_record_encode(g_raw, OXC_BLOCK_SIZE, 42, 4, true,
                                rec, cap, &g_scratch);
    CHECK(n == OXB_BLOCK_RECORD_HEADER_SIZE);
    memset(back, 0xA5, OXC_BLOCK_SIZE);
    CHECK(oxb_block_record_decode(rec, n, back, OXC_BLOCK_SIZE, &hdr));
    CHECK(hdr.flags == OXB_BLOCK_FLAG_ZERO && all_zero(back, OXC_BLOCK_SIZE));

    /* Incompressible block: raw payload. */
    fill_random(g_raw, OXC_BLOCK_SIZE);
    n = oxb_block_record_encode(g_raw, OXC_BLOCK_SIZE, 1, 0, true,
                                rec, cap, &g_scratch);
    CHECK(n == OXB_BLOCK_RECORD_HEADER_SIZE + OXC_BLOCK_SIZE);
    CHECK(oxb_block_record_decode(rec, n, back, OXC_BLOCK_SIZE, &hdr));
    CHECK(hdr.flags == OXB_BLOCK_FLAG_RAW);
    CHECK(memcmp(g_raw, back, OXC_BLOCK_SIZE) == 0);

    /* Corrupt payload / truncated record rejected + scrubbed. */
    rec[OXB_BLOCK_RECORD_HEADER_SIZE + 100] ^= 0xFFu;
    memset(back, 0xA5, OXC_BLOCK_SIZE);
    CHECK(!oxb_block_record_decode(rec, n, back, OXC_BLOCK_SIZE, &hdr));
    CHECK(all_zero(back, OXC_BLOCK_SIZE));
    CHECK(!oxb_block_record_decode(rec, n - 1, back, OXC_BLOCK_SIZE, &hdr));
    free(rec);
    free(back);
}

/* ---------------- Volume streamer round-trip ---------------- */
typedef struct {
    uint8_t *disk;        /* fake partition */
    uint64_t disk_len;
    uint8_t *stream;      /* captured .oxc bytes */
    uint64_t stream_len;
    uint64_t stream_cap;
    uint64_t read_pos;    /* restore sequential cursor */
    uint8_t *restored;    /* fake target disk */
    uint32_t volumes_begun;
    uint32_t writes;
} fake_io_t;

static bool fake_read_at(void *user, uint64_t off, uint8_t *dst, uint32_t len) {
    fake_io_t *io = user;
    if (off + len > io->disk_len) return false;
    memcpy(dst, io->disk + off, len);
    return true;
}
static bool fake_write_seq(void *user, const uint8_t *src, uint32_t len) {
    fake_io_t *io = user;
    if (io->stream_len + len > io->stream_cap) return false;
    memcpy(io->stream + io->stream_len, src, len);
    io->stream_len += len;
    return true;
}
static bool fake_volume_begin(void *user, uint32_t vol, uint32_t segs) {
    fake_io_t *io = user;
    (void)vol; (void)segs;
    io->volumes_begun++;
    return true;
}
static bool fake_read_seq(void *user, uint8_t *dst, uint32_t len) {
    fake_io_t *io = user;
    if (io->read_pos + len > io->stream_len) return false;
    memcpy(dst, io->stream + io->read_pos, len);
    io->read_pos += len;
    return true;
}
static bool fake_write_at_lba(void *user, uint64_t raw_lba,
                              const uint8_t *raw, uint32_t len) {
    fake_io_t *io = user;
    uint64_t off = (raw_lba - 1000) * 512u; /* start_lba = 1000 in tests */
    if (off + len > io->disk_len) return false;
    memcpy(io->restored + off, raw, len);
    io->writes++;
    return true;
}

static void test_streamer(void) {
    /* 2 full segments + a short tail segment. */
    uint64_t total = (uint64_t)OXC_SEGMENT_RAW_MAX * 2 + 12345;
    fake_io_t io;
    memset(&io, 0, sizeof(io));
    io.disk_len = total;
    io.disk = malloc(total);
    io.restored = calloc(1, total);
    io.stream_cap = total + 1024 * 1024;
    io.stream = malloc(io.stream_cap);
    CHECK(io.disk && io.restored && io.stream);
    fill_pattern(io.disk, OXC_SEGMENT_RAW_MAX);              /* seg 0: LZ4 */
    memset(io.disk + OXC_SEGMENT_RAW_MAX, 0, OXC_SEGMENT_RAW_MAX); /* sparse */
    fill_random(io.disk + 2ULL * OXC_SEGMENT_RAW_MAX, 12345);      /* tail */

    oxb_stream_stats_t st;
    CHECK(oxb_backup_stream(fake_read_at, fake_write_seq, fake_volume_begin,
                            &io, 2, total, 1000, true,
                            g_raw, g_stored, &g_scratch, &st));
    CHECK(io.volumes_begun == 1);
    CHECK(st.segments == 3 && st.raw_bytes == total);
    CHECK(st.zero_blocks == 64);
    CHECK(st.stored_bytes == io.stream_len);
    CHECK(io.stream_len < total / 2); /* sparse+LZ4 actually shrank it */

    /* Volume header at the front validates and describes the volume. */
    oxc_volume_header_t vhdr;
    memcpy(&vhdr, io.stream, sizeof(vhdr));
    CHECK(oxc_volume_header_validate(&vhdr));
    CHECK(vhdr.part_id == 2 && vhdr.vol_index == 0 &&
          vhdr.segment_count == 3 && vhdr.total_raw_len == total);

    CHECK(oxb_restore_stream(fake_read_seq, fake_write_at_lba, &io,
                             2, total, 1000, g_raw, g_stored, &st));
    CHECK(io.writes == 3);
    CHECK(memcmp(io.disk, io.restored, total) == 0);

    /* Corrupt the last segment's payload: restore must stop before
       writing it, earlier segments already written (per-segment
       atomicity), and report failure. */
    io.stream[io.stream_len - 10] ^= 0xFFu;
    memset(io.restored, 0, total);
    io.read_pos = 0;
    io.writes = 0;
    CHECK(!oxb_restore_stream(fake_read_seq, fake_write_at_lba, &io,
                              2, total, 1000, g_raw, g_stored, &st));
    CHECK(io.writes == 2);
    CHECK(memcmp(io.disk, io.restored, 2ULL * OXC_SEGMENT_RAW_MAX) == 0);
    CHECK(all_zero(io.restored + 2ULL * OXC_SEGMENT_RAW_MAX, 12345));

    /* Wrong partition id: nothing written at all. */
    io.read_pos = 0;
    io.writes = 0;
    CHECK(!oxb_restore_stream(fake_read_seq, fake_write_at_lba, &io,
                              6, total, 1000, g_raw, g_stored, &st));
    CHECK(io.writes == 0);

    free(io.disk);
    free(io.restored);
    free(io.stream);
}

int main(void) {
    g_raw = malloc(OXC_SEGMENT_RAW_MAX);
    g_back = malloc(OXC_SEGMENT_RAW_MAX);
    g_stored = malloc(OXC_SEGMENT_STORED_MAX);
    if (!g_raw || !g_back || !g_stored) {
        fprintf(stderr, "out of memory\n");
        return 2;
    }
    test_sha256();
    test_lz4();
    test_segment();
    test_sync_diff();
    test_block_record();
    test_streamer();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
