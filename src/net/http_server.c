#include "http_server.h"
#include "gdrive_service.h"
#include "web_ui.h"
#include "web_ui_sync.h"
#include "../format/oxb_format.h"
#include "../util/mem.h"

static bool parse_u64_dec(const char *s, size_t len, uint64_t *out) {
    if (len == 0u || len > 20u) {
        return false;
    }
    uint64_t val = 0u;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        uint64_t digit = (uint64_t)(s[i] - '0');
        if (val > 1844674407370955161ULL || (val == 1844674407370955161ULL && digit > 5u)) {
            return false;
        }
        val = val * 10u + digit;
    }
    *out = val;
    return true;
}

static int ci_starts_with(const char *s, size_t len, const char *prefix) {
    size_t plen = dxb_strlen(prefix);
    if (len < plen) {
        return 0;
    }
    for (size_t i = 0; i < plen; i++) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

static void parse_range_header(const char *val, size_t len, dxb_http_request_t *req) {
    while (len > 0 && (*val == ' ' || *val == '\t')) {
        val++;
        len--;
    }
    if (!ci_starts_with(val, len, "bytes=")) {
        return;
    }
    val += 6;
    len -= 6;
    size_t dash = 0;
    while (dash < len && val[dash] != '-') {
        dash++;
    }
    if (dash == len) {
        req->range_invalid = true;
        return;
    }
    uint64_t start = 0;
    if (!parse_u64_dec(val, dash, &start)) {
        req->range_invalid = true;
        return;
    }
    size_t after = dash + 1u;
    while (len > after && (val[len - 1u] == '\r' || val[len - 1u] == '\n' || val[len - 1u] == ' ')) {
        len--;
    }
    uint64_t end = UINT64_MAX;
    if (after < len) {
        if (!parse_u64_dec(val + after, len - after, &end) || end < start) {
            req->range_invalid = true;
            return;
        }
    }
    req->has_range     = true;
    req->range_invalid = false;
    req->range_start   = start;
    req->range_end     = end;
}

bool dxb_http_parse_request(const char *raw, size_t raw_len, dxb_http_request_t *req) {
    dxb_memset(req, 0, sizeof(*req));
    req->range_end = UINT64_MAX;
    if (raw == NULL || raw_len < 12u) {
        return false;
    }

    /* Locate end of request line */
    size_t line_end = 0;
    while (line_end < raw_len && raw[line_end] != '\r' && raw[line_end] != '\n') {
        line_end++;
    }
    if (line_end == 0u) {
        return false;
    }

    /* Method */
    size_t sp1 = 0;
    while (sp1 < line_end && raw[sp1] != ' ') {
        sp1++;
    }
    if (sp1 == 0u || sp1 >= DXB_HTTP_METHOD_MAX || sp1 >= line_end) {
        return false;
    }
    dxb_memcpy(req->method, raw, sp1);
    req->method[sp1] = '\0';

    /* Request target (path[?query]) */
    size_t target_start = sp1 + 1u;
    size_t sp2 = target_start;
    while (sp2 < line_end && raw[sp2] != ' ') {
        sp2++;
    }
    if (sp2 <= target_start || sp2 >= line_end) {
        return false;
    }

    /* Verify HTTP/1. prefix */
    size_t ver_start = sp2 + 1u;
    if (line_end - ver_start < 7u || dxb_strncmp(raw + ver_start, "HTTP/1.", 7u) != 0) {
        return false;
    }

    size_t qpos = target_start;
    while (qpos < sp2 && raw[qpos] != '?') {
        qpos++;
    }
    size_t path_len = qpos - target_start;
    if (path_len == 0u || path_len >= DXB_HTTP_PATH_MAX) {
        return false;
    }
    dxb_memcpy(req->path, raw + target_start, path_len);
    req->path[path_len] = '\0';

    if (qpos < sp2) {
        size_t qlen = sp2 - (qpos + 1u);
        if (qlen >= DXB_HTTP_QUERY_MAX) {
            qlen = DXB_HTTP_QUERY_MAX - 1u;
        }
        dxb_memcpy(req->query, raw + qpos + 1u, qlen);
        req->query[qlen] = '\0';
    }

    /* Parse optional headers (Range:, Content-Length:) and locate body */
    size_t pos = line_end;
    if (pos < raw_len && raw[pos] == '\r') pos++;
    if (pos < raw_len && raw[pos] == '\n') pos++;
    while (pos < raw_len) {
        size_t hend = pos;
        while (hend < raw_len && raw[hend] != '\r' && raw[hend] != '\n') {
            hend++;
        }
        if (hend == pos) {
            /* Empty line terminates headers; body follows. */
            if (pos < raw_len && raw[pos] == '\r') pos++;
            if (pos < raw_len && raw[pos] == '\n') pos++;
            if (pos < raw_len) {
                req->body     = raw + pos;
                req->body_len = raw_len - pos;
            }
            break;
        }
        if (ci_starts_with(raw + pos, hend - pos, "range:")) {
            parse_range_header(raw + pos + 6u, hend - pos - 6u, req);
        } else if (ci_starts_with(raw + pos, hend - pos, "content-length:")) {
            const char *v = raw + pos + 15u;
            size_t vlen = hend - pos - 15u;
            while (vlen > 0u && (*v == ' ' || *v == '\t')) {
                v++;
                vlen--;
            }
            uint64_t cl = 0u;
            if (parse_u64_dec(v, vlen, &cl) && cl <= 1048576ULL) {
                req->content_length = (size_t)cl;
            }
        }
        pos = hend;
        if (pos < raw_len && raw[pos] == '\r') pos++;
        if (pos < raw_len && raw[pos] == '\n') pos++;
    }

    return true;
}

static const oxos_partition_entry_t *find_partition(const oxos_handoff_block_t *h, uint32_t idx) {
    if (h == NULL || idx >= OXOS_MAX_PARTITIONS) {
        return NULL;
    }
    const oxos_partition_entry_t *pe = &h->partitions[idx];
    if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u || pe->length_bytes == 0u) {
        return NULL;
    }
    return pe;
}

