#include "gdrive_client.h"

/* --- Minimal freestanding string / buffer / JSON helpers (zero libc, zero malloc) --- */

static void gd_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) {
        p[i] = 0u;
    }
}

static size_t gd_strlen(const char *s) {
    size_t n = 0u;
    if (s == NULL) {
        return 0u;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static size_t gd_strlcpy(char *dst, const char *src, size_t cap) {
    if (cap == 0u) {
        return 0u;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return 0u;
    }
    size_t i = 0u;
    while (src[i] != '\0' && i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
    return i;
}

static bool gd_streq(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    size_t i = 0u;
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        i++;
    }
    return a[i] == b[i];
}

static char gd_tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool gd_strncaseeq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (gd_tolower(a[i]) != gd_tolower(b[i])) {
            return false;
        }
    }
    return true;
}

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} gd_sb_t;

static void sb_init(gd_sb_t *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0u;
    if (cap > 0u) {
        buf[0] = '\0';
    }
}

static void sb_putc(gd_sb_t *sb, char c) {
    if (sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_puts(gd_sb_t *sb, const char *s) {
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        sb_putc(sb, *s++);
    }
}

static void sb_put_u64(gd_sb_t *sb, uint64_t v) {
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        sb_putc(sb, '0');
        return;
    }
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        sb_putc(sb, tmp[--n]);
    }
}

static void sb_put_json_escaped(gd_sb_t *sb, const char *s) {
    if (s == NULL) {
        return;
    }
    for (size_t i = 0; s[i] != '\0'; i++) {
        char c = s[i];
        if (c == '"' || c == '\\') {
            sb_putc(sb, '\\');
        }
        sb_putc(sb, c);
    }
}

static void sb_put_urlenc(gd_sb_t *sb, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    if (s == NULL) {
        return;
    }
    for (size_t i = 0; s[i] != '\0'; i++) {
        uint8_t c = (uint8_t)s[i];
        bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                          c == '.' || c == '~';
        if (unreserved) {
            sb_putc(sb, (char)c);
        } else {
            sb_putc(sb, '%');
            sb_putc(sb, hex[(c >> 4) & 0xFu]);
            sb_putc(sb, hex[c & 0xFu]);
        }
    }
}

