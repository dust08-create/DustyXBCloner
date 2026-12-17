#ifndef DUSTYXBCLONER_FORMAT_OXB_FORMAT_H
#define DUSTYXBCLONER_FORMAT_OXB_FORMAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../boot/handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * oxb-v1 Backup Image Format (per docs/DESIGN.md Section 5)
 *
 * - Split 256 MiB .oxc volumes made of 4 MiB SHA-256-verified segments.
 * - Each 4 MiB segment covers up to 64 x 64 KiB blocks (8,192 sectors).
 * - Verify-before-write fits comfortably inside the 64 MB stock Xbox budget.
 */
#define OXC_VOLUME_MAGIC        0x3143584Fu /* "OXC1" little-endian */
#define OXC_SEGMENT_MAGIC       0x3147534Fu /* "OSG1" little-endian */
#define OXC_VOLUME_HEADER_SIZE  64u
#define OXC_SEGMENT_HEADER_SIZE 112u
#define OXC_SEGMENT_RAW_MAX     (4u * 1024u * 1024u)   /* 4 MiB */
#define OXC_BLOCK_SIZE          (64u * 1024u)          /* 64 KiB */
#define OXC_BLOCKS_PER_SEGMENT  64u
#define OXC_VOLUME_MAX_SEGMENTS 64u                    /* 256 MiB per .oxc */

/* OXC Volume Flags */
#define OXC_FLAG_LZ4            (1u << 0)
#define OXC_FLAG_FATX_SPARSE    (1u << 1)
#define OXC_FLAG_ZERO_SKIP      (1u << 2)

typedef struct {
    uint32_t magic;         /* OXC_VOLUME_MAGIC ("OXC1") */
    uint32_t version;       /* 1 */
    uint32_t part_id;       /* Partition index (0..14) */
    uint32_t vol_index;     /* 0, 1, 2, ... (.0000.oxc, .0001.oxc) */
    uint64_t start_lba;     /* Starting 512-byte LBA */
    uint64_t total_raw_len; /* Total raw bytes represented by this volume */
    uint32_t segment_count; /* Number of segments in this volume (1..64) */
    uint32_t flags;         /* OXC_FLAG_* */
    uint32_t header_crc32;  /* IEEE 802.3 CRC32 over bytes 0..63 with header_crc32=0 */
    uint8_t  reserved[20];
} oxc_volume_header_t;

typedef struct {
    uint32_t magic;             /* OXC_SEGMENT_MAGIC ("OSG1") */
    uint32_t flags;             /* Segment flags */
    uint64_t raw_lba;           /* Starting 512-byte LBA for this segment */
    uint32_t raw_len;           /* Uncompressed byte length (<= 4 MiB) */
    uint32_t stored_len;        /* Stored payload byte length */
    uint64_t block_zero_mask;   /* Bit i = 1 -> 64 KiB block i is all-zero/skipped */
    uint64_t block_raw_mask;    /* Bit i = 1 -> 64 KiB block i stored uncompressed */
    uint8_t  sha256_raw[32];    /* SHA-256 of expanded raw segment */
    uint8_t  sha256_stored[32]; /* SHA-256 of stored payload bytes */
    uint32_t header_crc32;      /* IEEE 802.3 CRC32 with header_crc32=0 */
    uint32_t reserved0;
} oxc_segment_header_t;

_Static_assert(sizeof(oxc_volume_header_t) == OXC_VOLUME_HEADER_SIZE,
               "oxc_volume_header_t must be exactly 64 bytes");
_Static_assert(sizeof(oxc_segment_header_t) == OXC_SEGMENT_HEADER_SIZE,
               "oxc_segment_header_t must be exactly 112 bytes");

/* Finalize / validate OXC volume and segment headers */
void oxc_volume_header_finalize(oxc_volume_header_t *hdr);
bool oxc_volume_header_validate(const oxc_volume_header_t *hdr);
void oxc_segment_header_finalize(oxc_segment_header_t *hdr);
bool oxc_segment_header_validate(const oxc_segment_header_t *hdr);

/* Serialize /api/v1/info JSON from OXOS_HANDOFF_BLOCK into buf. Returns length written. */
size_t oxb_serialize_info_json(const oxos_handoff_block_t *handoff,
                               const char *ip_str,
                               char *out_buf,
                               size_t out_cap);

/* Serialize oxb-v1 manifest.json for a backup scope ("C", "E", "F", "G", "full"). */
size_t oxb_serialize_manifest_json(const oxos_handoff_block_t *handoff,
                                   const char *scope,
                                   bool sparse,
                                   bool lz4,
                                   char *out_buf,
                                   size_t out_cap);

/*
 * oxb-v1 incremental sync constants (docs/OXB_V1_SYNC.md).
 * Two-level hash table: a streamed per-segment SHA-256 table, then a
 * 64-entry per-block SHA-256 table only for segments that changed.
 * A flat per-block table for a 2 TB partition would be ~1 GiB; the
 * segment table for the same partition is 20 MiB and is streamed in
 * chunks, so neither side ever holds it whole in RAM.
 */
#define OXB_SYNC_BLOCK_BYTES        OXC_BLOCK_SIZE        /* 64 KiB */
#define OXB_SYNC_SEGMENT_BYTES      OXC_SEGMENT_RAW_MAX   /* 4 MiB */
#define OXB_SYNC_HASH_ALG_SHA256    1u
#define OXB_SYNC_SEGMENT_RECORD_SIZE 40u /* sha256_raw[32] + zero_mask u64le */
#define OXB_SYNC_BLOCK_TABLE_SIZE   (OXC_BLOCKS_PER_SEGMENT * 32u) /* 2048 */

/* Serialize the /api/v1/sync/descriptor JSON for a backup scope. */
size_t oxb_serialize_sync_descriptor_json(const oxos_handoff_block_t *handoff,
                                          const char *scope,
                                          char *out_buf,
                                          size_t out_cap);

/* Format 256-byte EEPROM summary (CRC32 + MAC bytes at offset 0x40..0x45) */
uint32_t oxb_eeprom_crc32(const uint8_t eeprom[OXOS_EEPROM_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_FORMAT_OXB_FORMAT_H */
