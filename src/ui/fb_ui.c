#include "fb_ui.h"
#include "font8x8.h"
#include "../format/oxb_format.h"
#include "../util/mem.h"

#define COL_BG          0xFF0E141Bu
#define COL_PANEL       0xFF16212Du
#define COL_HEADER      0xFF107C10u /* Xbox Green */
#define COL_TEXT        0xFFE6EDF3u
#define COL_MUTED       0xFF8B949Eu
#define COL_OK          0xFF3FB950u
#define COL_WARN        0xFFD29922u

void dxb_fb_init(dxb_fb_t *fb, uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch_bytes) {
    fb->pixels       = (volatile uint32_t *)pixels;
    fb->width        = width;
    fb->height       = height;
    fb->pitch_pixels = pitch_bytes / 4u;
}

void dxb_fb_clear(dxb_fb_t *fb, uint32_t argb) {
    if (fb->pixels == NULL) {
        return;
    }
    for (uint32_t y = 0; y < fb->height; y++) {
        volatile uint32_t *row = fb->pixels + (size_t)y * fb->pitch_pixels;
        for (uint32_t x = 0; x < fb->width; x++) {
            row[x] = argb;
        }
    }
}

void dxb_fb_rect(dxb_fb_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb) {
    if (fb->pixels == NULL || x >= fb->width || y >= fb->height) {
        return;
    }
    if (x + w > fb->width) {
        w = fb->width - x;
    }
    if (y + h > fb->height) {
        h = fb->height - y;
    }
    for (uint32_t ry = 0; ry < h; ry++) {
        volatile uint32_t *row = fb->pixels + (size_t)(y + ry) * fb->pitch_pixels + x;
        for (uint32_t rx = 0; rx < w; rx++) {
            row[rx] = argb;
        }
    }
}

static void draw_glyph(dxb_fb_t *fb, uint32_t x, uint32_t y, char ch, uint32_t fg, uint32_t bg, uint32_t scale) {
    if (ch < 0x20 || ch > 0x7E) {
        ch = '?';
    }
    const uint8_t *glyph = dxb_font8x8[(uint8_t)ch - 0x20u];
    for (uint32_t row = 0; row < 8u; row++) {
        uint8_t bits = glyph[row];
        for (uint32_t col = 0; col < 8u; col++) {
            uint32_t color = (bits & (0x80u >> col)) ? fg : bg;
            dxb_fb_rect(fb, x + col * scale, y + row * scale, scale, scale, color);
        }
    }
}

void dxb_fb_draw_text(dxb_fb_t *fb, uint32_t x, uint32_t y, const char *text, uint32_t fg, uint32_t bg, uint32_t scale) {
    if (fb->pixels == NULL || text == NULL) {
        return;
    }
    if (scale == 0u) {
        scale = 1u;
    }
    uint32_t cx = x;
    while (*text != '\0') {
        if (*text == '\n') {
            cx = x;
            y += 10u * scale;
        } else {
            if (cx + 8u * scale <= fb->width) {
                draw_glyph(fb, cx, y, *text, fg, bg, scale);
            }
            cx += 8u * scale;
        }
        text++;
    }
}

bool dxb_fb_draw_qr(dxb_fb_t *fb, const dxb_qr_t *qr, uint32_t x, uint32_t y,
                    uint32_t scale, uint32_t fg, uint32_t bg) {
    if (fb == NULL || fb->pixels == NULL || qr == NULL || qr->size == 0u ||
        scale == 0u) {
        return false;
    }
    uint32_t span = ((uint32_t)qr->size + 8u) * scale; /* + quiet zone */
    if (x > fb->width || y > fb->height || span > fb->width - x ||
        span > fb->height - y) {
        return false;
    }
    dxb_fb_rect(fb, x, y, span, span, bg);
    for (int my = 0; my < (int)qr->size; my++) {
        for (int mx = 0; mx < (int)qr->size; mx++) {
            if (dxb_qr_module(qr, mx, my)) {
                dxb_fb_rect(fb, x + ((uint32_t)mx + 4u) * scale,
                            y + ((uint32_t)my + 4u) * scale, scale, scale, fg);
            }
        }
    }
    return true;
}

