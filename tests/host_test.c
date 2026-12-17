#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "boot/handoff.h"
#include "boot/oxos_switch.h"
#include "dev/dev_ctl.h"
#include "format/oxb_format.h"
#include "net/http_server.h"
#include "storage/part_table.h"
#include "util/dev_log.h"
#include "util/mem.h"

static int g_failures = 0;

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } \
} while (0)

#define ASSERT_EQ_INT(a, b) do { \
    long long _a = (long long)(a), _b = (long long)(b); \
    if (_a != _b) { \
        fprintf(stderr, "FAIL %s:%d: %s (%lld) != %s (%lld)\n", __FILE__, __LINE__, #a, _a, #b, _b); \
        g_failures++; \
    } \
} while (0)

static void populate_mock_handoff(oxos_handoff_block_t *h) {
    dxb_memset(h, 0, sizeof(*h));
    h->flags           = OXOS_HANDOFF_FLAG_EEPROM_OK | OXOS_HANDOFF_FLAG_FB_VALID;
    h->ram_total_bytes = 64u * 1024u * 1024u;
    h->krnl_major      = 1;
    h->krnl_minor      = 0;
    h->krnl_build      = 5838;
    h->krnl_qfe        = 1;
    h->fb_phys_addr    = 0x03C00000u;
    h->fb_width        = 640u;
    h->fb_height       = 480u;
    h->fb_pitch        = 640u * 4u;
    dxb_memcpy(h->launch_path, "\\Device\\Harddisk0\\Partition1\\Apps\\DustyXBCloner\\default.xbe", 60);

    /* Partition 0 (RAW), 1 (E:), 2 (C:), 6 (F:) */
    h->partitions[0].partition_index       = 0;
    h->partitions[0].flags                 = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
    h->partitions[0].starting_offset_bytes = 0;
    h->partitions[0].length_bytes          = 10000000000ULL;

    h->partitions[1].partition_index       = 1;
    h->partitions[1].flags                 = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
    h->partitions[1].starting_offset_bytes = 0x55F40000ULL;
    h->partitions[1].length_bytes          = 0x131F00000ULL;

    h->partitions[2].partition_index       = 2;
    h->partitions[2].flags                 = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
    h->partitions[2].starting_offset_bytes = 0x36B00000ULL;
    h->partitions[2].length_bytes          = 524288000ULL; /* 500 MiB */

    h->partitions[6].partition_index       = 6;
    h->partitions[6].flags                 = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE | OXOS_PART_FLAG_EXTENDED;
    h->partitions[6].starting_offset_bytes = 0x187E40000ULL;
    h->partitions[6].length_bytes          = 2147483648ULL; /* 2 GiB */

    h->partition_count = 4;

    /* Synthetic non-secret test EEPROM pattern */
    for (uint32_t i = 0; i < OXOS_EEPROM_SIZE; i++) {
        h->eeprom[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
    }

    oxos_handoff_finalize(h);
}

static void test_handoff_and_eeprom(void) {
    oxos_handoff_block_t h;
    populate_mock_handoff(&h);

    ASSERT_TRUE(oxos_handoff_validate(&h));
    ASSERT_EQ_INT(h.magic, OXOS_HANDOFF_MAGIC);
    ASSERT_EQ_INT(h.version, OXOS_HANDOFF_VERSION);
    ASSERT_TRUE(strcmp(oxos_partition_label(2), "C:") == 0);
    ASSERT_TRUE(strcmp(oxos_partition_label(6), "F:") == 0);

    /* Corrupting a byte must invalidate CRC32 */
    h.eeprom[10] ^= 0xFFu;
    ASSERT_TRUE(!oxos_handoff_validate(&h));
}

static void test_oxc_headers_and_manifest(void) {
    oxc_volume_header_t vh;
    dxb_memset(&vh, 0, sizeof(vh));
    vh.part_id       = 2;
    vh.vol_index     = 0;
    vh.start_lba     = 0x1B5800ULL;
    vh.total_raw_len = 524288000ULL;
    vh.segment_count = 64;
    vh.flags         = OXC_FLAG_LZ4 | OXC_FLAG_FATX_SPARSE | OXC_FLAG_ZERO_SKIP;
    oxc_volume_header_finalize(&vh);

    ASSERT_TRUE(oxc_volume_header_validate(&vh));
    vh.vol_index = 99;
    ASSERT_TRUE(!oxc_volume_header_validate(&vh));

    oxc_segment_header_t sh;
    dxb_memset(&sh, 0, sizeof(sh));
    sh.raw_lba         = 0x1B5800ULL;
    sh.raw_len         = OXC_SEGMENT_RAW_MAX;
    sh.stored_len      = 1048576u;
    sh.block_zero_mask = 0x0000FFFF0000FFFFULL;
    oxc_segment_header_finalize(&sh);

    ASSERT_TRUE(oxc_segment_header_validate(&sh));
    sh.raw_len = OXC_SEGMENT_RAW_MAX + 1u;
    ASSERT_TRUE(!oxc_segment_header_validate(&sh));

    oxos_handoff_block_t h;
    populate_mock_handoff(&h);
    char json[2048];
    size_t n = oxb_serialize_manifest_json(&h, "C", true, true, json, sizeof(json));
    ASSERT_TRUE(n > 40);
    ASSERT_TRUE(strstr(json, "\"format\":\"oxb-v1\"") != NULL);
    ASSERT_TRUE(strstr(json, "\"label\":\"C:\"") != NULL);
    ASSERT_TRUE(strstr(json, "\"sparse\":true") != NULL);
    ASSERT_TRUE(strstr(json, "\"lz4\":true") != NULL);
}

static void test_http_routing(void) {
    oxos_handoff_block_t h;
    populate_mock_handoff(&h);

    dxb_http_context_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.handoff          = &h;
    ctx.ip_str           = "192.168.1.42";
    ctx.restore_unlocked = false;

    char scratch[4096];
    char hdr_buf[1024];
    dxb_http_request_t req;
    dxb_http_response_t resp;

    /* 1. GET / -> Embedded Web UI with Google Drive panel */
    const char *r_root = "GET / HTTP/1.1\r\nHost: 192.168.1.42:8080\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_root, strlen(r_root), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 200);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "Google Drive (Device Flow)") != NULL);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "/api/v1/eeprom.bin") != NULL);

    /* 2. GET /api/v1/info -> JSON with handoff & partitions */
    const char *r_info = "GET /api/v1/info HTTP/1.1\r\nHost: xbox\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_info, strlen(r_info), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 200);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "\"handoff_valid\":true") != NULL);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "\"ram_mb\":64") != NULL);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "\"label\":\"C:\"") != NULL);

    /* 3. GET /api/v1/eeprom.bin -> 256-byte binary */
    const char *r_eep = "GET /api/v1/eeprom.bin HTTP/1.1\r\nHost: xbox\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_eep, strlen(r_eep), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 200);
    ASSERT_EQ_INT(resp.body_kind, DXB_HTTP_BODY_EEPROM);
    ASSERT_EQ_INT(resp.body_len, 256);
    ASSERT_TRUE(dxb_memcmp(resp.body_ptr, h.eeprom, 256) == 0);

    /* 4. GET /api/v1/backup/c with Range header -> 206 Partial Content */
    const char *r_c = "GET /api/v1/backup/c HTTP/1.1\r\nHost: xbox\r\nRange: bytes=4096-8191\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_c, strlen(r_c), &req));
    ASSERT_TRUE(req.has_range);
    ASSERT_EQ_INT(req.range_start, 4096);
    ASSERT_EQ_INT(req.range_end, 8191);
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 206);
    ASSERT_EQ_INT(resp.body_kind, DXB_HTTP_BODY_PARTITION);
    ASSERT_EQ_INT(resp.partition_index, 2);
    ASSERT_EQ_INT(resp.stream_offset, 4096);
    ASSERT_EQ_INT(resp.stream_length, 4096);
    size_t hn = dxb_http_format_headers(&resp, hdr_buf, sizeof(hdr_buf));
    ASSERT_TRUE(hn > 0);
    ASSERT_TRUE(strstr(hdr_buf, "HTTP/1.1 206 Partial Content") != NULL);
    ASSERT_TRUE(strstr(hdr_buf, "Content-Range: bytes 4096-8191/524288000") != NULL);

    /* 5. GET /api/v1/gdrive/status -> Slice 3 Device Flow status */
    const char *r_gd = "GET /api/v1/gdrive/status HTTP/1.1\r\nHost: xbox\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_gd, strlen(r_gd), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 200);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "drive.file") != NULL);

    /* 6. PUT /api/v1/restore/manifest -> 403 Forbidden when locked */
    const char *r_res = "PUT /api/v1/restore/manifest HTTP/1.1\r\nHost: xbox\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_res, strlen(r_res), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 403);
    ASSERT_TRUE(strstr((const char *)resp.body_ptr, "restore_locked") != NULL);

    /* 7. Unknown path -> 404 Not Found */
    const char *r_404 = "GET /does/not/exist HTTP/1.1\r\nHost: xbox\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_404, strlen(r_404), &req));
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 404);

    /* 8. Overflowing >20-digit / uint64_t overflow Range header -> 416 */
    const char *r_ovf = "GET /api/v1/backup/c HTTP/1.1\r\nHost: xbox\r\nRange: bytes=99999999999999999999999-\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_ovf, strlen(r_ovf), &req));
    ASSERT_TRUE(req.range_invalid);
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 416);

    const char *r_ovf2 = "GET /api/v1/backup/c HTTP/1.1\r\nHost: xbox\r\nRange: bytes=18446744073709551616-\r\n\r\n";
    ASSERT_TRUE(dxb_http_parse_request(r_ovf2, strlen(r_ovf2), &req));
    ASSERT_TRUE(req.range_invalid);
    dxb_http_route(&ctx, &req, &resp, scratch, sizeof(scratch));
    ASSERT_EQ_INT(resp.status_code, 416);
}

