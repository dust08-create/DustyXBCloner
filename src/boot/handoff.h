#ifndef DUSTYXBCLONER_BOOT_HANDOFF_H
#define DUSTYXBCLONER_BOOT_HANDOFF_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * OXOS_HANDOFF_BLOCK ("OXBK")
 *
 * Populated during Stage 1 (Host Pre-Boot Probe) under the host Xbox BIOS
 * kernel, then preserved across the H7BOOT -> H7KRNL kernel switch in a
 * fixed physical page below 64 MB.
 */
#define OXOS_HANDOFF_MAGIC          0x4B42584Fu /* 'OXBK' little-endian */
#define OXOS_HANDOFF_VERSION        1u
#define OXOS_MAX_PARTITIONS         15u         /* Partition0 .. Partition14 */
#define OXOS_EEPROM_SIZE            256u
#define OXOS_LAUNCH_PATH_MAX        128u

/* Partition entry flags */
#define OXOS_PART_FLAG_PRESENT      (1u << 0)
#define OXOS_PART_FLAG_READABLE     (1u << 1)
#define OXOS_PART_FLAG_EXTENDED     (1u << 2)   /* Partition6+ (F/G/Cerbios) */

/* Handoff global flags */
#define OXOS_HANDOFF_FLAG_EEPROM_OK (1u << 0)
#define OXOS_HANDOFF_FLAG_RAM_128MB (1u << 1)
#define OXOS_HANDOFF_FLAG_FB_VALID  (1u << 2)

typedef struct {
    uint32_t partition_index;       /* 0..14 (0=whole disk, 1=E, 2=C, 3..5=X/Y/Z, 6=F, 7=G, 8..14=ext) */
    uint32_t flags;                 /* OXOS_PART_FLAG_* */
    uint64_t starting_offset_bytes; /* Byte offset from start of Harddisk0 */
    uint64_t length_bytes;          /* Partition length in bytes */
    uint32_t hidden_sectors;        /* HiddenSectors from PARTITION_INFORMATION */
    int32_t  nt_status;             /* Host NTSTATUS (0 = STATUS_SUCCESS) */
} oxos_partition_entry_t;

typedef struct {
    uint32_t magic;                             /* OXOS_HANDOFF_MAGIC ('OXBK') */
    uint32_t version;                           /* OXOS_HANDOFF_VERSION (1) */
    uint32_t total_size;                        /* sizeof(oxos_handoff_block_t) */
    uint32_t crc32;                             /* IEEE 802.3 CRC32 with crc32=0 */
    uint32_t flags;                             /* OXOS_HANDOFF_FLAG_* */
    uint32_t ram_total_bytes;                   /* 64 MiB or 128 MiB */
    uint16_t krnl_major;                        /* Host XboxKrnlVersion.Major */
    uint16_t krnl_minor;                        /* Host XboxKrnlVersion.Minor */
    uint16_t krnl_build;                        /* Host XboxKrnlVersion.Build */
    uint16_t krnl_qfe;                          /* Host XboxKrnlVersion.Qfe */
    uint32_t fb_phys_addr;                      /* Active NV2A framebuffer physical addr */
    uint32_t fb_width;                          /* Active framebuffer width (e.g. 640) */
    uint32_t fb_height;                         /* Active framebuffer height (e.g. 480) */
    uint32_t fb_pitch;                          /* Active framebuffer stride in bytes */
    uint32_t partition_count;                   /* Number of valid entries in partitions[] */
    uint32_t reserved0;
    char     launch_path[OXOS_LAUNCH_PATH_MAX]; /* NUL-terminated host XeImageFileName */
    oxos_partition_entry_t partitions[OXOS_MAX_PARTITIONS];
    uint8_t  eeprom[OXOS_EEPROM_SIZE];          /* Raw 256-byte SMBus 0xA8 EEPROM */
} oxos_handoff_block_t;

/* Canonical Xbox partition drive letter helper (returns '?' for unknown/raw) */
const char *oxos_partition_label(uint32_t partition_index);

/* Compute standard IEEE 802.3 CRC32 */
uint32_t oxos_crc32(const void *data, size_t len);

/* Finalize (set magic/version/total_size/crc32) and validate handoff block */
void oxos_handoff_finalize(oxos_handoff_block_t *blk);
bool oxos_handoff_validate(const oxos_handoff_block_t *blk);

/* Stage 1 host probe entry point (implemented in host_probe.c for Xbox target) */
void dxb_host_probe(oxos_handoff_block_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_BOOT_HANDOFF_H */