bool dxb_ui_render_gdrive_auth(dxb_fb_t *fb, const char *user_code,
                               const char *verification_url) {
    if (fb == NULL || fb->pixels == NULL || user_code == NULL ||
        user_code[0] == '\0') {
        return false;
    }
    const char *url = (verification_url != NULL && verification_url[0] != '\0')
                          ? verification_url
                          : "https://www.google.com/device";
    /* Payload: url, plus "?user_code=..." unless already present. */
    char payload[DXB_QR_MAX_PAYLOAD + 1u];
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, payload, sizeof(payload));
    dxb_sb_puts(&sb, url);
    bool has_code = false;
    for (size_t i = 0u; url[i] != '\0'; i++) {
        if (url[i] == '?') {
            has_code = true;
        }
    }
    if (!has_code) {
        dxb_sb_puts(&sb, "?user_code=");
        dxb_sb_puts(&sb, user_code);
    }
    if (sb.truncated) {
        return false;
    }
    dxb_qr_t qr;
    if (dxb_qr_encode_text(payload, &qr) == 0u) {
        return false;
    }

    dxb_fb_clear(fb, COL_BG);
    dxb_fb_rect(fb, 0, 0, fb->width, 48, COL_HEADER);
    dxb_fb_draw_text(fb, 20, 16, "Sign in with Google Drive", COL_TEXT,
                     COL_HEADER, 2);

    /* Largest integer scale that fits under the banner, at least 4
     * on the 640x480 target (version 3: 37 modules incl. quiet zone,
     * scale 8 = 296 px). */
    uint32_t modules = (uint32_t)qr.size + 8u;
    uint32_t avail_h = fb->height > 96u ? fb->height - 96u : fb->height;
    uint32_t scale = avail_h / modules;
    if (scale > 10u) {
        scale = 10u;
    }
    if (scale == 0u) {
        scale = 1u;
    }
    uint32_t qr_x = 24u;
    uint32_t qr_y = 72u;
    if (!dxb_fb_draw_qr(fb, &qr, qr_x, qr_y, scale, 0xFF000000u, 0xFFFFFFFFu)) {
        return false;
    }

    uint32_t text_x = qr_x + modules * scale + 24u;
    if (text_x + 160u > fb->width) {
        text_x = 24u; /* narrow framebuffer: text under the code */
    }
    uint32_t text_y = (text_x == 24u) ? qr_y + modules * scale + 16u : 96u;
    dxb_fb_draw_text(fb, text_x, text_y, "Scan the QR code, or go to",
                     COL_TEXT, COL_BG, 1);
    dxb_fb_draw_text(fb, text_x, text_y + 18u, url, COL_OK, COL_BG, 1);
    dxb_fb_draw_text(fb, text_x, text_y + 44u, "and enter this code:",
                     COL_TEXT, COL_BG, 1);
    dxb_fb_draw_text(fb, text_x, text_y + 66u, user_code, COL_TEXT, COL_BG, 3);
    dxb_fb_draw_text(fb, text_x, text_y + 110u,
                     "Waiting for approval...", COL_MUTED, COL_BG, 1);
    return true;
}

