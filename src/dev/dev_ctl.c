/*
 * Copyright (C) 2026 DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "dev_ctl.h"
#include "../format/oxb_format.h"
#include "../net/http_server.h"
#include "../util/dev_log.h"
#include "../util/mem.h"

#ifndef DXB_HOST_TEST
#include "../boot/xbox_krnl.h"
#endif

static const oxos_handoff_block_t *g_dev_handoff = NULL;
static const char *(*g_dev_get_ip)(void) = NULL;
static dxb_dev_ops_t g_dev_ops;

static void    *g_put_handle       = NULL;
static bool     g_put_active       = false;
static uint32_t g_put_expected_sz  = 0u;
static uint32_t g_put_expected_crc = 0u;
static uint32_t g_put_max_end      = 0u;
static uint32_t g_put_crc_pos      = 0u;
static uint32_t g_put_crc_state    = 0xFFFFFFFFu;
static uint8_t  g_put_magic[4];
static bool     g_put_has_magic    = false;

static bool     g_relaunch_pending = false;
static uint32_t g_relaunch_at_ms   = 0u;
static char     g_relaunch_spec[256];

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

void dxb_dev_build_paths(const char *launch_path,
                         char *out_file_path, size_t file_cap,
                         char *out_launch_spec, size_t spec_cap) {
    const char *last_sep = NULL;
    if (launch_path != NULL && launch_path[0] != '\0') {
        for (const char *p = launch_path; *p != '\0'; p++) {
            if (*p == '\\') {
                last_sep = p;
            }
        }
    }

    dxb_strbuf_t fb, sb;
    dxb_sb_init(&fb, out_file_path, file_cap);
    dxb_sb_init(&sb, out_launch_spec, spec_cap);

    if (last_sep != NULL && last_sep > launch_path) {
        size_t dir_len = (size_t)(last_sep - launch_path);
        dxb_sb_putn(&fb, launch_path, dir_len);
        dxb_sb_puts(&fb, "\\cloner_dev.xbe");

        dxb_sb_putn(&sb, launch_path, dir_len);
        dxb_sb_puts(&sb, ";cloner_dev.xbe");
    } else {
        dxb_sb_puts(&fb, "\\??\\D:\\cloner_dev.xbe");
        dxb_sb_puts(&sb, "D:\\cloner_dev.xbe");
    }
}

#ifndef DXB_HOST_TEST
static int32_t xbox_file_create(const char *nt_path, void **out_handle) {
    if (dxb_kernel_thunks.NtCreateFile == NULL || nt_path == NULL || out_handle == NULL) {
        return -1;
    }
    char path_copy[256];
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, path_copy, sizeof(path_copy));
    dxb_sb_puts(&sb, nt_path);

    XBOX_ANSI_STRING astr;
    astr.Length        = (USHORT)sb.len;
    astr.MaximumLength = (USHORT)(sb.len + 1u);
    astr.Buffer        = path_copy;

    XBOX_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = NULL;
    oa.ObjectName    = &astr;
    oa.Attributes    = OBJ_CASE_INSENSITIVE;

    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    HANDLE h = NULL;

    NTSTATUS st = dxb_kernel_thunks.NtCreateFile(
        &h,
        GENERIC_WRITE | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ,
        FILE_OVERWRITE_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);

    if (st == STATUS_SUCCESS) {
        *out_handle = h;
    }
    return (int32_t)st;
}

static int32_t xbox_file_write(void *handle, uint32_t offset,
                               const uint8_t *data, uint32_t len,
                               uint32_t *out_written) {
    if (dxb_kernel_thunks.NtWriteFile == NULL || handle == NULL) {
        return -1;
    }
    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    int64_t off_arg = (int64_t)offset;

    NTSTATUS st = dxb_kernel_thunks.NtWriteFile(
        (HANDLE)handle, NULL, NULL, NULL,
        &iosb, data, (ULONG)len, &off_arg);

    if (out_written != NULL) {
        *out_written = (uint32_t)iosb.Information;
    }
    return (int32_t)st;
}

static void xbox_file_close(void *handle) {
    if (handle != NULL && dxb_kernel_thunks.NtClose != NULL) {
        dxb_kernel_thunks.NtClose((HANDLE)handle);
    }
}

static void xbox_warm_relaunch(const char *launch_spec) {
    if (dxb_kernel_thunks.HalReturnToFirmware == NULL) {
        return;
    }
    if (dxb_kernel_thunks.LaunchDataPage != NULL &&
        dxb_kernel_thunks.MmAllocateContiguousMemoryEx != NULL &&
        dxb_kernel_thunks.MmPersistContiguousMemory != NULL) {
        XBOX_LAUNCH_DATA_PAGE *page = *dxb_kernel_thunks.LaunchDataPage;
        if (page == NULL) {
            page = (XBOX_LAUNCH_DATA_PAGE *)dxb_kernel_thunks.MmAllocateContiguousMemoryEx(
                sizeof(XBOX_LAUNCH_DATA_PAGE), 0u, 0x03FFFFFFu, 0x1000u, 0x004u);
            *dxb_kernel_thunks.LaunchDataPage = page;
        }
        if (page != NULL) {
            dxb_memset(page, 0, sizeof(*page));
            page->Header.dwLaunchDataType = 0xFFFFFFFFu;
            page->Header.dwTitleId        = 0x44584201u;
            if (launch_spec != NULL) {
                size_t n = dxb_strlen(launch_spec);
                if (n >= sizeof(page->Header.szLaunchPath)) {
                    n = sizeof(page->Header.szLaunchPath) - 1u;
                }
                dxb_memcpy(page->Header.szLaunchPath, launch_spec, n);
                page->Header.szLaunchPath[n] = '\0';
            }
            dxb_kernel_thunks.MmPersistContiguousMemory(page, sizeof(*page), 1u);
        }
    }
    dxb_kernel_thunks.HalReturnToFirmware(HalQuickRebootRoutine);
}
#endif

void dxb_dev_init(const oxos_handoff_block_t *handoff,
                  const char *(*get_ip_fn)(void),
                  uint32_t (*now_ms_fn)(void),
                  const dxb_dev_ops_t *ops_override) {
    g_dev_handoff      = handoff;
    g_dev_get_ip       = get_ip_fn;
    g_put_handle       = NULL;
    g_put_active       = false;
    g_put_expected_sz  = 0u;
    g_put_expected_crc = 0u;
    g_put_max_end      = 0u;
    g_put_crc_pos      = 0u;
    g_put_crc_state    = 0xFFFFFFFFu;
    g_put_has_magic    = false;
    g_relaunch_pending = false;
    g_relaunch_at_ms   = 0u;
    g_relaunch_spec[0] = '\0';

    dxb_memset(&g_dev_ops, 0, sizeof(g_dev_ops));
    if (ops_override != NULL) {
        g_dev_ops = *ops_override;
    } else {
#ifndef DXB_HOST_TEST
        g_dev_ops.file_create = xbox_file_create;
        g_dev_ops.file_write  = xbox_file_write;
        g_dev_ops.file_close  = xbox_file_close;
        g_dev_ops.relaunch    = xbox_warm_relaunch;
        g_dev_ops.now_ms      = now_ms_fn;
#else
        (void)now_ms_fn;
#endif
    }
}

static uint32_t write_reply_hdr(uint8_t *answer, uint32_t cap,
                                uint8_t cmd, uint8_t status, uint16_t seq) {
    if (cap < DXB_DEV_HDR_LEN) {
        return 0u;
    }
    answer[0] = DXB_DEV_MAGIC_0;
    answer[1] = DXB_DEV_MAGIC_1;
    answer[2] = DXB_DEV_MAGIC_2;
    answer[3] = DXB_DEV_MAGIC_3;
    answer[4] = (uint8_t)(cmd | 0x80u);
    answer[5] = status;
    wr_le16(answer + 6u, seq);
    return DXB_DEV_HDR_LEN;
}

static uint32_t handle_status(uint8_t cmd, uint16_t seq, uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN + 64u) {
        return 0u;
    }
    write_reply_hdr(answer, cap, cmd, DXB_DEV_ST_OK, seq);

    dxb_strbuf_t sb;
    dxb_sb_init(&sb, (char *)(answer + DXB_DEV_HDR_LEN), cap - DXB_DEV_HDR_LEN);

    const char *ip = (g_dev_get_ip != NULL) ? g_dev_get_ip() : "0.0.0.0";
    dxb_sb_puts(&sb, "{\"app\":\"DustyXBCloner\",\"version\":\"0.1.4-dev\",\"dev\":true,\"ip\":\"");
    dxb_sb_put_json_escaped(&sb, ip != NULL ? ip : "0.0.0.0");
    dxb_sb_puts(&sb, "\",\"hostname\":\"dustyxbcloner.local\",\"http_port\":");
    dxb_sb_put_u64(&sb, DXB_HTTP_PORT);

    if (g_dev_handoff != NULL) {
        dxb_sb_puts(&sb, ",\"ram_mb\":");
        dxb_sb_put_u64(&sb, g_dev_handoff->ram_total_bytes / (1024u * 1024u));
        dxb_sb_puts(&sb, ",\"eeprom_ok\":");
        dxb_sb_puts(&sb, (g_dev_handoff->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) ? "true" : "false");
        dxb_sb_puts(&sb, ",\"partition_count\":");
        dxb_sb_put_u64(&sb, g_dev_handoff->partition_count);
        dxb_sb_puts(&sb, ",\"log_total\":");
        dxb_sb_put_u64(&sb, dxb_log_total_written());
        dxb_sb_puts(&sb, ",\"partitions\":[");
        bool first = true;
        for (uint32_t i = 0; i < OXOS_MAX_PARTITIONS; i++) {
            const oxos_partition_entry_t *pe = &g_dev_handoff->partitions[i];
            if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
                continue;
            }
            if (!first) {
                dxb_sb_putc(&sb, ',');
            }
            first = false;
            dxb_sb_puts(&sb, "{\"i\":");
            dxb_sb_put_u64(&sb, pe->partition_index);
            dxb_sb_puts(&sb, ",\"l\":\"");
            dxb_sb_puts(&sb, oxos_partition_label(pe->partition_index));
            dxb_sb_puts(&sb, "\",\"mb\":");
            dxb_sb_put_u64(&sb, pe->length_bytes / (1024u * 1024u));
            dxb_sb_putc(&sb, '}');
        }
        dxb_sb_puts(&sb, "]}");
    } else {
        dxb_sb_puts(&sb, ",\"partition_count\":0,\"log_total\":");
        dxb_sb_put_u64(&sb, dxb_log_total_written());
        dxb_sb_puts(&sb, ",\"partitions\":[]}");
    }

    return DXB_DEV_HDR_LEN + (uint32_t)sb.len;
}

static uint32_t handle_logs(uint16_t seq, const uint8_t *query, uint32_t len,
                            uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN + 10u) {
        return 0u;
    }
    uint32_t req_off = (len >= DXB_DEV_HDR_LEN + 4u) ? rd_le32(query + DXB_DEV_HDR_LEN) : 0u;
    uint32_t total   = dxb_log_total_written();
    uint32_t avail   = (total < DXB_LOG_RING_SIZE) ? total : DXB_LOG_RING_SIZE;

    uint32_t max_chunk = cap - (DXB_DEV_HDR_LEN + 10u);
    if (max_chunk > DXB_DEV_CHUNK_MAX) {
        max_chunk = DXB_DEV_CHUNK_MAX;
    }

    write_reply_hdr(answer, cap, DXB_DEV_CMD_LOGS, DXB_DEV_ST_OK, seq);
    size_t got = dxb_log_read(req_off, (char *)(answer + DXB_DEV_HDR_LEN + 10u), max_chunk);
    wr_le32(answer + DXB_DEV_HDR_LEN + 0u, total);
    wr_le32(answer + DXB_DEV_HDR_LEN + 4u, avail);
    wr_le16(answer + DXB_DEV_HDR_LEN + 8u, (uint16_t)got);
    return DXB_DEV_HDR_LEN + 10u + (uint32_t)got;
}

static uint32_t handle_put_begin(uint16_t seq, const uint8_t *query, uint32_t len,
                                 uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN + 4u) {
        return 0u;
    }
    if (len < DXB_DEV_HDR_LEN + 8u || g_dev_ops.file_create == NULL) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_BEGIN, DXB_DEV_ST_BAD_REQ, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN, (uint32_t)-1);
        return DXB_DEV_HDR_LEN + 4u;
    }

    if (g_put_active && g_put_handle != NULL && g_dev_ops.file_close != NULL) {
        g_dev_ops.file_close(g_put_handle);
        g_put_handle = NULL;
        g_put_active = false;
    }

    uint32_t total_sz = rd_le32(query + DXB_DEV_HDR_LEN);
    uint32_t exp_crc  = rd_le32(query + DXB_DEV_HDR_LEN + 4u);
    if (total_sz < 64u || total_sz > 16u * 1024u * 1024u) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_BEGIN, DXB_DEV_ST_BAD_REQ, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN, (uint32_t)-2);
        return DXB_DEV_HDR_LEN + 4u;
    }

    char file_path[256];
    char launch_spec[256];
    dxb_dev_build_paths(g_dev_handoff != NULL ? g_dev_handoff->launch_path : NULL,
                        file_path, sizeof(file_path),
                        launch_spec, sizeof(launch_spec));

    void *h = NULL;
    int32_t st = g_dev_ops.file_create(file_path, &h);
    if (st != 0 || h == NULL) {
        /* Fallback to \??\D:\cloner_dev.xbe if derived launch dir failed */
        st = g_dev_ops.file_create("\\??\\D:\\cloner_dev.xbe", &h);
        if (st != 0 || h == NULL) {
            dxb_log_kv_hex("dev: put_begin create err=", (uint32_t)st);
            write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_BEGIN, DXB_DEV_ST_IO_ERR, seq);
            wr_le32(answer + DXB_DEV_HDR_LEN, (uint32_t)st);
            return DXB_DEV_HDR_LEN + 4u;
        }
    }

    g_put_handle       = h;
    g_put_active       = true;
    g_put_expected_sz  = total_sz;
    g_put_expected_crc = exp_crc;
    g_put_max_end      = 0u;
    g_put_crc_pos      = 0u;
    g_put_crc_state    = 0xFFFFFFFFu;
    g_put_has_magic    = false;

    dxb_log_kv_hex("dev: put_begin size=", total_sz);
    write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_BEGIN, DXB_DEV_ST_OK, seq);
    wr_le32(answer + DXB_DEV_HDR_LEN, 0u);
    return DXB_DEV_HDR_LEN + 4u;
}