static bool query_param_eq(const char *query, const char *key, const char *val) {
    if (query == NULL || query[0] == '\0') {
        return false;
    }
    size_t klen = dxb_strlen(key);
    size_t vlen = dxb_strlen(val);
    const char *p = query;
    while (*p != '\0') {
        const char *amp = p;
        while (*amp != '\0' && *amp != '&') {
            amp++;
        }
        size_t seg_len = (size_t)(amp - p);
        if (seg_len == klen + 1u + vlen &&
            dxb_strncmp(p, key, klen) == 0 &&
            p[klen] == '=' &&
            dxb_strncmp(p + klen + 1u, val, vlen) == 0) {
            return true;
        }
        p = (*amp == '&') ? (amp + 1) : amp;
    }
    return false;
}

static void extract_scope(const char *query, char *out, size_t cap) {
    dxb_memcpy(out, "C", 2);
    if (query == NULL) {
        return;
    }
    const char *p = query;
    while (*p != '\0') {
        const char *amp = p;
        while (*amp != '\0' && *amp != '&') {
            amp++;
        }
        size_t seg_len = (size_t)(amp - p);
        if (seg_len > 6u && dxb_strncmp(p, "scope=", 6u) == 0) {
            size_t vlen = seg_len - 6u;
            if (vlen >= cap) {
                vlen = cap - 1u;
            }
            dxb_memcpy(out, p + 6u, vlen);
            out[vlen] = '\0';
            return;
        }
        p = (*amp == '&') ? (amp + 1) : amp;
    }
}

