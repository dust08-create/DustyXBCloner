/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "dev_log.h"
#include "mem.h"

static char     g_log_ring[DXB_LOG_RING_SIZE];
static uint32_t g_log_total = 0u;

void dxb_log_reset(void) {
    dxb_memset(g_log_ring, 0, sizeof(g_log_ring));
    g_log_total = 0u;
}

void dxb_log_write(const char *data, size_t len) {
    if (data == NULL || len == 0u) {
        return;
    }
    for (size_t i = 0; i < len; i++) {
        g_log_ring[g_log_total % DXB_LOG_RING_SIZE] = data[i];
        g_log_total++;
    }
}

void dxb_log_puts(const char *s) {
    if (s != NULL) {
        dxb_log_write(s, dxb_strlen(s));
    }
}

void dxb_log_line(const char *s) {
    dxb_log_puts(s);
    dxb_log_write("\n", 1u);
}

void dxb_log_kv_hex(const char *prefix, uint32_t val) {
    char buf[96];
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, buf, sizeof(buf));
    dxb_sb_puts(&sb, prefix);
    dxb_sb_puts(&sb, "0x");
    dxb_sb_put_hex(&sb, val, 8);
    dxb_sb_putc(&sb, '\n');
    dxb_log_write(buf, sb.len);
}

uint32_t dxb_log_total_written(void) {
    return g_log_total;
}

size_t dxb_log_read(uint32_t offset, char *out, size_t cap) {
    if (out == NULL || cap == 0u) {
        return 0u;
    }
    uint32_t avail = (g_log_total < DXB_LOG_RING_SIZE) ? g_log_total : DXB_LOG_RING_SIZE;
    if (offset >= avail) {
        return 0u;
    }
    uint32_t start_abs = g_log_total - avail + offset;
    uint32_t count = avail - offset;
    if (count > cap) {
        count = (uint32_t)cap;
    }
    for (uint32_t i = 0; i < count; i++) {
        out[i] = g_log_ring[(start_abs + i) % DXB_LOG_RING_SIZE];
    }
    return (size_t)count;
}