void dxb_ui_render_gdrive_progress(dxb_fb_t *fb,
                                   const char *state_label,
                                   const char *part_label,
                                   uint64_t bytes_done,
                                   uint64_t bytes_total,
                                   uint32_t mb_per_sec_x100,
                                   uint64_t blocks_uploaded,
                                   uint64_t blocks_deduped,
                                   uint64_t blocks_zero) {
    if (fb == NULL || fb->pixels == NULL) {
        return;
    }
    char line[128];
    dxb_strbuf_t sb;

    dxb_fb_clear(fb, COL_BG);
    dxb_fb_rect(fb, 0, 0, fb->width, 48, COL_HEADER);
    dxb_fb_draw_text(fb, 20, 16, "Google Drive Backup", COL_TEXT, COL_HEADER, 2);

    dxb_fb_rect(fb, 20, 72, fb->width - 40, 220, COL_PANEL);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "Status: ");
    dxb_sb_puts(&sb, state_label != NULL ? state_label : "BACKING UP");
    dxb_sb_puts(&sb, "   Partition: ");
    dxb_sb_puts(&sb, part_label != NULL ? part_label : "?");
    dxb_fb_draw_text(fb, 36, 92, line, COL_OK, COL_PANEL, 2);

    uint32_t pct = 0u;
    if (bytes_total > 0u) {
        if (bytes_done >= bytes_total) {
            pct = 100u;
        } else {
            uint64_t d = bytes_done;
            uint64_t t = bytes_total;
            while (t > 0x00FFFFFFULL) {
                d >>= 1;
                t >>= 1;
            }
            if (t > 0u) {
                pct = ((uint32_t)d * 100u) / (uint32_t)t;
            }
        }
    }

    /* Progress bar */
    uint32_t bar_x = 36u;
    uint32_t bar_y = 136u;
    uint32_t bar_w = fb->width > 72u ? fb->width - 72u : 200u;
    uint32_t bar_h = 28u;
    dxb_fb_rect(fb, bar_x, bar_y, bar_w, bar_h, COL_BG);
    uint32_t fill_w = (bar_w * pct) / 100u;
    if (fill_w > 0u) {
        dxb_fb_rect(fb, bar_x, bar_y, fill_w, bar_h, COL_OK);
    }

    /* Throughput readout in MB/s */
    uint32_t whole = mb_per_sec_x100 / 100u;
    uint32_t frac  = mb_per_sec_x100 % 100u;
    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "Speed: ");
    dxb_sb_put_u64(&sb, whole);
    dxb_sb_putc(&sb, '.');
    dxb_sb_putc(&sb, (char)('0' + (frac / 10u)));
    dxb_sb_putc(&sb, (char)('0' + (frac % 10u)));
    dxb_sb_puts(&sb, " MB/s   Progress: ");
    dxb_sb_put_u64(&sb, pct);
    dxb_sb_putc(&sb, '%');
    dxb_fb_draw_text(fb, 36, 182, line, COL_TEXT, COL_PANEL, 2);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "Transferred: ");
    dxb_sb_put_u64(&sb, bytes_done >> 20);
    dxb_sb_puts(&sb, " / ");
    dxb_sb_put_u64(&sb, bytes_total >> 20);
    dxb_sb_puts(&sb, " MiB");
    dxb_fb_draw_text(fb, 36, 218, line, COL_MUTED, COL_PANEL, 1);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "Blocks  Uploaded: ");
    dxb_sb_put_u64(&sb, blocks_uploaded);
    dxb_sb_puts(&sb, "  Deduped: ");
    dxb_sb_put_u64(&sb, blocks_deduped);
    dxb_sb_puts(&sb, "  Zero: ");
    dxb_sb_put_u64(&sb, blocks_zero);
    dxb_fb_draw_text(fb, 36, 240, line, COL_MUTED, COL_PANEL, 1);
}