static void route_partition_backup(const dxb_http_context_t *ctx,
                                   const dxb_http_request_t *req,
                                   uint32_t part_idx,
                                   dxb_http_response_t *resp,
                                   char *scratch_buf,
                                   size_t scratch_cap) {
    const oxos_partition_entry_t *pe = find_partition(ctx->handoff, part_idx);
    if (pe == NULL) {
        static const char msg[] = "{\"error\":\"partition_not_found\"}";
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, scratch_buf, scratch_cap);
        dxb_sb_puts(&sb, msg);
        resp->status_code  = 404;
        resp->status_text  = "Not Found";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = sb.len;
        return;
    }

    uint64_t total = pe->length_bytes;
    uint64_t start = 0u;
    uint64_t end   = total - 1u;

    if (req->range_invalid || (req->has_range && req->range_start >= total)) {
        static const char msg[] = "{\"error\":\"range_not_satisfiable\"}";
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, scratch_buf, scratch_cap);
        dxb_sb_puts(&sb, msg);
        resp->status_code  = 416;
        resp->status_text  = "Range Not Satisfiable";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = sb.len;
        return;
    }

    if (req->has_range) {
        start = req->range_start;
        if (req->range_end != UINT64_MAX && req->range_end < end) {
            end = req->range_end;
        }
        resp->status_code = 206;
        resp->status_text = "Partial Content";
    } else {
        resp->status_code = 200;
        resp->status_text = "OK";
    }

    resp->content_type    = "application/octet-stream";
    resp->body_kind       = DXB_HTTP_BODY_PARTITION;
    resp->partition_index = part_idx;
    resp->stream_offset   = start;
    resp->stream_length   = (end - start) + 1u;
    resp->total_length    = total;
}

