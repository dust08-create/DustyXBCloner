#include "oxos_switch.h"
#include "../util/mem.h"

static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool ranges_overlap(uint32_t a_lo, uint32_t a_hi, uint32_t b_lo, uint32_t b_hi) {
    return a_lo <= b_hi && b_lo <= a_hi;
}

oxos_switch_status_t oxos_validate_kernel_pe(const uint8_t *img, size_t len, oxos_kernel_pe_info_t *out) {
    if (img == NULL || len < 0x200u || len > OXOS_KERNEL_MAX_BYTES) {
        return OXOS_SW_ERR_PE_HEADER;
    }
    if (img[0] != 'M' || img[1] != 'Z') {
        return OXOS_SW_ERR_PE_HEADER;
    }
    uint32_t nt = rd32_le(img + 0x3C);
    if (nt < 0x40u || nt > (uint32_t)len - 0x58u) {
        return OXOS_SW_ERR_PE_HEADER;
    }
    if (rd32_le(img + nt) != 0x00004550u) { /* "PE\0\0" */
        return OXOS_SW_ERR_PE_HEADER;
    }
    if (rd32_le(img + nt + 0x34u) != OXOS_KERNEL_IMAGE_BASE) {
        return OXOS_SW_ERR_PE_HEADER;
    }
    if (rd32_le(img + nt + 0x50u) != (uint32_t)len) {
        return OXOS_SW_ERR_PE_HEADER;
    }
    uint32_t ep = rd32_le(img + nt + 0x28u);
    if (ep == 0u || ep >= (uint32_t)len) {
        return OXOS_SW_ERR_PE_HEADER;
    }
    if (out != NULL) {
        out->entry_va  = OXOS_KERNEL_IMAGE_BASE + ep;
        out->image_len = (uint32_t)len;
    }
    return OXOS_SW_OK;
}

oxos_switch_status_t oxos_validate_stage_layout(uint32_t ram_total_bytes,
                                                uint32_t stage_phys,
                                                uint32_t stage_bytes,
                                                uint32_t kernel_len,
                                                uint32_t fb_phys,
                                                uint32_t fb_bytes) {
    /* Accept both 64 MB stock and 128 MB upgraded consoles */
    if (ram_total_bytes < OXOS_MIN_RAM_BYTES) {
        return OXOS_SW_ERR_RAM;
    }
    if (stage_bytes == 0u || kernel_len == 0u || kernel_len > OXOS_KERNEL_MAX_BYTES) {
        return OXOS_SW_ERR_STAGE_RANGE;
    }
    uint32_t stage_hi = stage_phys + stage_bytes - 1u;
    if (stage_hi < stage_phys || stage_phys < OXOS_STAGE_WIN_LO || stage_hi > OXOS_STAGE_WIN_HI) {
        return OXOS_SW_ERR_STAGE_RANGE;
    }

    /* Kernel target copy range at 0x10000 + reserved low/splash/top ranges */
    uint32_t krnl_lo = 0x00010000u;
    uint32_t krnl_hi = 0x00010000u + kernel_len - 1u;
    if (ranges_overlap(stage_phys, stage_hi, krnl_lo, krnl_hi)) {
        return OXOS_SW_ERR_STAGE_RANGE;
    }

    if (fb_bytes > 0u) {
        uint32_t fb_hi = fb_phys + fb_bytes - 1u;
        if (fb_hi < fb_phys ||
            ranges_overlap(fb_phys, fb_hi, krnl_lo, krnl_hi) ||
            ranges_overlap(fb_phys, fb_hi, stage_phys, stage_hi)) {
            return OXOS_SW_ERR_FB_OVERLAP;
        }
    }

    return OXOS_SW_OK;
}

bool oxos_build_handover_v3(const oxos_handoff_block_t *handoff,
                            uint32_t record_phys_addr,
                            uint8_t out_buf[OXOS_HO_V3_BYTES]) {
    if (handoff == NULL || out_buf == NULL || !oxos_handoff_validate(handoff)) {
        return false;
    }
    if (record_phys_addr < 0x00100000u ||
        record_phys_addr > (0x04000000u - OXOS_HO_V3_BYTES) ||
        (record_phys_addr & 3u) != 0u) {
        return false;
    }

    dxb_memset(out_buf, 0, OXOS_HO_V3_BYTES);

    /* Version 1 header fields (0x00..0x3B) */
    wr32_le(out_buf + 0x00u, OXOS_HO_MAGIC);
    wr32_le(out_buf + 0x04u, record_phys_addr);
    wr32_le(out_buf + 0x08u, OXOS_HO_VERSION_3);
    wr32_le(out_buf + 0x18u, handoff->fb_phys_addr);
    wr32_le(out_buf + 0x1Cu, handoff->fb_pitch * handoff->fb_height);

    /* Version 3 length + launch path (0x3C..0x147) */
    wr32_le(out_buf + 0x3Cu, OXOS_HO_V3_BYTES);
    size_t plen = dxb_strlen(handoff->launch_path);
    if (plen == 0u) {
        static const char fallback[] = "\\Device\\Harddisk0\\Partition1\\default.xbe";
        plen = dxb_strlen(fallback);
        dxb_memcpy(out_buf + 0x44u, fallback, plen);
    } else {
        if (plen >= 255u) {
            plen = 255u;
        }
        dxb_memcpy(out_buf + 0x44u, handoff->launch_path, plen);
    }
    wr32_le(out_buf + 0x40u, (uint32_t)plen);
    wr32_le(out_buf + 0x144u, OXOS_HO_TERMINATOR);

    /* Partition table (0x148..0x293): 8 entries x 40 bytes (Partition 0..7) */
    wr32_le(out_buf + 0x148u, OXOS_HO_PARTS_MAGIC);
    wr32_le(out_buf + 0x14Cu, 8u);

    for (uint32_t i = 1u; i < 8u; i++) {
        const oxos_partition_entry_t *pe = &handoff->partitions[i];
        uint8_t *slot = out_buf + 0x150u + i * 40u;
        wr32_le(slot + 0x00u, (uint32_t)pe->nt_status);
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) != 0u) {
            uint64_t start_sec = pe->starting_offset_bytes >> 9;
            uint64_t len_sec   = pe->length_bytes >> 9;
            wr32_le(slot + 0x04u, 3u); /* HOST_PART_OPENED | HOST_PART_INFO */
            wr32_le(slot + 0x08u, (uint32_t)(start_sec & 0xFFFFFFFFu));
            wr32_le(slot + 0x0Cu, (uint32_t)(start_sec >> 32));
            wr32_le(slot + 0x10u, (uint32_t)(len_sec & 0xFFFFFFFFu));
            wr32_le(slot + 0x14u, (uint32_t)(len_sec >> 32));
            wr32_le(slot + 0x20u, pe->partition_index);
        }
    }

    wr32_le(out_buf + 0x290u, OXOS_HO_END_MAGIC);
    return true;
}