static uint32_t handle_put_chunk(uint16_t seq, const uint8_t *query, uint32_t len,
                                 uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN + 12u) {
        return 0u;
    }
    if (!g_put_active || g_put_handle == NULL || g_dev_ops.file_write == NULL) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_CHUNK, DXB_DEV_ST_BAD_STATE, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN + 0u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 4u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 8u, (uint32_t)-1);
        return DXB_DEV_HDR_LEN + 12u;
    }
    if (len < DXB_DEV_HDR_LEN + 6u) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_CHUNK, DXB_DEV_ST_BAD_REQ, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN + 0u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 4u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 8u, (uint32_t)-2);
        return DXB_DEV_HDR_LEN + 12u;
    }

    uint32_t offset   = rd_le32(query + DXB_DEV_HDR_LEN);
    uint16_t data_len = rd_le16(query + DXB_DEV_HDR_LEN + 4u);
    const uint8_t *data = query + DXB_DEV_HDR_LEN + 6u;
    if (data_len == 0u || data_len > DXB_DEV_CHUNK_MAX ||
        DXB_DEV_HDR_LEN + 6u + data_len > len ||
        offset > g_put_expected_sz || data_len > g_put_expected_sz - offset) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_CHUNK, DXB_DEV_ST_BAD_REQ, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN + 0u, offset);
        wr_le32(answer + DXB_DEV_HDR_LEN + 4u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 8u, (uint32_t)-3);
        return DXB_DEV_HDR_LEN + 12u;
    }

    uint32_t written = 0u;
    int32_t st = g_dev_ops.file_write(g_put_handle, offset, data, data_len, &written);
    if (st != 0 || written != data_len) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_CHUNK, DXB_DEV_ST_IO_ERR, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN + 0u, offset);
        wr_le32(answer + DXB_DEV_HDR_LEN + 4u, written);
        wr_le32(answer + DXB_DEV_HDR_LEN + 8u, (uint32_t)st);
        return DXB_DEV_HDR_LEN + 12u;
    }

    if (offset == 0u && data_len >= 4u) {
        dxb_memcpy(g_put_magic, data, 4u);
        g_put_has_magic = true;
    }
    if (offset == g_put_crc_pos) {
        g_put_crc_state = crc32_update(g_put_crc_state, data, data_len);
        g_put_crc_pos  += data_len;
    }
    if (offset + data_len > g_put_max_end) {
        g_put_max_end = offset + data_len;
    }

    write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_CHUNK, DXB_DEV_ST_OK, seq);
    wr_le32(answer + DXB_DEV_HDR_LEN + 0u, offset);
    wr_le32(answer + DXB_DEV_HDR_LEN + 4u, written);
    wr_le32(answer + DXB_DEV_HDR_LEN + 8u, 0u);
    return DXB_DEV_HDR_LEN + 12u;
}