void dxb_http_route(const dxb_http_context_t *ctx,
                    const dxb_http_request_t *req,
                    dxb_http_response_t *resp,
                    char *scratch_buf,
                    size_t scratch_cap) {
    dxb_memset(resp, 0, sizeof(*resp));

    /* Guard destructive restore endpoints until physically unlocked */
    if (dxb_strncmp(req->path, "/api/v1/restore/", 16u) == 0) {
        if (!ctx->restore_unlocked) {
            static const char locked[] =
                "{\"error\":\"restore_locked\",\"message\":\"Hold L+R+START on Xbox controller to unlock restore\"}";
            dxb_strbuf_t sb;
            dxb_sb_init(&sb, scratch_buf, scratch_cap);
            dxb_sb_puts(&sb, locked);
            resp->status_code  = 403;
            resp->status_text  = "Forbidden";
            resp->content_type = "application/json";
            resp->body_kind    = DXB_HTTP_BODY_STATIC;
            resp->body_ptr     = (const uint8_t *)scratch_buf;
            resp->body_len     = sb.len;
            return;
        }
        static const char slice2[] = "{\"error\":\"not_implemented\",\"message\":\"Slice 2 verify-before-write core is in src/format/oxb_sync.c; HTTP body transport wiring is pending\"}";
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, scratch_buf, scratch_cap);
        dxb_sb_puts(&sb, slice2);
        resp->status_code  = 501;
        resp->status_text  = "Not Implemented";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = sb.len;
        return;
    }

    /* Google Drive POST control endpoints */
    if (dxb_strcmp(req->method, "POST") == 0 &&
        dxb_strncmp(req->path, "/api/v1/gdrive/", 15u) == 0) {
        if (ctx->gdrive == NULL) {
            static const char unavail[] = "{\"error\":\"gdrive_unavailable\"}";
            dxb_strbuf_t sb;
            dxb_sb_init(&sb, scratch_buf, scratch_cap);
            dxb_sb_puts(&sb, unavail);
            resp->status_code  = 503;
            resp->status_text  = "Service Unavailable";
            resp->content_type = "application/json";
            resp->body_kind    = DXB_HTTP_BODY_STATIC;
            resp->body_ptr     = (const uint8_t *)scratch_buf;
            resp->body_len     = sb.len;
            return;
        }
        if (dxb_strcmp(req->path, "/api/v1/gdrive/oauth") == 0) {
            bool ok = (req->body != NULL && req->body_len > 0u) &&
                      dxb_gdrive_svc_set_oauth(ctx->gdrive, req->body, req->body_len);
            size_t n = dxb_gdrive_svc_status_json(ctx->gdrive, scratch_buf, scratch_cap);
            resp->status_code  = ok ? 200 : 400;
            resp->status_text  = ok ? "OK" : "Bad Request";
            resp->content_type = "application/json";
            resp->body_kind    = DXB_HTTP_BODY_STATIC;
            resp->body_ptr     = (const uint8_t *)scratch_buf;
            resp->body_len     = n;
            return;
        }
        if (dxb_strcmp(req->path, "/api/v1/gdrive/signin") == 0) {
            bool ok = dxb_gdrive_svc_start_signin(ctx->gdrive);
            size_t n = dxb_gdrive_svc_status_json(ctx->gdrive, scratch_buf, scratch_cap);
            resp->status_code  = ok ? 200 : 400;
            resp->status_text  = ok ? "OK" : "Bad Request";
            resp->content_type = "application/json";
            resp->body_kind    = DXB_HTTP_BODY_STATIC;
            resp->body_ptr     = (const uint8_t *)scratch_buf;
            resp->body_len     = n;
            return;
        }
        if (dxb_strcmp(req->path, "/api/v1/gdrive/backup") == 0) {
            uint32_t part_idx = 2u; /* default C: */
            /* Optional query param ?partition=<idx> */
            const char *p = req->query;
            while (p != NULL && *p != '\0') {
                const char *amp = p;
                while (*amp != '\0' && *amp != '&') amp++;
                size_t seg_len = (size_t)(amp - p);
                if (seg_len > 10u && dxb_strncmp(p, "partition=", 10u) == 0) {
                    uint64_t parsed = 0u;
                    if (parse_u64_dec(p + 10u, seg_len - 10u, &parsed) &&
                        parsed < OXOS_MAX_PARTITIONS) {
                        part_idx = (uint32_t)parsed;
                    }
                    break;
                }
                p = (*amp == '&') ? (amp + 1) : amp;
            }
            /* Optional JSON body {"partition":N} */
            if (req->body != NULL && req->body_len > 0u) {
                for (size_t i = 0u; i + 11u < req->body_len; i++) {
                    if (dxb_strncmp(req->body + i, "\"partition\"", 11u) == 0) {
                        size_t j = i + 11u;
                        while (j < req->body_len && (req->body[j] == ' ' || req->body[j] == ':')) j++;
                        size_t start = j;
                        while (j < req->body_len && req->body[j] >= '0' && req->body[j] <= '9') j++;
                        uint64_t parsed = 0u;
                        if (j > start && parse_u64_dec(req->body + start, j - start, &parsed) &&
                            parsed < OXOS_MAX_PARTITIONS) {
                            part_idx = (uint32_t)parsed;
                        }
                        break;
                    }
                }
            }
            bool ok = dxb_gdrive_svc_request_backup(ctx->gdrive, part_idx);
            size_t n = dxb_gdrive_svc_status_json(ctx->gdrive, scratch_buf, scratch_cap);
            resp->status_code  = ok ? 202 : 409;
            resp->status_text  = ok ? "Accepted" : "Conflict";
            resp->content_type = "application/json";
            resp->body_kind    = DXB_HTTP_BODY_STATIC;
            resp->body_ptr     = (const uint8_t *)scratch_buf;
            resp->body_len     = n;
            return;
        }
    }

    if (dxb_strcmp(req->method, "GET") != 0 && dxb_strcmp(req->method, "HEAD") != 0) {
        static const char msg[] = "{\"error\":\"method_not_allowed\"}";
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, scratch_buf, scratch_cap);
        dxb_sb_puts(&sb, msg);
        resp->status_code  = 405;
        resp->status_text  = "Method Not Allowed";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = sb.len;
        return;
    }

    if (dxb_strcmp(req->path, "/") == 0) {
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "text/html; charset=utf-8";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)dxb_web_ui_html;
        resp->body_len     = sizeof(dxb_web_ui_html) - 1u;
        return;
    }

    if (dxb_strcmp(req->path, "/sync") == 0) {
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "text/html; charset=utf-8";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)dxb_web_ui_sync_html;
        resp->body_len     = sizeof(dxb_web_ui_sync_html) - 1u;
        return;
    }

    if (dxb_strcmp(req->path, "/api/v1/sync/descriptor") == 0) {
        char scope[16];
        extract_scope(req->query, scope, sizeof(scope));
        size_t n = oxb_serialize_sync_descriptor_json(ctx->handoff, scope,
                                                      scratch_buf,
                                                      scratch_cap);
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = n;
        return;
    }

    if (dxb_strcmp(req->path, "/api/v1/info") == 0) {
        size_t n = oxb_serialize_info_json(ctx->handoff, ctx->ip_str, scratch_buf, scratch_cap);
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = n;
        return;
    }

    if (dxb_strcmp(req->path, "/api/v1/eeprom.bin") == 0) {
        resp->status_code   = 200;
        resp->status_text   = "OK";
        resp->content_type  = "application/octet-stream";
        resp->extra_headers = "Content-Disposition: attachment; filename=\"eeprom.bin\"\r\n";
        resp->body_kind     = DXB_HTTP_BODY_EEPROM;
        resp->body_ptr      = ctx->handoff->eeprom;
        resp->body_len      = OXOS_EEPROM_SIZE;
        return;
    }

    if (dxb_strcmp(req->path, "/api/v1/backup/manifest") == 0) {
        char scope[16];
        extract_scope(req->query, scope, sizeof(scope));
        bool sparse = !query_param_eq(req->query, "sparse", "0");
        bool lz4    = !query_param_eq(req->query, "lz4", "0");
        size_t n = oxb_serialize_manifest_json(ctx->handoff, scope, sparse, lz4, scratch_buf, scratch_cap);
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = n;
        return;
    }

    if (dxb_strcmp(req->path, "/api/v1/backup/c") == 0) {
        route_partition_backup(ctx, req, 2u, resp, scratch_buf, scratch_cap);
        return;
    }

    if (dxb_strncmp(req->path, "/api/v1/backup/partition/", 25u) == 0) {
        uint64_t idx = 0;
        const char *num = req->path + 25u;
        if (parse_u64_dec(num, dxb_strlen(num), &idx) && idx < OXOS_MAX_PARTITIONS) {
            route_partition_backup(ctx, req, (uint32_t)idx, resp, scratch_buf, scratch_cap);
            return;
        }
    }

    if (dxb_strcmp(req->path, "/api/v1/gdrive/status") == 0) {
        size_t n = dxb_gdrive_svc_status_json(ctx->gdrive, scratch_buf, scratch_cap);
        resp->status_code  = 200;
        resp->status_text  = "OK";
        resp->content_type = "application/json";
        resp->body_kind    = DXB_HTTP_BODY_STATIC;
        resp->body_ptr     = (const uint8_t *)scratch_buf;
        resp->body_len     = n;
        return;
    }

    static const char nf[] = "{\"error\":\"not_found\"}";
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, scratch_buf, scratch_cap);
    dxb_sb_puts(&sb, nf);
    resp->status_code  = 404;
    resp->status_text  = "Not Found";
    resp->content_type = "application/json";
    resp->body_kind    = DXB_HTTP_BODY_STATIC;
    resp->body_ptr     = (const uint8_t *)scratch_buf;
    resp->body_len     = sb.len;
}

