#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "boot/handoff.h"
#include "format/oxb_format.h"
#include "net/http_server.h"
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
}

int main(void) {
    test_handoff_and_eeprom();
    test_oxc_headers_and_manifest();
    test_http_routing();

    if (g_failures != 0) {
        fprintf(stderr, "Host C unit tests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    printf("All host C unit tests PASSED!\n");
    return 0;
}