static uint32_t handle_put_end(uint16_t seq, const uint8_t *query, uint32_t len,
                               uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN + 8u) {
        return 0u;
    }
    if (!g_put_active) {
        write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_END, DXB_DEV_ST_BAD_STATE, seq);
        wr_le32(answer + DXB_DEV_HDR_LEN + 0u, 0u);
        wr_le32(answer + DXB_DEV_HDR_LEN + 4u, 0u);
        return DXB_DEV_HDR_LEN + 8u;
    }

    if (g_put_handle != NULL && g_dev_ops.file_close != NULL) {
        g_dev_ops.file_close(g_put_handle);
    }
    g_put_handle = NULL;
    g_put_active = false;

    uint32_t exp_sz  = (len >= DXB_DEV_HDR_LEN + 4u) ? rd_le32(query + DXB_DEV_HDR_LEN) : g_put_expected_sz;
    uint32_t exp_crc = (len >= DXB_DEV_HDR_LEN + 8u) ? rd_le32(query + DXB_DEV_HDR_LEN + 4u) : g_put_expected_crc;
    uint32_t act_crc = ~g_put_crc_state;

    uint8_t status = DXB_DEV_ST_OK;
    if (!g_put_has_magic ||
        g_put_magic[0] != 'X' || g_put_magic[1] != 'B' ||
        g_put_magic[2] != 'E' || g_put_magic[3] != 'H') {
        status = DXB_DEV_ST_BAD_MAGIC;
    } else if (g_put_max_end != exp_sz || g_put_crc_pos != exp_sz || act_crc != exp_crc) {
        status = DXB_DEV_ST_CRC_ERR;
    }

    dxb_log_kv_hex("dev: put_end status=", status);
    write_reply_hdr(answer, cap, DXB_DEV_CMD_PUT_END, status, seq);
    wr_le32(answer + DXB_DEV_HDR_LEN + 0u, g_put_max_end);
    wr_le32(answer + DXB_DEV_HDR_LEN + 4u, act_crc);
    return DXB_DEV_HDR_LEN + 8u;
}