/* Locate `"key":` in a flat or lightly nested JSON payload and return pointer after ':'. */
static const char *json_find_value(const char *json, size_t len, const char *key) {
    size_t klen = gd_strlen(key);
    if (json == NULL || klen == 0u || len < klen + 3u) {
        return NULL;
    }
    for (size_t i = 0; i + klen + 2u < len; i++) {
        if (json[i] != '"') {
            continue;
        }
        bool match = true;
        for (size_t j = 0; j < klen; j++) {
            if (json[i + 1u + j] != key[j]) {
                match = false;
                break;
            }
        }
        if (!match || json[i + 1u + klen] != '"') {
            continue;
        }
        size_t pos = i + 2u + klen;
        while (pos < len && (json[pos] == ' ' || json[pos] == '\t' ||
                             json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos >= len || json[pos] != ':') {
            continue;
        }
        pos++;
        while (pos < len && (json[pos] == ' ' || json[pos] == '\t' ||
                             json[pos] == '\r' || json[pos] == '\n')) {
            pos++;
        }
        if (pos < len) {
            return json + pos;
        }
    }
    return NULL;
}

static bool json_get_string(const char *json, size_t len, const char *key,
                            char *out, size_t out_cap) {
    if (out == NULL || out_cap == 0u) {
        return false;
    }
    const char *p = json_find_value(json, len, key);
    const char *end = json + len;
    if (p == NULL || p >= end || *p != '"') {
        return false;
    }
    p++;
    size_t n = 0u;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            p++;
        }
        if (n + 1u < out_cap) {
            out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    return (p < end && *p == '"');
}

static bool json_get_u32(const char *json, size_t len, const char *key, uint32_t *out) {
    const char *p = json_find_value(json, len, key);
    const char *end = json + len;
    if (p == NULL || p >= end || *p < '0' || *p > '9') {
        return false;
    }
    uint32_t v = 0u;
    while (p < end && *p >= '0' && *p <= '9') {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    *out = v;
    return true;
}

static bool parse_range_last_byte(const char *range_hdr, uint64_t *last_byte) {
    /* Expects "bytes=0-<last>" (e.g. "bytes=0-262143"). */
    if (range_hdr == NULL || range_hdr[0] == '\0') {
        return false;
    }
    const char *dash = range_hdr;
    while (*dash != '\0' && *dash != '-') {
        dash++;
    }
    if (*dash != '-') {
        return false;
    }
    dash++;
    if (*dash < '0' || *dash > '9') {
        return false;
    }
    uint64_t v = 0u;
    while (*dash >= '0' && *dash <= '9') {
        v = v * 10u + (uint64_t)(*dash - '0');
        dash++;
    }
    *last_byte = v;
    return true;
}

static bool parse_https_url(const char *url, char *host, size_t host_cap,
                            char *path, size_t path_cap) {
    const char *prefix = "https://";
    for (size_t i = 0; i < 8u; i++) {
        if (url[i] != prefix[i]) {
            return false;
        }
    }
    const char *p = url + 8u;
    size_t h = 0u;
    while (*p != '\0' && *p != '/' && *p != ':') {
        if (h + 1u >= host_cap) {
            return false;
        }
        host[h++] = *p++;
    }
    host[h] = '\0';
    if (h == 0u) {
        return false;
    }
    if (*p == ':') {
        while (*p != '\0' && *p != '/') {
            p++;
        }
    }
    if (*p == '\0') {
        gd_strlcpy(path, "/", path_cap);
    } else {
        gd_strlcpy(path, p, path_cap);
    }
    return true;
}

static int gd_do_request(dxb_gdrive_client_t *gd, const dxb_https_req_t *req,
                         dxb_https_resp_t *resp) {
    gd_zero(resp, sizeof(*resp));
    resp->body = gd->resp_buf;
    resp->body_cap = sizeof(gd->resp_buf) - 1u;
    int rc = gd->https.request(gd->https_user, req, resp);
    if (rc == 0 && resp->body_len < sizeof(gd->resp_buf)) {
        gd->resp_buf[resp->body_len] = '\0';
    }
    return rc;
}

/* --- Public API --- */

void dxb_gdrive_init(dxb_gdrive_client_t *gd,
                     const dxb_https_ops_t *https,
                     void *https_user,
                     const char *client_id,
                     const char *client_secret) {
    if (gd == NULL) {
        return;
    }
    gd_zero(gd, sizeof(*gd));
    if (https != NULL) {
        gd->https = *https;
    }
    gd->https_user = https_user;
    gd_strlcpy(gd->creds.client_id, client_id, sizeof(gd->creds.client_id));
    gd_strlcpy(gd->creds.client_secret, client_secret, sizeof(gd->creds.client_secret));
}

dxb_gdrive_err_t dxb_gdrive_device_start(dxb_gdrive_client_t *gd) {
    if (gd == NULL || gd->https.request == NULL || gd->creds.client_id[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }

    char body[512];
    gd_sb_t sb;
    sb_init(&sb, body, sizeof(body));
    sb_puts(&sb, "client_id=");
    sb_put_urlenc(&sb, gd->creds.client_id);
    sb_puts(&sb, "&scope=");
    sb_put_urlenc(&sb, DXB_GDRIVE_SCOPE);

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "oauth2.googleapis.com";
    req.port = 443u;
    req.path = "/device/code";
    req.content_type = "application/x-www-form-urlencoded";
    req.body = (const uint8_t *)body;
    req.body_len = sb.len;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code != 200) {
        return DXB_GDRIVE_ERR_HTTP;
    }

    const char *json = (const char *)resp.body;
    bool ok_dc = json_get_string(json, resp.body_len, "device_code",
                                 gd->oauth.device_code, sizeof(gd->oauth.device_code));
    bool ok_uc = json_get_string(json, resp.body_len, "user_code",
                                 gd->oauth.user_code, sizeof(gd->oauth.user_code));
    bool ok_vu = json_get_string(json, resp.body_len, "verification_url",
                                 gd->oauth.verification_url, sizeof(gd->oauth.verification_url));
    if (!ok_vu) {
        ok_vu = json_get_string(json, resp.body_len, "verification_uri",
                                gd->oauth.verification_url, sizeof(gd->oauth.verification_url));
    }
    if (!ok_dc || !ok_uc || !ok_vu) {
        return DXB_GDRIVE_ERR_PARSE;
    }

    gd->oauth.expires_in_sec = 1800u;
    gd->oauth.poll_interval_sec = 5u;
    (void)json_get_u32(json, resp.body_len, "expires_in", &gd->oauth.expires_in_sec);
    (void)json_get_u32(json, resp.body_len, "interval", &gd->oauth.poll_interval_sec);
    if (gd->oauth.poll_interval_sec == 0u) {
        gd->oauth.poll_interval_sec = 5u;
    }

    gd->oauth.state = DXB_GDRIVE_AUTH_PENDING;
    return DXB_GDRIVE_OK;
}

dxb_gdrive_err_t dxb_gdrive_device_poll(dxb_gdrive_client_t *gd) {
    if (gd == NULL || gd->https.request == NULL ||
        gd->oauth.state != DXB_GDRIVE_AUTH_PENDING ||
        gd->oauth.device_code[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }

    char body[768];
    gd_sb_t sb;
    sb_init(&sb, body, sizeof(body));
    sb_puts(&sb, "client_id=");
    sb_put_urlenc(&sb, gd->creds.client_id);
    if (gd->creds.client_secret[0] != '\0') {
        sb_puts(&sb, "&client_secret=");
        sb_put_urlenc(&sb, gd->creds.client_secret);
    }
    sb_puts(&sb, "&device_code=");
    sb_put_urlenc(&sb, gd->oauth.device_code);
    sb_puts(&sb, "&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code");

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "oauth2.googleapis.com";
    req.port = 443u;
    req.path = "/token";
    req.content_type = "application/x-www-form-urlencoded";
    req.body = (const uint8_t *)body;
    req.body_len = sb.len;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }

    const char *json = (const char *)resp.body;
    if (resp.status_code == 200) {
        if (!json_get_string(json, resp.body_len, "access_token",
                             gd->oauth.access_token, sizeof(gd->oauth.access_token))) {
            return DXB_GDRIVE_ERR_PARSE;
        }
        (void)json_get_string(json, resp.body_len, "refresh_token",
                              gd->oauth.refresh_token, sizeof(gd->oauth.refresh_token));
        gd->oauth.token_expires_in_sec = 3600u;
        (void)json_get_u32(json, resp.body_len, "expires_in", &gd->oauth.token_expires_in_sec);
        gd->oauth.state = DXB_GDRIVE_AUTH_AUTHORIZED;
        return DXB_GDRIVE_OK;
    }

    char err_code[64];
    if (json_get_string(json, resp.body_len, "error", err_code, sizeof(err_code))) {
        if (gd_streq(err_code, "authorization_pending")) {
            return DXB_GDRIVE_PENDING;
        }
        if (gd_streq(err_code, "slow_down")) {
            gd->oauth.poll_interval_sec += 5u; /* RFC 8628 Section 3.5 */
            return DXB_GDRIVE_PENDING;
        }
        if (gd_streq(err_code, "expired_token")) {
            gd->oauth.state = DXB_GDRIVE_AUTH_EXPIRED;
            return DXB_GDRIVE_ERR_EXPIRED;
        }
        if (gd_streq(err_code, "access_denied")) {
            gd->oauth.state = DXB_GDRIVE_AUTH_DENIED;
            return DXB_GDRIVE_ERR_DENIED;
        }
    }
    return DXB_GDRIVE_ERR_HTTP;
}

dxb_gdrive_err_t dxb_gdrive_refresh_token(dxb_gdrive_client_t *gd) {
    if (gd == NULL || gd->https.request == NULL ||
        gd->creds.client_id[0] == '\0' || gd->oauth.refresh_token[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }

    char body[1024];
    gd_sb_t sb;
    sb_init(&sb, body, sizeof(body));
    sb_puts(&sb, "client_id=");
    sb_put_urlenc(&sb, gd->creds.client_id);
    if (gd->creds.client_secret[0] != '\0') {
        sb_puts(&sb, "&client_secret=");
        sb_put_urlenc(&sb, gd->creds.client_secret);
    }
    sb_puts(&sb, "&refresh_token=");
    sb_put_urlenc(&sb, gd->oauth.refresh_token);
    sb_puts(&sb, "&grant_type=refresh_token");

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "oauth2.googleapis.com";
    req.port = 443u;
    req.path = "/token";
    req.content_type = "application/x-www-form-urlencoded";
    req.body = (const uint8_t *)body;
    req.body_len = sb.len;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code != 200) {
        return DXB_GDRIVE_ERR_AUTH;
    }

    const char *json = (const char *)resp.body;
    if (!json_get_string(json, resp.body_len, "access_token",
                         gd->oauth.access_token, sizeof(gd->oauth.access_token))) {
        return DXB_GDRIVE_ERR_PARSE;
    }
    (void)json_get_u32(json, resp.body_len, "expires_in", &gd->oauth.token_expires_in_sec);
    gd->oauth.state = DXB_GDRIVE_AUTH_AUTHORIZED;
    return DXB_GDRIVE_OK;
}

size_t dxb_gdrive_token_serialize_json(const dxb_gdrive_oauth_t *oauth,
                                       char *out_buf,
                                       size_t out_cap) {
    if (oauth == NULL || out_buf == NULL || out_cap == 0u) {
        return 0u;
    }
    gd_sb_t sb;
    sb_init(&sb, out_buf, out_cap);
    sb_puts(&sb, "{\"refresh_token\":\"");
    sb_put_json_escaped(&sb, oauth->refresh_token);
    sb_puts(&sb, "\",\"access_token\":\"");
    sb_put_json_escaped(&sb, oauth->access_token);
    sb_puts(&sb, "\",\"expires_in\":");
    sb_put_u64(&sb, oauth->token_expires_in_sec);
    sb_puts(&sb, "}\n");
    return sb.len;
}

bool dxb_gdrive_token_parse_json(const char *json,
                                 size_t json_len,
                                 dxb_gdrive_oauth_t *oauth) {
    if (json == NULL || oauth == NULL || json_len == 0u) {
        return false;
    }
    if (!json_get_string(json, json_len, "refresh_token",
                         oauth->refresh_token, sizeof(oauth->refresh_token)) ||
        oauth->refresh_token[0] == '\0') {
        return false;
    }
    (void)json_get_string(json, json_len, "access_token",
                          oauth->access_token, sizeof(oauth->access_token));
    (void)json_get_u32(json, json_len, "expires_in", &oauth->token_expires_in_sec);
    if (oauth->access_token[0] != '\0') {
        oauth->state = DXB_GDRIVE_AUTH_AUTHORIZED;
    }
    return true;
}

dxb_gdrive_err_t dxb_gdrive_ensure_root_folder(dxb_gdrive_client_t *gd) {
    if (gd == NULL || gd->https.request == NULL || gd->oauth.access_token[0] == '\0') {
        return DXB_GDRIVE_ERR_AUTH;
    }

    /* 1. Search for existing root DustyXBCloner folder. */
    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "GET";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = "/drive/v3/files?fields=files(id,name)&q="
               "name%3D%27DustyXBCloner%27%20and%20"
               "mimeType%3D%27application/vnd.google-apps.folder%27%20and%20"
               "%27root%27%20in%20parents%20and%20trashed%3Dfalse";
    req.bearer_token = gd->oauth.access_token;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code == 401) {
        return DXB_GDRIVE_ERR_AUTH;
    }
    if (resp.status_code != 200) {
        return DXB_GDRIVE_ERR_HTTP;
    }

    if (json_get_string((const char *)resp.body, resp.body_len, "id",
                        gd->root_folder_id, sizeof(gd->root_folder_id)) &&
        gd->root_folder_id[0] != '\0') {
        return DXB_GDRIVE_OK;
    }

    /* 2. Not found -> create root DustyXBCloner folder. */
    const char *meta = "{\"name\":\"" DXB_GDRIVE_ROOT_FOLDER_NAME
                       "\",\"mimeType\":\"application/vnd.google-apps.folder\",\"parents\":[\"root\"]}";
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = "/drive/v3/files?fields=id";
    req.content_type = "application/json; charset=UTF-8";
    req.bearer_token = gd->oauth.access_token;
    req.body = (const uint8_t *)meta;
    req.body_len = gd_strlen(meta);

    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code != 200 && resp.status_code != 201) {
        return DXB_GDRIVE_ERR_HTTP;
    }
    if (!json_get_string((const char *)resp.body, resp.body_len, "id",
                         gd->root_folder_id, sizeof(gd->root_folder_id)) ||
        gd->root_folder_id[0] == '\0') {
        return DXB_GDRIVE_ERR_PARSE;
    }
    return DXB_GDRIVE_OK;
}

