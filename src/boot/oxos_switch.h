#ifndef DUSTYXBCLONER_BOOT_OXOS_SWITCH_H
#define DUSTYXBCLONER_BOOT_OXOS_SWITCH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 64 MB & 128 MB Safe OXOS Kernel Switch (H7KRNL / H7BOOT) Primitives
 *
 * Unlike 128 MB-only loaders, DustyXBCloner explicitly accepts stock 64 MB
 * consoles by placing the staging window strictly within 16 MB .. 60 MB
 * (0x01000000 .. 0x03BFFFFF).
 */
#define OXOS_MIN_RAM_BYTES      (64u * 1024u * 1024u)
#define OXOS_KERNEL_IMAGE_BASE  0x80010000u
#define OXOS_KERNEL_MAX_BYTES   (2u * 1024u * 1024u)
#define OXOS_STAGE_WIN_LO       0x01000000u /* 16 MiB */
#define OXOS_STAGE_WIN_HI       0x03BFFFFFu /* 60 MiB - 1 (safe on 64 MB Xbox) */

/* OXOS Hand-Over Record v3 constants (matching OXOS titles/hand_over_record.h) */
#define OXOS_HO_MAGIC           0x464B584Fu /* 'OXKF' */
#define OXOS_HO_VERSION_3       3u
#define OXOS_HO_V3_BYTES        0x294u
#define OXOS_HO_TERMINATOR      0x544B584Fu /* 'OXKT' */
#define OXOS_HO_PARTS_MAGIC     0x504B584Fu /* 'OXKP' */
#define OXOS_HO_END_MAGIC       0x454B584Fu /* 'OXKE' */

typedef struct {
    uint32_t entry_va;
    uint32_t image_len;
} oxos_kernel_pe_info_t;

typedef enum {
    OXOS_SW_OK = 0,
    OXOS_SW_ERR_RAM,
    OXOS_SW_ERR_PE_HEADER,
    OXOS_SW_ERR_STAGE_RANGE,
    OXOS_SW_ERR_FB_OVERLAP
} oxos_switch_status_t;

/* Validate an embedded H7KRNL PE image targeting 0x80010000 */
oxos_switch_status_t oxos_validate_kernel_pe(const uint8_t *img, size_t len, oxos_kernel_pe_info_t *out);

/*
 * Validate that a staging block [stage_phys, stage_phys + stage_bytes) is safe
 * on a 64 MB or 128 MB console and does not collide with reserved regions,
 * kernel copy target (0x10000..), or the active framebuffer.
 */
oxos_switch_status_t oxos_validate_stage_layout(uint32_t ram_total_bytes,
                                                uint32_t stage_phys,
                                                uint32_t stage_bytes,
                                                uint32_t kernel_len,
                                                uint32_t fb_phys,
                                                uint32_t fb_bytes);

/*
 * Populate an OXOS Version 3 hand-over record (0x294 bytes) from Stage 1's
 * OXOS_HANDOFF_BLOCK so an embedded H7KRNL adopts the host partition table.
 */
bool oxos_build_handover_v3(const oxos_handoff_block_t *handoff,
                            uint32_t record_phys_addr,
                            uint8_t out_buf[OXOS_HO_V3_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_BOOT_OXOS_SWITCH_H */