static void test_null_guards_and_oxos_switch(void) {
    char buf[256];
    size_t n1 = oxb_serialize_info_json(NULL, "192.168.1.42", buf, sizeof(buf));
    ASSERT_TRUE(n1 > 0 && strstr(buf, "no_handoff") != NULL);
    size_t n2 = oxb_serialize_manifest_json(NULL, "C", true, true, buf, sizeof(buf));
    ASSERT_TRUE(n2 > 0 && strstr(buf, "no_handoff") != NULL);

    /* 64 MB and 128 MB consoles must both pass stage layout validation */
    ASSERT_EQ_INT(
        oxos_validate_stage_layout(64u * 1024u * 1024u, 0x02000000u, 0x00100000u, 0x00080000u, 0x03C00000u, 640u * 480u * 4u),
        OXOS_SW_OK);
    ASSERT_EQ_INT(
        oxos_validate_stage_layout(128u * 1024u * 1024u, 0x02000000u, 0x00100000u, 0x00080000u, 0x03C00000u, 640u * 480u * 4u),
        OXOS_SW_OK);
    /* Staging block overlapping framebuffer must be rejected */
    ASSERT_EQ_INT(
        oxos_validate_stage_layout(64u * 1024u * 1024u, 0x03B00000u, 0x00080000u, 0x00040000u, 0x03B20000u, 0x00040000u),
        OXOS_SW_ERR_FB_OVERLAP);

    /* Synthetic valid PE kernel image targeting 0x80010000 */
    uint8_t pe[1024];
    dxb_memset(pe, 0, sizeof(pe));
    pe[0] = 'M'; pe[1] = 'Z';
    pe[0x3C] = 0x80; /* e_lfanew */
    pe[0x80] = 'P'; pe[0x81] = 'E';
    pe[0x80 + 0x28] = 0x00; pe[0x80 + 0x29] = 0x02; /* EntryPoint RVA = 0x200 */
    pe[0x80 + 0x34] = 0x00; pe[0x80 + 0x35] = 0x00; pe[0x80 + 0x36] = 0x01; pe[0x80 + 0x37] = 0x80; /* 0x80010000 */
    pe[0x80 + 0x50] = 0x00; pe[0x80 + 0x51] = 0x04; /* SizeOfImage = 1024 */
    oxos_kernel_pe_info_t ki;
    ASSERT_EQ_INT(oxos_validate_kernel_pe(pe, sizeof(pe), &ki), OXOS_SW_OK);
    ASSERT_EQ_INT(ki.entry_va, 0x80010200u);

    /* OXOS v3 Hand-Over record generation */
    oxos_handoff_block_t h;
    populate_mock_handoff(&h);
    uint8_t ho[OXOS_HO_V3_BYTES];
    ASSERT_TRUE(oxos_build_handover_v3(&h, 0x02002000u, ho));
    ASSERT_TRUE(memcmp(ho + 0x00, "OXKF", 4) == 0);
    ASSERT_TRUE(memcmp(ho + 0x144, "OXKT", 4) == 0);
    ASSERT_TRUE(memcmp(ho + 0x148, "OXKP", 4) == 0);
    ASSERT_TRUE(memcmp(ho + 0x290, "OXKE", 4) == 0);
}

