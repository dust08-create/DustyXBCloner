/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef DUSTYXBCLONER_DEV_DEV_CTL_H
#define DUSTYXBCLONER_DEV_DEV_CTL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "../boot/handoff.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DXB_DEV_UDP_PORT        7722u
#define DXB_DEV_MAGIC_0         'D'
#define DXB_DEV_MAGIC_1         'X'
#define DXB_DEV_MAGIC_2         'B'
#define DXB_DEV_MAGIC_3         'C'
#define DXB_DEV_HDR_LEN         8u
#define DXB_DEV_CHUNK_MAX       1024u

#define DXB_DEV_CMD_PING        0x01u
#define DXB_DEV_CMD_STATUS      0x02u
#define DXB_DEV_CMD_LOGS        0x03u
#define DXB_DEV_CMD_PUT_BEGIN   0x10u
#define DXB_DEV_CMD_PUT_CHUNK   0x11u
#define DXB_DEV_CMD_PUT_END     0x12u
#define DXB_DEV_CMD_RELAUNCH    0x20u

#define DXB_DEV_ST_OK           0x00u
#define DXB_DEV_ST_BAD_REQ      0x01u
#define DXB_DEV_ST_IO_ERR       0x02u
#define DXB_DEV_ST_BAD_STATE    0x03u
#define DXB_DEV_ST_CRC_ERR      0x04u
#define DXB_DEV_ST_BAD_MAGIC    0x05u

typedef struct {
    int32_t (*file_create)(const char *nt_path, void **out_handle);
    int32_t (*file_write)(void *handle, uint32_t offset, const uint8_t *data, uint32_t len, uint32_t *out_written);
    void    (*file_close)(void *handle);
    void    (*relaunch)(const char *launch_spec);
    uint32_t (*now_ms)(void);
} dxb_dev_ops_t;

void     dxb_dev_init(const oxos_handoff_block_t *handoff,
                      const char *(*get_ip_fn)(void),
                      uint32_t (*now_ms_fn)(void),
                      const dxb_dev_ops_t *ops_override);

/*
 * OXOS network stack AnswerQuery callback for UDP port 7722.
 * Returns response byte count written to `answer` (0 = ignore packet).
 */
uint32_t dxb_dev_handle_udp(const uint8_t *query, uint32_t len,
                            uint8_t *answer, uint32_t cap);

/*
 * Poll pending delayed relaunch. Returns true if relaunch was triggered
 * (caller should stop NVNet DMA before relaunching; on real Xbox relaunch
 * does not return).
 */
bool     dxb_dev_poll(uint32_t now_ms, void (*pre_relaunch_hook)(void));

/* Helper: derive NT path and LaunchDataPage spec ("<dir>;cloner_dev.xbe") */
void     dxb_dev_build_paths(const char *launch_path,
                             char *out_file_path, size_t file_cap,
                             char *out_launch_spec, size_t spec_cap);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_DEV_DEV_CTL_H */