dxb_gdrive_err_t dxb_gdrive_upload_begin(dxb_gdrive_client_t *gd,
                                         const char *filename,
                                         const char *mime_type,
                                         uint64_t total_size,
                                         dxb_gdrive_upload_t *up) {
    if (gd == NULL || up == NULL || filename == NULL || filename[0] == '\0' ||
        gd->https.request == NULL || gd->oauth.access_token[0] == '\0' ||
        gd->root_folder_id[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }
    gd_zero(up, sizeof(*up));

    char meta[512];
    gd_sb_t sb;
    sb_init(&sb, meta, sizeof(meta));
    sb_puts(&sb, "{\"name\":\"");
    sb_put_json_escaped(&sb, filename);
    sb_puts(&sb, "\",\"parents\":[\"");
    sb_put_json_escaped(&sb, gd->root_folder_id);
    sb_puts(&sb, "\"]");
    if (mime_type != NULL && mime_type[0] != '\0') {
        sb_puts(&sb, ",\"mimeType\":\"");
        sb_put_json_escaped(&sb, mime_type);
        sb_puts(&sb, "\"");
    }
    sb_puts(&sb, "}");

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = "/upload/drive/v3/files?uploadType=resumable";
    req.content_type = "application/json; charset=UTF-8";
    req.bearer_token = gd->oauth.access_token;
    req.body = (const uint8_t *)meta;
    req.body_len = sb.len;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code == 401) {
        return DXB_GDRIVE_ERR_AUTH;
    }
    if (resp.status_code != 200 && resp.status_code != 201) {
        return DXB_GDRIVE_ERR_HTTP;
    }
    if (!parse_https_url(resp.location, up->upload_host, sizeof(up->upload_host),
                         up->upload_path, sizeof(up->upload_path))) {
        return DXB_GDRIVE_ERR_PARSE;
    }

    up->total_size = total_size;
    up->offset = 0u;
    up->active = true;
    up->complete = false;
    return DXB_GDRIVE_OK;
}