void dxb_ui_render_status(dxb_fb_t *fb,
                          const oxos_handoff_block_t *handoff,
                          const char *net_status,
                          const char *ip_str) {
    char line[128];
    dxb_strbuf_t sb;

    dxb_fb_clear(fb, COL_BG);

    /* Top title banner */
    dxb_fb_rect(fb, 0, 0, fb->width, 48, COL_HEADER);
#if defined(CLONER_DEV) && CLONER_DEV
    dxb_fb_draw_text(fb, 20, 16, "DustyXBCloner v0.1.4 [DEV :7722]", COL_TEXT, COL_HEADER, 2);
#else
    dxb_fb_draw_text(fb, 20, 16, "DustyXBCloner v0.1.4", COL_TEXT, COL_HEADER, 2);
#endif

    /* Console & Handoff Info Panel */
    dxb_fb_rect(fb, 20, 64, fb->width - 40, 108, COL_PANEL);
    dxb_fb_draw_text(fb, 32, 74, "SYSTEM & OXOS HANDOFF", COL_OK, COL_PANEL, 1);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "RAM: ");
    dxb_sb_put_u64(&sb, handoff->ram_total_bytes / (1024u * 1024u));
    dxb_sb_puts(&sb, " MB   Host Kernel: ");
    dxb_sb_put_u64(&sb, handoff->krnl_major);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_minor);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_build);
    dxb_sb_putc(&sb, '.');
    dxb_sb_put_u64(&sb, handoff->krnl_qfe);
    dxb_fb_draw_text(fb, 32, 94, line, COL_TEXT, COL_PANEL, 1);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "EEPROM (SMBus 0xA8): ");
    dxb_sb_puts(&sb, (handoff->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) ? "OK  CRC32=0x" : "UNAVAILABLE  CRC32=0x");
    dxb_sb_put_hex(&sb, oxb_eeprom_crc32(handoff->eeprom), 8);
    dxb_fb_draw_text(fb, 32, 112, line,
                     (handoff->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) ? COL_OK : COL_WARN,
                     COL_PANEL, 1);

    dxb_sb_init(&sb, line, sizeof(line));
    dxb_sb_puts(&sb, "Web UI (:80): http://");
    dxb_sb_puts(&sb, ip_str != NULL ? ip_str : "0.0.0.0");
    dxb_sb_puts(&sb, "/  [");
    dxb_sb_puts(&sb, net_status != NULL ? net_status : "INIT");
    dxb_sb_putc(&sb, ']');
    dxb_fb_draw_text(fb, 32, 130, line, COL_TEXT, COL_PANEL, 1);

    dxb_fb_draw_text(fb, 32, 148,
                     "mDNS: http://dustyxbcloner.local/   (GDrive: BearSSL TLS 1.2)",
                     COL_MUTED, COL_PANEL, 1);

    /* Partition Table Panel */
    dxb_fb_rect(fb, 20, 188, fb->width - 40, 268, COL_PANEL);
    dxb_fb_draw_text(fb, 32, 198, "DETECTED PARTITIONS (HOST IOCTL PROBE)", COL_OK, COL_PANEL, 1);

    uint32_t y = 218;
    uint32_t shown = 0;
    for (uint32_t i = 0; i < OXOS_MAX_PARTITIONS && y < 440; i++) {
        const oxos_partition_entry_t *pe = &handoff->partitions[i];
        if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
            continue;
        }
        dxb_sb_init(&sb, line, sizeof(line));
        dxb_sb_puts(&sb, "Part");
        dxb_sb_put_u64(&sb, pe->partition_index);
        dxb_sb_puts(&sb, " (");
        dxb_sb_puts(&sb, oxos_partition_label(pe->partition_index));
        dxb_sb_puts(&sb, ")  Size: ");
        dxb_sb_put_u64(&sb, pe->length_bytes / (1024u * 1024u));
        dxb_sb_puts(&sb, " MiB  Offset: ");
        dxb_sb_put_u64(&sb, pe->starting_offset_bytes / (1024u * 1024u));
        dxb_sb_puts(&sb, " MiB");
        dxb_fb_draw_text(fb, 32, y, line, COL_TEXT, COL_PANEL, 1);
        y += 16u;
        shown++;
    }
    if (shown == 0u) {
        dxb_fb_draw_text(fb, 32, 224, "No partitions reported by host kernel.", COL_WARN, COL_PANEL, 1);
        dxb_sb_init(&sb, line, sizeof(line));
        dxb_sb_puts(&sb, "Diag NTSTATUS: P0=0x");
        dxb_sb_put_hex(&sb, (uint32_t)handoff->partitions[0].nt_status, 8);
        dxb_sb_puts(&sb, " P1=0x");
        dxb_sb_put_hex(&sb, (uint32_t)handoff->partitions[1].nt_status, 8);
        dxb_sb_puts(&sb, " P2=0x");
        dxb_sb_put_hex(&sb, (uint32_t)handoff->partitions[2].nt_status, 8);
        dxb_fb_draw_text(fb, 32, 244, line, COL_MUTED, COL_PANEL, 1);
    }
}