static uint32_t handle_relaunch(uint16_t seq, const uint8_t *query, uint32_t len,
                                uint8_t *answer, uint32_t cap) {
    if (cap < DXB_DEV_HDR_LEN) {
        return 0u;
    }
    if (len > DXB_DEV_HDR_LEN) {
        size_t slen = len - DXB_DEV_HDR_LEN;
        if (slen >= sizeof(g_relaunch_spec)) {
            slen = sizeof(g_relaunch_spec) - 1u;
        }
        dxb_memcpy(g_relaunch_spec, query + DXB_DEV_HDR_LEN, slen);
        g_relaunch_spec[slen] = '\0';
    } else {
        char unused_file[256];
        dxb_dev_build_paths(g_dev_handoff != NULL ? g_dev_handoff->launch_path : NULL,
                            unused_file, sizeof(unused_file),
                            g_relaunch_spec, sizeof(g_relaunch_spec));
    }

    uint32_t now = (g_dev_ops.now_ms != NULL) ? g_dev_ops.now_ms() : 0u;
    g_relaunch_pending = true;
    g_relaunch_at_ms   = now + 150u;
    dxb_log_line("dev: relaunch scheduled");

    return write_reply_hdr(answer, cap, DXB_DEV_CMD_RELAUNCH, DXB_DEV_ST_OK, seq);
}

