#include "oxb_format.h"
#include "../util/mem.h"

uint32_t oxos_crc32(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

const char *oxos_partition_label(uint32_t partition_index) {
    switch (partition_index) {
        case 0: return "RAW";
        case 1: return "E:";
        case 2: return "C:";
        case 3: return "X:";
        case 4: return "Y:";
        case 5: return "Z:";
        case 6: return "F:";
        case 7: return "G:";
        case 8: return "H:";
        case 9: return "I:";
        case 10: return "J:";
        case 11: return "K:";
        case 12: return "L:";
        case 13: return "M:";
        case 14: return "N:";
        default: return "?";
    }
}

void oxos_handoff_finalize(oxos_handoff_block_t *blk) {
    blk->magic      = OXOS_HANDOFF_MAGIC;
    blk->version    = OXOS_HANDOFF_VERSION;
    blk->total_size = (uint32_t)sizeof(oxos_handoff_block_t);
    blk->crc32      = 0u;
    blk->crc32      = oxos_crc32(blk, sizeof(*blk));
}

bool oxos_handoff_validate(const oxos_handoff_block_t *blk) {
    if (blk == NULL) {
        return false;
    }
    if (blk->magic != OXOS_HANDOFF_MAGIC ||
        blk->version != OXOS_HANDOFF_VERSION ||
        blk->total_size != (uint32_t)sizeof(oxos_handoff_block_t) ||
        blk->partition_count > OXOS_MAX_PARTITIONS) {
        return false;
    }
    oxos_handoff_block_t copy;
    dxb_memcpy(&copy, blk, sizeof(copy));
    copy.crc32 = 0u;
    return oxos_crc32(&copy, sizeof(copy)) == blk->crc32;
}

void oxc_volume_header_finalize(oxc_volume_header_t *hdr) {
    hdr->magic        = OXC_VOLUME_MAGIC;
    hdr->version      = 1u;
    hdr->header_crc32 = 0u;
    hdr->header_crc32 = oxos_crc32(hdr, sizeof(*hdr));
}

bool oxc_volume_header_validate(const oxc_volume_header_t *hdr) {
    if (hdr == NULL) {
        return false;
    }
    if (hdr->magic != OXC_VOLUME_MAGIC ||
        hdr->version != 1u ||
        hdr->segment_count == 0u ||
        hdr->segment_count > OXC_VOLUME_MAX_SEGMENTS) {
        return false;
    }
    oxc_volume_header_t copy;
    dxb_memcpy(&copy, hdr, sizeof(copy));
    copy.header_crc32 = 0u;
    return oxos_crc32(&copy, sizeof(copy)) == hdr->header_crc32;
}

void oxc_segment_header_finalize(oxc_segment_header_t *hdr) {
    hdr->magic        = OXC_SEGMENT_MAGIC;
    hdr->header_crc32 = 0u;
    hdr->header_crc32 = oxos_crc32(hdr, sizeof(*hdr));
}

bool oxc_segment_header_validate(const oxc_segment_header_t *hdr) {
    if (hdr == NULL) {
        return false;
    }
    if (hdr->magic != OXC_SEGMENT_MAGIC ||
        hdr->raw_len == 0u ||
        hdr->raw_len > OXC_SEGMENT_RAW_MAX) {
        return false;
    }
    oxc_segment_header_t copy;
    dxb_memcpy(&copy, hdr, sizeof(copy));
    copy.header_crc32 = 0u;
    return oxos_crc32(&copy, sizeof(copy)) == hdr->header_crc32;
}

uint32_t oxb_eeprom_crc32(const uint8_t eeprom[OXOS_EEPROM_SIZE]) {
    return oxos_crc32(eeprom, OXOS_EEPROM_SIZE);
}

size_t oxb_serialize_info_json(const oxos_handoff_block_t *handoff,
                               const char *ip_str,
                               char *out_buf,
                               size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    if (handoff == NULL) {
        dxb_sb_puts(&sb, "{\"error\":\"no_handoff\"}");
        return sb.len;
    }

    dxb_sb_puts(&sb, "{\"app\":\"DustyXBCloner\",\"version\":\"0.1.0-slice1\",");
    dxb_sb_puts(&sb, "\"handoff_valid\":");
    dxb_sb_puts(&sb, oxos_handoff_validate(handoff) ? "true" : "false");
    dxb_sb_puts(&sb, ",\"ip\":\"");
    dxb_sb_put_json_escaped(&sb, ip_str != NULL ? ip_str : "0.0.0.0");
    dxb_sb_puts(&sb, "\",\"ram_mb\":");
    dxb_sb_put_u64(&sb, (uint64_t)(handoff->ram_total_bytes / (1024u * 1024u)));
    dxb_sb_puts(&sb, ",\"kernel_version\":\"");
    dxb_sb_put_u64(&sb, handoff->krnl_major);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_minor);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_build);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_qfe);
    dxb_sb_puts(&sb, "\",\"launch_path\":\"");
    dxb_sb_put_json_escaped(&sb, handoff->launch_path);
    dxb_sb_puts(&sb, "\",\"eeprom_ok\":");
    dxb_sb_puts(&sb, (handoff->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) ? "true" : "false");
    dxb_sb_puts(&sb, ",\"eeprom_crc32\":\"0x");
    dxb_sb_put_hex(&sb, oxb_eeprom_crc32(handoff->eeprom), 8);
    dxb_sb_puts(&sb, "\",\"restore_unlocked\":false,\"partitions\":[");

    bool first = true;
    for (uint32_t i = 0; i < OXOS_MAX_PARTITIONS; i++) {
        const oxos_partition_entry_t *pe = &handoff->partitions[i];
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
            continue;
        }
        if (!first) {
            dxb_sb_putc(&sb, ',');
        }
        first = false;
        dxb_sb_puts(&sb, "{\"index\":");
        dxb_sb_put_u64(&sb, pe->partition_index);
        dxb_sb_puts(&sb, ",\"label\":\"");
        dxb_sb_puts(&sb, oxos_partition_label(pe->partition_index));
        dxb_sb_puts(&sb, "\",\"offset_bytes\":");
        dxb_sb_put_u64(&sb, pe->starting_offset_bytes);
        dxb_sb_puts(&sb, ",\"length_bytes\":");
        dxb_sb_put_u64(&sb, pe->length_bytes);
        dxb_sb_puts(&sb, ",\"hidden_sectors\":");
        dxb_sb_put_u64(&sb, pe->hidden_sectors);
        dxb_sb_puts(&sb, ",\"extended\":");
        dxb_sb_puts(&sb, (pe->flags & OXOS_PART_FLAG_EXTENDED) ? "true" : "false");
        dxb_sb_putc(&sb, '}');
    }

    dxb_sb_puts(&sb, "]}");
    return sb.len;
}

