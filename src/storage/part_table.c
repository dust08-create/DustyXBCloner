/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "part_table.h"
#include "../util/mem.h"

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

bool dxb_parse_xbox_parttable(const uint8_t sector0[512], oxos_handoff_block_t *out) {
    if (sector0 == NULL || out == NULL) {
        return false;
    }
    if (dxb_memcmp(sector0, XBOX_PARTINFO_MAGIC, XBOX_PARTINFO_MAGIC_LEN) != 0) {
        return false;
    }

    for (uint32_t i = 0; i < XBOX_PARTINFO_COUNT; i++) {
        uint32_t part_idx = i + 1u; /* Entry 0 = Partition1 (E:), ..., Entry 13 = Partition14 (N:) */
        if (part_idx >= OXOS_MAX_PARTITIONS) {
            break;
        }
        const uint8_t *ent = sector0 + XBOX_PARTINFO_OFF + i * 32u;
        uint32_t flags     = read_le32(ent + 16u);
        uint32_t lba_start = read_le32(ent + 20u);
        uint32_t lba_size  = read_le32(ent + 24u);

        if ((flags & XBOX_PARTFLAG_IN_USE) == 0u || lba_size == 0u) {
            continue;
        }

        oxos_partition_entry_t *pe = &out->partitions[part_idx];
        pe->partition_index = part_idx;
        if (part_idx >= 6u) {
            pe->flags |= OXOS_PART_FLAG_EXTENDED;
        }
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
            pe->starting_offset_bytes = (uint64_t)lba_start * 512ULL;
            pe->length_bytes          = (uint64_t)lba_size * 512ULL;
            pe->hidden_sectors        = lba_start;
            pe->flags                |= OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
            pe->nt_status             = 0;
            out->partition_count++;
        }
    }
    return true;
}
