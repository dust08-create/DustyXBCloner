/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef DUSTYXBCLONER_UTIL_DEV_LOG_H
#define DUSTYXBCLONER_UTIL_DEV_LOG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DXB_LOG_RING_SIZE 4096u

void     dxb_log_reset(void);
void     dxb_log_write(const char *data, size_t len);
void     dxb_log_puts(const char *s);
void     dxb_log_line(const char *s);
void     dxb_log_kv_hex(const char *prefix, uint32_t val);
uint32_t dxb_log_total_written(void);

/*
 * Copy up to `cap` bytes from the ring buffer starting at byte offset `from_tail_offset`
 * relative to the oldest retained byte (0 = oldest retained byte in the ring).
 * Returns number of bytes copied (not NUL-terminated unless caller adds it).
 */
size_t   dxb_log_read(uint32_t offset, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_UTIL_DEV_LOG_H */