dxb_gdrive_err_t dxb_gdrive_upload_chunk(dxb_gdrive_client_t *gd,
                                         dxb_gdrive_upload_t *up,
                                         const uint8_t *chunk,
                                         size_t chunk_len) {
    if (gd == NULL || up == NULL || !up->active || up->complete ||
        chunk == NULL || chunk_len == 0u || up->offset + chunk_len > up->total_size) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    bool is_final = (up->offset + chunk_len == up->total_size);
    if (!is_final && (chunk_len % DXB_GDRIVE_CHUNK_ALIGN) != 0u) {
        return DXB_GDRIVE_ERR_ALIGN;
    }

    char cr[96];
    gd_sb_t sb;
    sb_init(&sb, cr, sizeof(cr));
    sb_puts(&sb, "bytes ");
    sb_put_u64(&sb, up->offset);
    sb_putc(&sb, '-');
    sb_put_u64(&sb, up->offset + (uint64_t)chunk_len - 1u);
    sb_putc(&sb, '/');
    sb_put_u64(&sb, up->total_size);

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "PUT";
    req.host = up->upload_host;
    req.port = 443u;
    req.path = up->upload_path;
    req.content_type = "application/octet-stream";
    req.content_range = cr;
    req.body = chunk;
    req.body_len = chunk_len;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code == 308) {
        uint64_t last = 0u;
        if (parse_range_last_byte(resp.range_hdr, &last)) {
            up->offset = last + 1u;
        } else {
            up->offset += (uint64_t)chunk_len;
        }
        return DXB_GDRIVE_OK;
    }
    if (resp.status_code == 200 || resp.status_code == 201) {
        (void)json_get_string((const char *)resp.body, resp.body_len, "id",
                              up->file_id, sizeof(up->file_id));
        up->offset = up->total_size;
        up->complete = true;
        up->active = false;
        return DXB_GDRIVE_OK;
    }
    return DXB_GDRIVE_ERR_HTTP;
}