size_t dxb_http_format_headers(const dxb_http_response_t *resp,
                               char *out_buf,
                               size_t out_cap) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, out_buf, out_cap);

    dxb_sb_puts(&sb, "HTTP/1.1 ");
    dxb_sb_put_i32(&sb, resp->status_code);
    dxb_sb_putc(&sb, ' ');
    dxb_sb_puts(&sb, resp->status_text != NULL ? resp->status_text : "OK");
    dxb_sb_puts(&sb, "\r\nContent-Type: ");
    dxb_sb_puts(&sb, resp->content_type != NULL ? resp->content_type : "application/octet-stream");
    dxb_sb_puts(&sb, "\r\nContent-Length: ");
    uint64_t clen = (resp->body_kind == DXB_HTTP_BODY_PARTITION) ? resp->stream_length : (uint64_t)resp->body_len;
    dxb_sb_put_u64(&sb, clen);
    dxb_sb_puts(&sb, "\r\nAccept-Ranges: bytes\r\n");

    if (resp->status_code == 206 && resp->body_kind == DXB_HTTP_BODY_PARTITION) {
        dxb_sb_puts(&sb, "Content-Range: bytes ");
        dxb_sb_put_u64(&sb, resp->stream_offset);
        dxb_sb_putc(&sb, '-');
        dxb_sb_put_u64(&sb, resp->stream_offset + resp->stream_length - 1u);
        dxb_sb_putc(&sb, '/');
        dxb_sb_put_u64(&sb, resp->total_length);
        dxb_sb_puts(&sb, "\r\n");
    }

    if (resp->extra_headers != NULL) {
        dxb_sb_puts(&sb, resp->extra_headers);
    }

    dxb_sb_puts(&sb, "Connection: close\r\n\r\n");
    return sb.len;
}