size_t oxb_serialize_manifest_json(const oxos_handoff_block_t *handoff,
                                   const char *scope,
                                   bool sparse,
                                   bool lz4,
                                   char *out_buf,
                                   size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    if (handoff == NULL) {
        dxb_sb_puts(&sb, "{\"error\":\"no_handoff\"}");
        return sb.len;
    }

    dxb_sb_puts(&sb, "{\"format\":\"oxb-v1\",\"scope\":\"");
    dxb_sb_put_json_escaped(&sb, scope != NULL ? scope : "C");
    dxb_sb_puts(&sb, "\",\"segment_bytes\":");
    dxb_sb_put_u64(&sb, OXC_SEGMENT_RAW_MAX);
    dxb_sb_puts(&sb, ",\"volume_max_bytes\":");
    dxb_sb_put_u64(&sb, (uint64_t)OXC_SEGMENT_RAW_MAX * (uint64_t)OXC_VOLUME_MAX_SEGMENTS);
    dxb_sb_puts(&sb, ",\"sparse\":");
    dxb_sb_puts(&sb, sparse ? "true" : "false");
    dxb_sb_puts(&sb, ",\"lz4\":");
    dxb_sb_puts(&sb, lz4 ? "true" : "false");
    dxb_sb_puts(&sb, ",\"ram_mb\":");
    dxb_sb_put_u64(&sb, (uint64_t)(handoff->ram_total_bytes / (1024u * 1024u)));
    dxb_sb_puts(&sb, ",\"eeprom_crc32\":\"0x");
    dxb_sb_put_hex(&sb, oxb_eeprom_crc32(handoff->eeprom), 8);
    /* Slice 2 incremental-sync descriptor (docs/OXB_V1_SYNC.md). The
     * manifest is the commit point: it is written/uploaded last, after
     * every volume and the segment table it references. */
    dxb_sb_puts(&sb, "\",\"sync\":{\"version\":1,\"hash_alg\":\"sha256\","
                     "\"block_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_BLOCK_BYTES);
    dxb_sb_puts(&sb, ",\"blocks_per_segment\":");
    dxb_sb_put_u64(&sb, OXC_BLOCKS_PER_SEGMENT);
    dxb_sb_puts(&sb, ",\"segment_record_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_SEGMENT_RECORD_SIZE);
    dxb_sb_puts(&sb, ",\"segment_table_file\":\"sync-segments.bin\","
                     "\"block_table_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_BLOCK_TABLE_SIZE);
    dxb_sb_puts(&sb, ",\"compression\":\"lz4-block\","
                     "\"sparse_zero_skip\":true}");
    dxb_sb_puts(&sb, ",\"partitions\":[");

    bool first = true;
    for (uint32_t i = 0; i < OXOS_MAX_PARTITIONS; i++) {
        const oxos_partition_entry_t *pe = &handoff->partitions[i];
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
            continue;
        }
        bool include = false;
        if (scope == NULL || dxb_strcmp(scope, "full") == 0) {
            include = (pe->partition_index > 0u);
        } else {
            const char *lbl = oxos_partition_label(pe->partition_index);
            if (lbl[0] == scope[0]) {
                include = true;
            }
        }
        if (!include) {
            continue;
        }
        if (!first) {
            dxb_sb_putc(&sb, ',');
        }
        first = false;
        uint64_t segs = (pe->length_bytes + OXC_SEGMENT_RAW_MAX - 1u) / OXC_SEGMENT_RAW_MAX;
        uint64_t vols = (segs + OXC_VOLUME_MAX_SEGMENTS - 1u) / OXC_VOLUME_MAX_SEGMENTS;
        dxb_sb_puts(&sb, "{\"index\":");
        dxb_sb_put_u64(&sb, pe->partition_index);
        dxb_sb_puts(&sb, ",\"label\":\"");
        dxb_sb_puts(&sb, oxos_partition_label(pe->partition_index));
        dxb_sb_puts(&sb, "\",\"length_bytes\":");
        dxb_sb_put_u64(&sb, pe->length_bytes);
        dxb_sb_puts(&sb, ",\"segments\":");
        dxb_sb_put_u64(&sb, segs);
        dxb_sb_puts(&sb, ",\"volumes\":");
        dxb_sb_put_u64(&sb, vols);
        dxb_sb_putc(&sb, '}');
    }

    dxb_sb_puts(&sb, "]}");
    return sb.len;
}

size_t oxb_serialize_sync_descriptor_json(const oxos_handoff_block_t *handoff,
                                          const char *scope,
                                          char *out_buf,
                                          size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);
    if (handoff == NULL) {
        dxb_sb_puts(&sb, "{\"error\":\"no_handoff\"}");
        return sb.len;
    }
    dxb_sb_puts(&sb, "{\"format\":\"oxb-v1\",\"sync_version\":1,"
                     "\"hash_alg\":\"sha256\",\"scope\":\"");
    dxb_sb_put_json_escaped(&sb, scope != NULL ? scope : "C");
    dxb_sb_puts(&sb, "\",\"block_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_BLOCK_BYTES);
    dxb_sb_puts(&sb, ",\"segment_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_SEGMENT_BYTES);
    dxb_sb_puts(&sb, ",\"blocks_per_segment\":");
    dxb_sb_put_u64(&sb, OXC_BLOCKS_PER_SEGMENT);
    dxb_sb_puts(&sb, ",\"segment_record_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_SEGMENT_RECORD_SIZE);
    dxb_sb_puts(&sb, ",\"block_table_bytes\":");
    dxb_sb_put_u64(&sb, OXB_SYNC_BLOCK_TABLE_SIZE);
    dxb_sb_puts(&sb, ",\"compression\":\"lz4-block\","
                     "\"sparse_zero_skip\":true,"
                     "\"endpoints\":{"
                     "\"descriptor\":\"/api/v1/sync/descriptor\","
                     "\"segment_table\":\"/api/v1/sync/segments\","
                     "\"block_table\":\"/api/v1/sync/blocks\","
                     "\"block\":\"/api/v1/sync/block\"},"
                     "\"partitions\":[");
    bool first = true;
    for (uint32_t i = 0; i < OXOS_MAX_PARTITIONS; i++) {
        const oxos_partition_entry_t *pe = &handoff->partitions[i];
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
            continue;
        }
        bool include = false;
        if (scope == NULL || dxb_strcmp(scope, "full") == 0) {
            include = (pe->partition_index > 0u);
        } else {
            const char *lbl = oxos_partition_label(pe->partition_index);
            if (lbl[0] == scope[0]) {
                include = true;
            }
        }
        if (!include) {
            continue;
        }
        if (!first) {
            dxb_sb_putc(&sb, ',');
        }
        first = false;
        uint64_t segs = (pe->length_bytes + OXC_SEGMENT_RAW_MAX - 1u) /
                        OXC_SEGMENT_RAW_MAX;
        dxb_sb_puts(&sb, "{\"index\":");
        dxb_sb_put_u64(&sb, pe->partition_index);
        dxb_sb_puts(&sb, ",\"label\":\"");
        dxb_sb_puts(&sb, oxos_partition_label(pe->partition_index));
        dxb_sb_puts(&sb, "\",\"length_bytes\":");
        dxb_sb_put_u64(&sb, pe->length_bytes);
        dxb_sb_puts(&sb, ",\"segments\":");
        dxb_sb_put_u64(&sb, segs);
        dxb_sb_puts(&sb, ",\"segment_table_bytes\":");
        dxb_sb_put_u64(&sb, segs * OXB_SYNC_SEGMENT_RECORD_SIZE);
        dxb_sb_putc(&sb, '}');
    }
    dxb_sb_puts(&sb, "]}");
    return sb.len;
}

