/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef DUSTYXBCLONER_STORAGE_PART_TABLE_H
#define DUSTYXBCLONER_STORAGE_PART_TABLE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../boot/handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standard Original Xbox LBA48 / Cerbios / XBPartitioner on-disk partition
 * table stored in sector 0 of \Device\Harddisk0\Partition0.
 *
 * Magic: "****PARTINFO****" (16 bytes at offset 0x00)
 * Entries: 14 x 32-byte entries starting at offset 0x30 (Partition1..Partition14).
 */
#define XBOX_PARTINFO_MAGIC     "****PARTINFO****"
#define XBOX_PARTINFO_MAGIC_LEN 16u
#define XBOX_PARTINFO_OFF       0x30u
#define XBOX_PARTINFO_COUNT     14u
#define XBOX_PARTFLAG_IN_USE    0x80000000u

/*
 * Parse a 512-byte sector 0 buffer for the Xbox LBA48/Cerbios partition table.
 * For any in-use entry (Partition1..Partition14) that is not yet marked PRESENT
 * in `out`, populates its starting_offset_bytes, length_bytes, and flags.
 *
 * Returns true if the "****PARTINFO****" magic was present, false otherwise.
 */
bool dxb_parse_xbox_parttable(const uint8_t sector0[512], oxos_handoff_block_t *out);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_STORAGE_PART_TABLE_H */