dxb_gdrive_err_t dxb_gdrive_upload_query_resume(dxb_gdrive_client_t *gd,
                                                dxb_gdrive_upload_t *up) {
    if (gd == NULL || up == NULL || !up->active) {
        return DXB_GDRIVE_ERR_INVALID;
    }

    char cr[64];
    gd_sb_t sb;
    sb_init(&sb, cr, sizeof(cr));
    sb_puts(&sb, "bytes */");
    sb_put_u64(&sb, up->total_size);

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "PUT";
    req.host = up->upload_host;
    req.port = 443u;
    req.path = up->upload_path;
    req.content_range = cr;
    req.body = NULL;
    req.body_len = 0u;

    dxb_https_resp_t resp;
    if (gd_do_request(gd, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code == 308) {
        uint64_t last = 0u;
        if (parse_range_last_byte(resp.range_hdr, &last)) {
            up->offset = last + 1u;
        } else {
            up->offset = 0u;
        }
        return DXB_GDRIVE_OK;
    }
    if (resp.status_code == 200 || resp.status_code == 201) {
        (void)json_get_string((const char *)resp.body, resp.body_len, "id",
                              up->file_id, sizeof(up->file_id));
        up->offset = up->total_size;
        up->complete = true;
        up->active = false;
        return DXB_GDRIVE_OK;
    }
    return DXB_GDRIVE_ERR_HTTP;
}

dxb_gdrive_err_t dxb_gdrive_download_range(dxb_gdrive_client_t *gd,
                                           const char *file_id,
                                           uint64_t start,
                                           uint64_t end_inclusive,
                                           uint8_t *out_buf,
                                           size_t out_cap,
                                           size_t *out_len) {
    if (gd == NULL || file_id == NULL || file_id[0] == '\0' ||
        out_buf == NULL || out_cap == 0u || out_len == NULL ||
        end_inclusive < start || gd->oauth.access_token[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }

    char path[256];
    gd_sb_t sb;
    sb_init(&sb, path, sizeof(path));
    sb_puts(&sb, "/drive/v3/files/");
    sb_puts(&sb, file_id);
    sb_puts(&sb, "?alt=media");

    char range[64];
    sb_init(&sb, range, sizeof(range));
    sb_puts(&sb, "bytes=");
    sb_put_u64(&sb, start);
    sb_putc(&sb, '-');
    sb_put_u64(&sb, end_inclusive);

    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "GET";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = path;
    req.bearer_token = gd->oauth.access_token;
    req.range_hdr = range;

    dxb_https_resp_t resp;
    gd_zero(&resp, sizeof(resp));
    resp.body = out_buf;
    resp.body_cap = out_cap;
    if (gd->https.request(gd->https_user, &req, &resp) != 0) {
        return DXB_GDRIVE_ERR_NET;
    }
    if (resp.status_code == 401) {
        return DXB_GDRIVE_ERR_AUTH;
    }
    if (resp.status_code != 200 && resp.status_code != 206) {
        return DXB_GDRIVE_ERR_HTTP;
    }
    *out_len = resp.body_len;
    return DXB_GDRIVE_OK;
}

/* --- Default HTTP/1.1 over dxb_tls_client_t adapter (zero malloc) --- */

static void parse_http_headers(const char *hdr, size_t hdr_len, dxb_https_resp_t *resp) {
    /* Status line: "HTTP/1.1 200 OK\r\n" */
    size_t i = 0u;
    while (i < hdr_len && hdr[i] != ' ') {
        i++;
    }
    while (i < hdr_len && hdr[i] == ' ') {
        i++;
    }
    int code = 0;
    for (int d = 0; d < 3 && i < hdr_len && hdr[i] >= '0' && hdr[i] <= '9'; d++, i++) {
        code = code * 10 + (hdr[i] - '0');
    }
    resp->status_code = code;

    while (i < hdr_len) {
        while (i < hdr_len && hdr[i] != '\n') {
            i++;
        }
        if (i >= hdr_len) {
            break;
        }
        i++; /* start of next header line */
        size_t line_start = i;
        while (i < hdr_len && hdr[i] != '\r' && hdr[i] != '\n') {
            i++;
        }
        size_t line_len = i - line_start;
        if (line_len == 0u) {
            break;
        }
        const char *line = hdr + line_start;
        if (line_len > 9u && gd_strncaseeq(line, "location:", 9u)) {
            size_t v = 9u;
            while (v < line_len && line[v] == ' ') {
                v++;
            }
            size_t n = line_len - v;
            if (n >= sizeof(resp->location)) {
                n = sizeof(resp->location) - 1u;
            }
            for (size_t k = 0; k < n; k++) {
                resp->location[k] = line[v + k];
            }
            resp->location[n] = '\0';
        } else if (line_len > 6u && gd_strncaseeq(line, "range:", 6u)) {
            size_t v = 6u;
            while (v < line_len && line[v] == ' ') {
                v++;
            }
            size_t n = line_len - v;
            if (n >= sizeof(resp->range_hdr)) {
                n = sizeof(resp->range_hdr) - 1u;
            }
            for (size_t k = 0; k < n; k++) {
                resp->range_hdr[k] = line[v + k];
            }
            resp->range_hdr[n] = '\0';
        }
    }
}

int dxb_https_over_tls_request(void *tls_client_ptr,
                               const dxb_https_req_t *req,
                               dxb_https_resp_t *resp) {
    dxb_tls_client_t *cli = (dxb_tls_client_t *)tls_client_ptr;
    if (cli == NULL || req == NULL || resp == NULL) {
        return -1;
    }
    if (dxb_tls_connect(cli, req->host, req->port) != DXB_TLS_OK) {
        return -1;
    }

    char hdr[1536];
    gd_sb_t sb;
    sb_init(&sb, hdr, sizeof(hdr));
    sb_puts(&sb, req->method);
    sb_putc(&sb, ' ');
    sb_puts(&sb, req->path);
    sb_puts(&sb, " HTTP/1.1\r\nHost: ");
    sb_puts(&sb, req->host);
    sb_puts(&sb, "\r\nConnection: close\r\nContent-Length: ");
    sb_put_u64(&sb, (uint64_t)req->body_len);
    sb_puts(&sb, "\r\n");
    if (req->content_type != NULL) {
        sb_puts(&sb, "Content-Type: ");
        sb_puts(&sb, req->content_type);
        sb_puts(&sb, "\r\n");
    }
    if (req->bearer_token != NULL) {
        sb_puts(&sb, "Authorization: Bearer ");
        sb_puts(&sb, req->bearer_token);
        sb_puts(&sb, "\r\n");
    }
    if (req->content_range != NULL) {
        sb_puts(&sb, "Content-Range: ");
        sb_puts(&sb, req->content_range);
        sb_puts(&sb, "\r\n");
    }
    if (req->range_hdr != NULL) {
        sb_puts(&sb, "Range: ");
        sb_puts(&sb, req->range_hdr);
        sb_puts(&sb, "\r\n");
    }
    sb_puts(&sb, "\r\n");

    if (dxb_tls_write_all(cli, (const uint8_t *)hdr, sb.len) < 0) {
        dxb_tls_close(cli);
        return -1;
    }
    if (req->body_len > 0u && dxb_tls_write_all(cli, req->body, req->body_len) < 0) {
        dxb_tls_close(cli);
        return -1;
    }

    /* Read HTTP response headers then body (Connection: close). */
    char rhdr[2048];
    size_t rlen = 0u;
    bool hdr_done = false;
    resp->body_len = 0u;

    for (;;) {
        uint8_t tmp[512];
        int n = dxb_tls_read(cli, tmp, sizeof(tmp));
        if (n < 0) {
            dxb_tls_close(cli);
            return -1;
        }
        if (n == 0) {
            break;
        }
        size_t off = 0u;
        if (!hdr_done) {
            while (off < (size_t)n && rlen < sizeof(rhdr)) {
                rhdr[rlen++] = (char)tmp[off++];
                if (rlen >= 4u &&
                    rhdr[rlen - 4u] == '\r' && rhdr[rlen - 3u] == '\n' &&
                    rhdr[rlen - 2u] == '\r' && rhdr[rlen - 1u] == '\n') {
                    hdr_done = true;
                    parse_http_headers(rhdr, rlen, resp);
                    break;
                }
            }
        }
        if (hdr_done && resp->body != NULL) {
            while (off < (size_t)n && resp->body_len < resp->body_cap) {
                resp->body[resp->body_len++] = tmp[off++];
            }
        }
    }

    dxb_tls_close(cli);
    return hdr_done ? 0 : -1;
}