static void put_le32_host(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void test_part_table_parser(void) {
    uint8_t sec0[512];
    dxb_memset(sec0, 0, sizeof(sec0));
    oxos_handoff_block_t h;
    dxb_memset(&h, 0, sizeof(h));

    /* Without magic must return false */
    ASSERT_TRUE(!dxb_parse_xbox_parttable(sec0, &h));
    ASSERT_EQ_INT(h.partition_count, 0);

    /* Populate valid Cerbios/LBA48 ****PARTINFO**** table with E:, C:, F:, G: */
    dxb_memcpy(sec0, XBOX_PARTINFO_MAGIC, XBOX_PARTINFO_MAGIC_LEN);
    /* Entry 0 -> Partition1 (E:) */
    uint8_t *e1 = sec0 + XBOX_PARTINFO_OFF + 0u * 32u;
    put_le32_host(e1 + 16u, XBOX_PARTFLAG_IN_USE);
    put_le32_host(e1 + 20u, 0x002AFA00u);
    put_le32_host(e1 + 24u, 0x0098F800u);
    /* Entry 1 -> Partition2 (C:) */
    uint8_t *e2 = sec0 + XBOX_PARTINFO_OFF + 1u * 32u;
    put_le32_host(e2 + 16u, XBOX_PARTFLAG_IN_USE);
    put_le32_host(e2 + 20u, 0x001B5800u);
    put_le32_host(e2 + 24u, 0x000FA000u);
    /* Entry 5 -> Partition6 (F:) */
    uint8_t *e6 = sec0 + XBOX_PARTINFO_OFF + 5u * 32u;
    put_le32_host(e6 + 16u, XBOX_PARTFLAG_IN_USE);
    put_le32_host(e6 + 20u, 0x00EE8AB0u);
    put_le32_host(e6 + 24u, 0x04000000u);

    ASSERT_TRUE(dxb_parse_xbox_parttable(sec0, &h));
    ASSERT_EQ_INT(h.partition_count, 3);
    ASSERT_TRUE((h.partitions[1].flags & OXOS_PART_FLAG_PRESENT) != 0u);
    ASSERT_TRUE((h.partitions[2].flags & OXOS_PART_FLAG_PRESENT) != 0u);
    ASSERT_TRUE((h.partitions[6].flags & OXOS_PART_FLAG_EXTENDED) != 0u);
    ASSERT_EQ_INT(h.partitions[2].starting_offset_bytes, (uint64_t)0x001B5800ULL * 512ULL);
    ASSERT_EQ_INT(h.partitions[2].length_bytes, (uint64_t)0x000FA000ULL * 512ULL);
}

static uint8_t  g_mock_file[2048];
static uint32_t g_mock_file_len = 0;
static char     g_mock_created_path[256];
static char     g_mock_relaunch_spec[256];
static bool     g_mock_relaunched = false;
static bool     g_mock_pre_hook = false;
static uint32_t g_mock_now_ms = 1000u;

static const char *mock_get_ip(void) { return "192.168.12.215"; }
static uint32_t    mock_now_ms(void) { return g_mock_now_ms; }

static int32_t mock_file_create(const char *path, void **out_h) {
    dxb_memset(g_mock_file, 0, sizeof(g_mock_file));
    g_mock_file_len = 0;
    size_t n = dxb_strlen(path);
    if (n >= sizeof(g_mock_created_path)) n = sizeof(g_mock_created_path) - 1u;
    dxb_memcpy(g_mock_created_path, path, n);
    g_mock_created_path[n] = '\0';
    *out_h = (void *)0x1234;
    return 0;
}

static int32_t mock_file_write(void *h, uint32_t off, const uint8_t *data, uint32_t len, uint32_t *written) {
    (void)h;
    if (off + len > sizeof(g_mock_file)) return -1;
    dxb_memcpy(g_mock_file + off, data, len);
    if (off + len > g_mock_file_len) g_mock_file_len = off + len;
    *written = len;
    return 0;
}

static void mock_file_close(void *h) { (void)h; }

static void mock_relaunch(const char *spec) {
    size_t n = dxb_strlen(spec);
    if (n >= sizeof(g_mock_relaunch_spec)) n = sizeof(g_mock_relaunch_spec) - 1u;
    dxb_memcpy(g_mock_relaunch_spec, spec, n);
    g_mock_relaunch_spec[n] = '\0';
    g_mock_relaunched = true;
}

static void mock_pre_hook(void) { g_mock_pre_hook = true; }

static void test_dev_ctl_and_log(void) {
    dxb_log_reset();
    dxb_log_line("boot: test line 1");
    dxb_log_line("probe: test line 2");
    char tail[128];
    size_t n = dxb_log_read(0u, tail, sizeof(tail) - 1u);
    tail[n] = '\0';
    ASSERT_TRUE(strstr(tail, "boot: test line 1") != NULL);
    ASSERT_TRUE(strstr(tail, "probe: test line 2") != NULL);

    oxos_handoff_block_t h;
    populate_mock_handoff(&h);

    char fpath[256], lspec[256];
    dxb_dev_build_paths(h.launch_path, fpath, sizeof(fpath), lspec, sizeof(lspec));
    ASSERT_TRUE(strcmp(fpath, "\\Device\\Harddisk0\\Partition1\\Apps\\DustyXBCloner\\cloner_dev.xbe") == 0);
    ASSERT_TRUE(strcmp(lspec, "\\Device\\Harddisk0\\Partition1\\Apps\\DustyXBCloner;cloner_dev.xbe") == 0);

    dxb_dev_ops_t ops;
    ops.file_create = mock_file_create;
    ops.file_write  = mock_file_write;
    ops.file_close  = mock_file_close;
    ops.relaunch    = mock_relaunch;
    ops.now_ms      = mock_now_ms;
    g_mock_relaunched = false;
    g_mock_pre_hook   = false;
    dxb_dev_init(&h, mock_get_ip, mock_now_ms, &ops);

    uint8_t req[1200], ans[1400];

    /* 1. STATUS */
    req[0] = 'D'; req[1] = 'X'; req[2] = 'B'; req[3] = 'C';
    req[4] = DXB_DEV_CMD_STATUS; req[5] = 0; req[6] = 7; req[7] = 0;
    uint32_t an = dxb_dev_handle_udp(req, 8u, ans, sizeof(ans));
    ASSERT_TRUE(an > 16u);
    ASSERT_EQ_INT(ans[4], DXB_DEV_CMD_STATUS | 0x80u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);
    ans[an] = '\0';
    ASSERT_TRUE(strstr((const char *)(ans + 8), "\"http_port\":80") != NULL);
    ASSERT_TRUE(strstr((const char *)(ans + 8), "\"ip\":\"192.168.12.215\"") != NULL);
    ASSERT_TRUE(strstr((const char *)(ans + 8), "\"partition_count\":4") != NULL);

    /* 2. LOGS */
    req[4] = DXB_DEV_CMD_LOGS; req[6] = 8; req[7] = 0;
    put_le32_host(req + 8u, 0u);
    an = dxb_dev_handle_udp(req, 12u, ans, sizeof(ans));
    ASSERT_TRUE(an > 18u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);
    ans[an] = '\0';
    ASSERT_TRUE(strstr((const char *)(ans + 18), "boot: test line 1") != NULL);

    /* 3. PUT fake XBE (128 bytes starting with "XBEH") */
    uint8_t fake_xbe[128];
    dxb_memset(fake_xbe, 0x5A, sizeof(fake_xbe));
    fake_xbe[0] = 'X'; fake_xbe[1] = 'B'; fake_xbe[2] = 'E'; fake_xbe[3] = 'H';
    uint32_t crc = oxos_crc32(fake_xbe, sizeof(fake_xbe));

    req[4] = DXB_DEV_CMD_PUT_BEGIN; req[6] = 9; req[7] = 0;
    put_le32_host(req + 8u, sizeof(fake_xbe));
    put_le32_host(req + 12u, crc);
    an = dxb_dev_handle_udp(req, 16u, ans, sizeof(ans));
    ASSERT_EQ_INT(an, 12u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);

    req[4] = DXB_DEV_CMD_PUT_CHUNK; req[6] = 10; req[7] = 0;
    put_le32_host(req + 8u, 0u);
    req[12] = (uint8_t)sizeof(fake_xbe); req[13] = 0;
    dxb_memcpy(req + 14u, fake_xbe, sizeof(fake_xbe));
    an = dxb_dev_handle_udp(req, 14u + sizeof(fake_xbe), ans, sizeof(ans));
    ASSERT_EQ_INT(an, 20u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);

    req[4] = DXB_DEV_CMD_PUT_END; req[6] = 11; req[7] = 0;
    put_le32_host(req + 8u, sizeof(fake_xbe));
    put_le32_host(req + 12u, crc);
    an = dxb_dev_handle_udp(req, 16u, ans, sizeof(ans));
    ASSERT_EQ_INT(an, 16u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);
    ASSERT_EQ_INT(g_mock_file_len, sizeof(fake_xbe));
    ASSERT_TRUE(memcmp(g_mock_file, fake_xbe, sizeof(fake_xbe)) == 0);

    /* 4. RELAUNCH schedules for +150ms and executes on poll */
    req[4] = DXB_DEV_CMD_RELAUNCH; req[6] = 12; req[7] = 0;
    an = dxb_dev_handle_udp(req, 8u, ans, sizeof(ans));
    ASSERT_EQ_INT(an, 8u);
    ASSERT_EQ_INT(ans[5], DXB_DEV_ST_OK);
    ASSERT_TRUE(!dxb_dev_poll(1100u, mock_pre_hook));
    ASSERT_TRUE(!g_mock_relaunched);
    ASSERT_TRUE(dxb_dev_poll(1150u, mock_pre_hook));
    ASSERT_TRUE(g_mock_pre_hook);
    ASSERT_TRUE(g_mock_relaunched);
    ASSERT_TRUE(strcmp(g_mock_relaunch_spec, "\\Device\\Harddisk0\\Partition1\\Apps\\DustyXBCloner;cloner_dev.xbe") == 0);
}

int main(void) {
    test_handoff_and_eeprom();
    test_oxc_headers_and_manifest();
    test_http_routing();
    test_null_guards_and_oxos_switch();
    test_part_table_parser();
    test_dev_ctl_and_log();

    if (g_failures != 0) {
        fprintf(stderr, "Host C unit tests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    printf("All host C unit tests PASSED!\n");
    return 0;
}