uint32_t dxb_dev_handle_udp(const uint8_t *query, uint32_t len,
                            uint8_t *answer, uint32_t cap) {
    if (query == NULL || answer == NULL || len < DXB_DEV_HDR_LEN || cap < DXB_DEV_HDR_LEN) {
        return 0u;
    }
    if (query[0] != DXB_DEV_MAGIC_0 || query[1] != DXB_DEV_MAGIC_1 ||
        query[2] != DXB_DEV_MAGIC_2 || query[3] != DXB_DEV_MAGIC_3) {
        return 0u;
    }

    uint8_t  cmd = query[4];
    uint16_t seq = rd_le16(query + 6u);

    switch (cmd) {
        case DXB_DEV_CMD_PING:
        case DXB_DEV_CMD_STATUS:
            return handle_status(cmd, seq, answer, cap);
        case DXB_DEV_CMD_LOGS:
            return handle_logs(seq, query, len, answer, cap);
        case DXB_DEV_CMD_PUT_BEGIN:
            return handle_put_begin(seq, query, len, answer, cap);
        case DXB_DEV_CMD_PUT_CHUNK:
            return handle_put_chunk(seq, query, len, answer, cap);
        case DXB_DEV_CMD_PUT_END:
            return handle_put_end(seq, query, len, answer, cap);
        case DXB_DEV_CMD_RELAUNCH:
            return handle_relaunch(seq, query, len, answer, cap);
        default:
            return write_reply_hdr(answer, cap, cmd, DXB_DEV_ST_BAD_REQ, seq);
    }
}

bool dxb_dev_poll(uint32_t now_ms, void (*pre_relaunch_hook)(void)) {
    if (!g_relaunch_pending) {
        return false;
    }
    if ((int32_t)(now_ms - g_relaunch_at_ms) < 0) {
        return false;
    }
    g_relaunch_pending = false;
    if (pre_relaunch_hook != NULL) {
        pre_relaunch_hook();
    }
    if (g_dev_ops.relaunch != NULL) {
        g_dev_ops.relaunch(g_relaunch_spec);
    }
    return true;
}
