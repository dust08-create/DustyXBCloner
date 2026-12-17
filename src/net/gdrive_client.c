#include "gdrive_client.h"
#include "../format/oxb_sync.h"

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

/* Shift-subtract divide-by-10: a raw 64-bit % or / on 32-bit x86
 * with -nostdlib would pull in __udivdi3/__umoddi3 from libgcc. */
static uint64_t gd_u64_divmod10(uint64_t n, uint32_t *rem_out) {
    uint64_t q = 0u;
    uint32_t r = 0u;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | (uint32_t)((n >> i) & 1u);
        if (r >= 10u) {
            r -= 10u;
            q |= (1ULL << i);
        }
    }
    *rem_out = r;
    return q;
}

static void sb_put_u64(gd_sb_t *sb, uint64_t v) {
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        sb_putc(sb, '0');
        return;
    }
    while (v > 0u && n < sizeof(tmp)) {
        uint32_t rem = 0u;
        v = gd_u64_divmod10(v, &rem);
        tmp[n++] = (char)('0' + rem);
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

dxb_gdrive_err_t dxb_gdrive_upload_begin_in_folder(dxb_gdrive_client_t *gd,
                                                   const char *parent_id,
                                                   const char *filename,
                                                   const char *mime_type,
                                                   uint64_t total_size,
                                                   dxb_gdrive_upload_t *up) {
    if (gd == NULL || up == NULL || filename == NULL || filename[0] == '\0' ||
        parent_id == NULL || parent_id[0] == '\0' ||
        gd->https.request == NULL || gd->oauth.access_token[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }
    gd_zero(up, sizeof(*up));

    char meta[512];
    gd_sb_t sb;
    sb_init(&sb, meta, sizeof(meta));
    sb_puts(&sb, "{\"name\":\"");
    sb_put_json_escaped(&sb, filename);
    sb_puts(&sb, "\",\"parents\":[\"");
    sb_put_json_escaped(&sb, parent_id);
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

dxb_gdrive_err_t dxb_gdrive_upload_begin(dxb_gdrive_client_t *gd,
                                         const char *filename,
                                         const char *mime_type,
                                         uint64_t total_size,
                                         dxb_gdrive_upload_t *up) {
    if (gd == NULL || gd->root_folder_id[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }
    return dxb_gdrive_upload_begin_in_folder(gd, gd->root_folder_id, filename,
                                             mime_type, total_size, up);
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

/* --- Storage quota, restore space, multi-console layout --- */

/* Parse an unsigned integer that Drive may encode as a JSON string
 * ("16106127360") or a bare number. Overflow-checked without any
 * 64-bit division. Returns false if absent or malformed. */
static bool json_get_u64_flex(const char *json, size_t len, const char *key,
                              uint64_t *out) {
    const char *p = json_find_value(json, len, key);
    const char *end = json + len;
    if (p == NULL || p >= end) {
        return false;
    }
    bool quoted = (*p == '"');
    if (quoted) {
        p++;
    }
    if (p >= end || *p < '0' || *p > '9') {
        return false;
    }
    uint64_t v = 0u;
    while (p < end && *p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(*p - '0');
        /* (2^64-1)/10 = 1844674407370955161 remainder 5. */
        if (v > 1844674407370955161ULL ||
            (v == 1844674407370955161ULL && d > 5u)) {
            return false;
        }
        v = v * 10u + d;
        p++;
    }
    if (quoted && (p >= end || *p != '"')) {
        return false;
    }
    *out = v;
    return true;
}

dxb_gdrive_err_t dxb_gdrive_parse_quota(const char *json, size_t json_len,
                                        uint64_t needed_bytes,
                                        uint64_t margin_bytes,
                                        dxb_gdrive_quota_t *quota_out) {
    if (json == NULL || json_len == 0u) {
        return DXB_GDRIVE_ERR_PARSE;
    }
    /* Scope the search to the storageQuota object when present so an
     * unrelated "limit"/"usage" elsewhere cannot be picked up. */
    const char *scope = json_find_value(json, json_len, "storageQuota");
    size_t scope_len = json_len;
    if (scope != NULL) {
        scope_len = json_len - (size_t)(scope - json);
    } else {
        scope = json;
    }
    uint64_t usage = 0u;
    uint64_t limit = 0u;
    if (!json_get_u64_flex(scope, scope_len, "usage", &usage)) {
        return DXB_GDRIVE_ERR_PARSE;
    }
    bool has_limit = json_get_u64_flex(scope, scope_len, "limit", &limit);
    if (!has_limit && json_find_value(scope, scope_len, "limit") != NULL) {
        return DXB_GDRIVE_ERR_PARSE; /* present but malformed/overflowing */
    }
    bool unlimited = !has_limit || limit == 0u;
    uint64_t remaining = (!unlimited && limit > usage) ? limit - usage : 0u;
    if (quota_out != NULL) {
        quota_out->limit = unlimited ? 0u : limit;
        quota_out->usage = usage;
        quota_out->remaining = remaining;
        quota_out->unlimited = unlimited;
    }
    if (unlimited) {
        return DXB_GDRIVE_OK;
    }
    if (needed_bytes > UINT64_MAX - margin_bytes) {
        return DXB_GDRIVE_ERR_QUOTA; /* cannot ever fit */
    }
    return remaining >= needed_bytes + margin_bytes ? DXB_GDRIVE_OK
                                                     : DXB_GDRIVE_ERR_QUOTA;
}

dxb_gdrive_err_t dxb_gdrive_check_quota(dxb_gdrive_client_t *gd,
                                        uint64_t needed_bytes,
                                        uint64_t margin_bytes,
                                        dxb_gdrive_quota_t *quota_out) {
    if (gd == NULL || gd->https.request == NULL ||
        gd->oauth.access_token[0] == '\0') {
        return DXB_GDRIVE_ERR_AUTH;
    }
    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "GET";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = "/drive/v3/about?fields=storageQuota";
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
    return dxb_gdrive_parse_quota((const char *)resp.body, resp.body_len,
                                  needed_bytes, margin_bytes, quota_out);
}

/* "C", "C:", "c" or "Partition2" -> partition index, or -1. */
static int partition_index_from_label(const char *label) {
    if (label == NULL || label[0] == '\0') {
        return -1;
    }
    const char *p = label;
    const char *prefix = "Partition";
    size_t i = 0u;
    while (prefix[i] != '\0' && gd_tolower(p[i]) == gd_tolower(prefix[i])) {
        i++;
    }
    if (prefix[i] == '\0') {
        p += i;
        if (*p < '0' || *p > '9') {
            return -1;
        }
        int v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            if (v > 14) {
                return -1;
            }
            p++;
        }
        return *p == '\0' ? v : -1;
    }
    char c = gd_tolower(label[0]);
    if (label[1] != '\0' && !(label[1] == ':' && label[2] == '\0')) {
        return -1;
    }
    switch (c) {
        case 'e': return 1;
        case 'c': return 2;
        case 'x': return 3;
        case 'y': return 4;
        case 'z': return 5;
        case 'f': return 6;
        case 'g': return 7;
        default: return -1;
    }
}

dxb_gdrive_err_t dxb_gdrive_check_restore_space(
    const char *manifest_json, size_t manifest_len,
    const oxos_handoff_block_t *handoff) {
    if (manifest_json == NULL || manifest_len == 0u || handoff == NULL) {
        return DXB_GDRIVE_ERR_PARSE;
    }
    const char *arr = json_find_value(manifest_json, manifest_len, "partitions");
    const char *end = manifest_json + manifest_len;
    if (arr == NULL || arr >= end || *arr != '[') {
        return DXB_GDRIVE_ERR_PARSE;
    }
    uint64_t sum_required = 0u;
    uint64_t sum_target = 0u;
    uint32_t seen_mask = 0u;
    size_t count = 0u;
    const char *p = arr + 1;
    while (p < end && *p != ']') {
        if (*p != '{') {
            p++;
            continue;
        }
        /* Find this object's closing brace (strings in a manifest
         * partition entry never contain braces). */
        const char *obj = p;
        int depth = 0;
        while (p < end) {
            if (*p == '{') {
                depth++;
            } else if (*p == '}') {
                depth--;
                if (depth == 0) {
                    p++;
                    break;
                }
            }
            p++;
        }
        if (depth != 0) {
            return DXB_GDRIVE_ERR_PARSE;
        }
        size_t obj_len = (size_t)(p - obj);
        uint32_t index = 0u;
        bool has_index = json_get_u32(obj, obj_len, "index", &index) ||
                         json_get_u32(obj, obj_len, "partition_index", &index);
        char label[24];
        bool has_label = json_get_string(obj, obj_len, "label", label,
                                         sizeof(label));
        if (has_label) {
            int from_label = partition_index_from_label(label);
            if (from_label < 0 ||
                (has_index && (uint32_t)from_label != index)) {
                return DXB_GDRIVE_ERR_PARSE;
            }
            index = (uint32_t)from_label;
            has_index = true;
        }
        uint64_t required = 0u;
        bool has_required =
            json_get_u64_flex(obj, obj_len, "length_bytes", &required) ||
            json_get_u64_flex(obj, obj_len, "required_bytes", &required) ||
            json_get_u64_flex(obj, obj_len, "size_bytes", &required);
        if (!has_index || !has_required || index >= OXOS_MAX_PARTITIONS ||
            (seen_mask & (1u << index)) != 0u) {
            return DXB_GDRIVE_ERR_PARSE;
        }
        seen_mask |= (1u << index);
        count++;

        const oxos_partition_entry_t *target = NULL;
        for (uint32_t i = 0u; i < OXOS_MAX_PARTITIONS; i++) {
            if (handoff->partitions[i].partition_index == index &&
                (handoff->partitions[i].flags & OXOS_PART_FLAG_PRESENT) != 0u) {
                target = &handoff->partitions[i];
                break;
            }
        }
        if (target == NULL ||
            (target->flags & OXOS_PART_FLAG_READABLE) == 0u ||
            target->length_bytes < required) {
            return DXB_GDRIVE_ERR_SPACE;
        }
        sum_required = required > UINT64_MAX - sum_required
                           ? UINT64_MAX
                           : sum_required + required;
        sum_target = target->length_bytes > UINT64_MAX - sum_target
                         ? UINT64_MAX
                         : sum_target + target->length_bytes;
    }
    if (count == 0u) {
        return DXB_GDRIVE_ERR_PARSE;
    }
    uint64_t total = 0u;
    if (json_get_u64_flex(manifest_json, manifest_len, "total_bytes", &total) ||
        json_get_u64_flex(manifest_json, manifest_len, "total_length_bytes",
                          &total)) {
        if (total < sum_required) {
            return DXB_GDRIVE_ERR_PARSE; /* inconsistent manifest */
        }
        if (total > sum_target) {
            return DXB_GDRIVE_ERR_SPACE;
        }
    }
    return DXB_GDRIVE_OK;
}

static bool gd_is_hex(const char *s, size_t min_len, size_t max_len) {
    if (s == NULL) {
        return false;
    }
    size_t n = gd_strlen(s);
    if (n < min_len || n > max_len) {
        return false;
    }
    for (size_t i = 0u; i < n; i++) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool dxb_gdrive_console_id(const uint8_t *eeprom, size_t eeprom_len,
                           char *out, size_t out_cap) {
    if (eeprom == NULL || eeprom_len == 0u || out == NULL ||
        out_cap < DXB_GDRIVE_CONSOLE_ID_MAX) {
        return false;
    }
    static const char domain[] = "DustyXBCloner/console-id/v1";
    static const char hex[] = "0123456789abcdef";
    oxb_sha256_ctx_t ctx;
    oxb_sha256_init(&ctx);
    oxb_sha256_update(&ctx, (const uint8_t *)domain, sizeof(domain));
    oxb_sha256_update(&ctx, eeprom, eeprom_len);
    uint8_t digest[OXB_SHA256_DIGEST_SIZE];
    oxb_sha256_final(&ctx, digest);
    for (size_t i = 0u; i < 16u; i++) {
        out[2u * i] = hex[(digest[i] >> 4) & 0xFu];
        out[2u * i + 1u] = hex[digest[i] & 0xFu];
    }
    out[32] = '\0';
    return true;
}

static const char *gd_partition_label(uint32_t index) {
    switch (index) {
        case 1u: return "E";
        case 2u: return "C";
        case 3u: return "X";
        case 4u: return "Y";
        case 5u: return "Z";
        case 6u: return "F";
        case 7u: return "G";
        default: return "?";
    }
}

size_t dxb_gdrive_format_console_json(char *out, size_t out_cap,
                                      const char *console_id,
                                      uint32_t ram_mb,
                                      const char *kernel_version,
                                      const oxos_handoff_block_t *handoff) {
    if (out == NULL || out_cap == 0u || !gd_is_hex(console_id, 16u, 32u)) {
        return 0u;
    }
    gd_sb_t sb;
    sb_init(&sb, out, out_cap);
    sb_puts(&sb, "{\"console_id\":\"");
    sb_puts(&sb, console_id);
    sb_puts(&sb, "\",\"ram_mb\":");
    sb_put_u64(&sb, ram_mb);
    sb_puts(&sb, ",\"kernel_version\":\"");
    sb_put_json_escaped(&sb, kernel_version != NULL ? kernel_version : "");
    sb_puts(&sb, "\",\"partitions\":[");
    bool first = true;
    if (handoff != NULL) {
        for (uint32_t i = 0u; i < OXOS_MAX_PARTITIONS; i++) {
            const oxos_partition_entry_t *pe = &handoff->partitions[i];
            if ((pe->flags & OXOS_PART_FLAG_PRESENT) == 0u) {
                continue;
            }
            if (!first) {
                sb_putc(&sb, ',');
            }
            first = false;
            sb_puts(&sb, "{\"index\":");
            sb_put_u64(&sb, pe->partition_index);
            sb_puts(&sb, ",\"label\":\"");
            sb_puts(&sb, gd_partition_label(pe->partition_index));
            sb_puts(&sb, "\",\"length_bytes\":");
            sb_put_u64(&sb, pe->length_bytes);
            sb_putc(&sb, '}');
        }
    }
    sb_puts(&sb, "]}\n");
    /* gd_sb_t drops overflow silently; treat a full buffer as an
     * error rather than uploading truncated JSON. */
    if (sb.len + 1u >= out_cap) {
        out[0] = '\0';
        return 0u;
    }
    return sb.len;
}

bool dxb_gdrive_blob_name(const char *sha256_hex, char *out, size_t out_cap) {
    if (out == NULL || out_cap < DXB_GDRIVE_BLOB_NAME_MAX ||
        !gd_is_hex(sha256_hex, 64u, 64u)) {
        return false;
    }
    for (size_t i = 0u; i < 64u; i++) {
        out[i] = gd_tolower(sha256_hex[i]);
    }
    gd_strlcpy(out + 64, ".oxc", out_cap - 64u);
    return true;
}

/* Names/ids interpolated into a Drive query must not be able to
 * break out of the quoted string. */
static bool gd_query_safe(const char *s) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; s[i] != '\0'; i++) {
        if (s[i] == '\'' || s[i] == '\\' || (uint8_t)s[i] < 0x20u) {
            return false;
        }
    }
    return true;
}

static dxb_gdrive_err_t gd_search_first_id(dxb_gdrive_client_t *gd,
                                           const char *query,
                                           char *id_out, size_t id_cap,
                                           bool *found_out) {
    char path[1024];
    gd_sb_t sb;
    sb_init(&sb, path, sizeof(path));
    sb_puts(&sb, "/drive/v3/files?fields=files(id,name,modifiedTime)&q=");
    sb_put_urlenc(&sb, query);
    if (sb.len + 1u >= sizeof(path)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "GET";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = path;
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
    *found_out = json_get_string((const char *)resp.body, resp.body_len, "id",
                                 id_out, id_cap) &&
                 id_out[0] != '\0';
    return DXB_GDRIVE_OK;
}

dxb_gdrive_err_t dxb_gdrive_ensure_folder(dxb_gdrive_client_t *gd,
                                          const char *parent_id,
                                          const char *name,
                                          char *id_out, size_t id_cap) {
    if (gd == NULL || gd->https.request == NULL ||
        gd->oauth.access_token[0] == '\0' || id_out == NULL || id_cap == 0u ||
        !gd_query_safe(parent_id) || !gd_query_safe(name)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    char query[512];
    gd_sb_t sb;
    sb_init(&sb, query, sizeof(query));
    sb_puts(&sb, "name='");
    sb_puts(&sb, name);
    sb_puts(&sb, "' and mimeType='application/vnd.google-apps.folder' and '");
    sb_puts(&sb, parent_id);
    sb_puts(&sb, "' in parents and trashed=false");
    if (sb.len + 1u >= sizeof(query)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    bool found = false;
    dxb_gdrive_err_t rc = gd_search_first_id(gd, query, id_out, id_cap, &found);
    if (rc != DXB_GDRIVE_OK || found) {
        return rc;
    }
    char meta[512];
    sb_init(&sb, meta, sizeof(meta));
    sb_puts(&sb, "{\"name\":\"");
    sb_put_json_escaped(&sb, name);
    sb_puts(&sb, "\",\"mimeType\":\"application/vnd.google-apps.folder\","
                 "\"parents\":[\"");
    sb_put_json_escaped(&sb, parent_id);
    sb_puts(&sb, "\"]}");
    if (sb.len + 1u >= sizeof(meta)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "POST";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = "/drive/v3/files?fields=id";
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
    if (!json_get_string((const char *)resp.body, resp.body_len, "id", id_out,
                         id_cap) ||
        id_out[0] == '\0') {
        return DXB_GDRIVE_ERR_PARSE;
    }
    return DXB_GDRIVE_OK;
}

dxb_gdrive_err_t dxb_gdrive_ensure_console_layout(
    dxb_gdrive_client_t *gd, const char *console_id,
    const char *timestamp, dxb_gdrive_layout_t *layout_out) {
    if (gd == NULL || layout_out == NULL ||
        gd->root_folder_id[0] == '\0' || !gd_is_hex(console_id, 16u, 32u) ||
        timestamp == NULL || timestamp[0] == '\0') {
        return DXB_GDRIVE_ERR_INVALID;
    }
    for (size_t i = 0u; timestamp[i] != '\0'; i++) {
        char c = timestamp[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') || c == '-' || c == '_' ||
                  c == '.';
        if (!ok) {
            return DXB_GDRIVE_ERR_INVALID;
        }
    }
    gd_zero(layout_out, sizeof(*layout_out));
    dxb_gdrive_err_t rc = dxb_gdrive_ensure_folder(
        gd, gd->root_folder_id, "consoles", layout_out->consoles_id,
        sizeof(layout_out->consoles_id));
    if (rc == DXB_GDRIVE_OK) {
        rc = dxb_gdrive_ensure_folder(gd, layout_out->consoles_id, console_id,
                                      layout_out->console_id_folder,
                                      sizeof(layout_out->console_id_folder));
    }
    if (rc == DXB_GDRIVE_OK) {
        rc = dxb_gdrive_ensure_folder(gd, layout_out->console_id_folder,
                                      "checkpoints",
                                      layout_out->checkpoints_id,
                                      sizeof(layout_out->checkpoints_id));
    }
    if (rc == DXB_GDRIVE_OK) {
        rc = dxb_gdrive_ensure_folder(gd, layout_out->checkpoints_id,
                                      timestamp, layout_out->checkpoint_id,
                                      sizeof(layout_out->checkpoint_id));
    }
    if (rc == DXB_GDRIVE_OK) {
        rc = dxb_gdrive_ensure_folder(gd, gd->root_folder_id, "blobs",
                                      layout_out->blobs_id,
                                      sizeof(layout_out->blobs_id));
    }
    return rc;
}

dxb_gdrive_err_t dxb_gdrive_find_blob(dxb_gdrive_client_t *gd,
                                      const char *blobs_id,
                                      const char *sha256_hex,
                                      char *id_out, size_t id_cap,
                                      bool *found_out) {
    char blob_name[DXB_GDRIVE_BLOB_NAME_MAX];
    if (gd == NULL || gd->https.request == NULL ||
        gd->oauth.access_token[0] == '\0' || id_out == NULL || id_cap == 0u ||
        found_out == NULL || !gd_query_safe(blobs_id) ||
        !dxb_gdrive_blob_name(sha256_hex, blob_name, sizeof(blob_name))) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    char query[384];
    gd_sb_t sb;
    sb_init(&sb, query, sizeof(query));
    sb_puts(&sb, "name='");
    sb_puts(&sb, blob_name);
    sb_puts(&sb, "' and '");
    sb_puts(&sb, blobs_id);
    sb_puts(&sb, "' in parents and trashed=false");
    if (sb.len + 1u >= sizeof(query)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    id_out[0] = '\0';
    return gd_search_first_id(gd, query, id_out, id_cap, found_out);
}

dxb_gdrive_err_t dxb_gdrive_upload_blob_if_missing(
    dxb_gdrive_client_t *gd, const char *blobs_id, const char *sha256_hex,
    const uint8_t *data, size_t data_len, bool *skipped_out) {
    if (data == NULL || data_len == 0u || skipped_out == NULL) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    char existing_id[DXB_GDRIVE_ID_MAX];
    bool found = false;
    dxb_gdrive_err_t rc = dxb_gdrive_find_blob(
        gd, blobs_id, sha256_hex, existing_id, sizeof(existing_id), &found);
    if (rc != DXB_GDRIVE_OK) {
        return rc;
    }
    *skipped_out = found;
    if (found) {
        return DXB_GDRIVE_OK;
    }
    char blob_name[DXB_GDRIVE_BLOB_NAME_MAX];
    (void)dxb_gdrive_blob_name(sha256_hex, blob_name, sizeof(blob_name));
    dxb_gdrive_upload_t up;
    rc = dxb_gdrive_upload_begin_in_folder(gd, blobs_id, blob_name,
                                           "application/octet-stream",
                                           (uint64_t)data_len, &up);
    if (rc != DXB_GDRIVE_OK) {
        return rc;
    }
    size_t offset = 0u;
    while (offset < data_len) {
        size_t chunk = data_len - offset;
        if (chunk > DXB_GDRIVE_CHUNK_ALIGN) {
            chunk = DXB_GDRIVE_CHUNK_ALIGN;
        }
        rc = dxb_gdrive_upload_chunk(gd, &up, data + offset, chunk);
        if (rc != DXB_GDRIVE_OK) {
            return rc;
        }
        offset += chunk;
    }
    return up.complete ? DXB_GDRIVE_OK : DXB_GDRIVE_ERR_HTTP;
}

dxb_gdrive_err_t dxb_gdrive_upload_console_json(
    dxb_gdrive_client_t *gd, const char *console_folder_id,
    const char *console_id, uint32_t ram_mb, const char *kernel_version,
    const oxos_handoff_block_t *handoff) {
    char json[1024];
    size_t len = dxb_gdrive_format_console_json(json, sizeof(json), console_id,
                                                ram_mb, kernel_version,
                                                handoff);
    if (len == 0u) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    dxb_gdrive_upload_t up;
    dxb_gdrive_err_t rc = dxb_gdrive_upload_begin_in_folder(
        gd, console_folder_id, "console.json", "application/json",
        (uint64_t)len, &up);
    if (rc != DXB_GDRIVE_OK) {
        return rc;
    }
    rc = dxb_gdrive_upload_chunk(gd, &up, (const uint8_t *)json, len);
    if (rc != DXB_GDRIVE_OK) {
        return rc;
    }
    return up.complete ? DXB_GDRIVE_OK : DXB_GDRIVE_ERR_HTTP;
}

static int gd_strcmp(const char *a, const char *b) {
    size_t i = 0u;
    while (a[i] != '\0' && a[i] == b[i]) {
        i++;
    }
    return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
}

void dxb_gdrive_sort_entries_newest_first(dxb_gdrive_entry_t *entries,
                                          size_t count) {
    if (entries == NULL) {
        return;
    }
    for (size_t i = 1u; i < count; i++) {
        dxb_gdrive_entry_t tmp = entries[i];
        size_t j = i;
        while (j > 0u) {
            int by_time = gd_strcmp(entries[j - 1u].modified_time,
                                    tmp.modified_time);
            int by_name = gd_strcmp(entries[j - 1u].name, tmp.name);
            if (by_time > 0 || (by_time == 0 && by_name >= 0)) {
                break;
            }
            entries[j] = entries[j - 1u];
            j--;
        }
        entries[j] = tmp;
    }
}

dxb_gdrive_err_t dxb_gdrive_list_children(dxb_gdrive_client_t *gd,
                                          const char *parent_id,
                                          dxb_gdrive_entry_t *entries,
                                          size_t max_entries,
                                          size_t *count_out) {
    if (gd == NULL || gd->https.request == NULL ||
        gd->oauth.access_token[0] == '\0' || entries == NULL ||
        count_out == NULL || !gd_query_safe(parent_id)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    *count_out = 0u;
    char query[256];
    gd_sb_t sb;
    sb_init(&sb, query, sizeof(query));
    sb_putc(&sb, '\'');
    sb_puts(&sb, parent_id);
    sb_puts(&sb, "' in parents and trashed=false");
    char path[768];
    sb_init(&sb, path, sizeof(path));
    sb_puts(&sb, "/drive/v3/files?fields=files(id,name,modifiedTime)"
                 "&orderBy=modifiedTime%20desc&q=");
    sb_put_urlenc(&sb, query);
    if (sb.len + 1u >= sizeof(path)) {
        return DXB_GDRIVE_ERR_INVALID;
    }
    dxb_https_req_t req;
    gd_zero(&req, sizeof(req));
    req.method = "GET";
    req.host = "www.googleapis.com";
    req.port = 443u;
    req.path = path;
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
    const char *json = (const char *)resp.body;
    const char *arr = json_find_value(json, resp.body_len, "files");
    const char *end = json + resp.body_len;
    if (arr == NULL || arr >= end || *arr != '[') {
        return DXB_GDRIVE_ERR_PARSE;
    }
    size_t count = 0u;
    const char *p = arr + 1;
    while (p < end && *p != ']' && count < max_entries) {
        if (*p != '{') {
            p++;
            continue;
        }
        const char *obj = p;
        int depth = 0;
        while (p < end) {
            if (*p == '{') {
                depth++;
            } else if (*p == '}') {
                depth--;
                if (depth == 0) {
                    p++;
                    break;
                }
            }
            p++;
        }
        if (depth != 0) {
            return DXB_GDRIVE_ERR_PARSE;
        }
        size_t obj_len = (size_t)(p - obj);
        dxb_gdrive_entry_t *e = &entries[count];
        gd_zero(e, sizeof(*e));
        if (!json_get_string(obj, obj_len, "id", e->id, sizeof(e->id)) ||
            !json_get_string(obj, obj_len, "name", e->name, sizeof(e->name))) {
            continue;
        }
        (void)json_get_string(obj, obj_len, "modifiedTime", e->modified_time,
                              sizeof(e->modified_time));
        count++;
    }
    dxb_gdrive_sort_entries_newest_first(entries, count);
    *count_out = count;
    return DXB_GDRIVE_OK;
}

/* --- Default HTTP/1.1 over dxb_tls_client_t adapter (zero malloc) --- */

static void decode_chunked_inplace(uint8_t *buf, size_t *len_io) {
    size_t len = *len_io;
    size_t r = 0u, w = 0u;
    while (r < len) {
        size_t chunk_sz = 0u;
        bool any = false;
        while (r < len) {
            uint8_t c = buf[r];
            if (c >= '0' && c <= '9') {
                chunk_sz = (chunk_sz << 4u) | (size_t)(c - '0');
                any = true;
                r++;
            } else if (c >= 'a' && c <= 'f') {
                chunk_sz = (chunk_sz << 4u) | (size_t)(c - 'a' + 10);
                any = true;
                r++;
            } else if (c >= 'A' && c <= 'F') {
                chunk_sz = (chunk_sz << 4u) | (size_t)(c - 'A' + 10);
                any = true;
                r++;
            } else {
                break;
            }
        }
        if (!any) {
            break;
        }
        while (r < len && buf[r] != '\n') {
            r++;
        }
        if (r < len && buf[r] == '\n') {
            r++;
        }
        if (chunk_sz == 0u) {
            break;
        }
        if (chunk_sz > len - r) {
            chunk_sz = len - r;
        }
        for (size_t i = 0u; i < chunk_sz; i++) {
            buf[w++] = buf[r++];
        }
        if (r < len && buf[r] == '\r') {
            r++;
        }
        if (r < len && buf[r] == '\n') {
            r++;
        }
    }
    *len_io = w;
}

static void parse_http_headers(const char *hdr, size_t hdr_len, dxb_https_resp_t *resp,
                               bool *has_content_len, size_t *content_len, bool *is_chunked) {
    /* Status line: "HTTP/1.1 200 OK\r\n" */
    *has_content_len = false;
    *content_len     = 0u;
    *is_chunked      = false;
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
        } else if (line_len > 15u && gd_strncaseeq(line, "content-length:", 15u)) {
            size_t v = 15u;
            while (v < line_len && line[v] == ' ') {
                v++;
            }
            size_t cl = 0u;
            bool any = false;
            while (v < line_len && line[v] >= '0' && line[v] <= '9') {
                cl = cl * 10u + (size_t)(line[v] - '0');
                any = true;
                v++;
            }
            if (any) {
                *has_content_len = true;
                *content_len     = cl;
            }
        } else if (line_len > 18u && gd_strncaseeq(line, "transfer-encoding:", 18u)) {
            for (size_t v = 18u; v + 7u <= line_len; v++) {
                if (gd_strncaseeq(line + v, "chunked", 7u)) {
                    *is_chunked = true;
                    break;
                }
            }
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
    bool has_content_len = false;
    size_t content_len = 0u;
    bool is_chunked = false;
    resp->body_len = 0u;

    for (;;) {
        uint8_t tmp[512];
        int n = dxb_tls_read(cli, tmp, sizeof(tmp));
        if (n < 0) {
            if (hdr_done) {
                break; /* peer closed TCP after sending response without TLS close_notify */
            }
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
                    parse_http_headers(rhdr, rlen, resp, &has_content_len, &content_len, &is_chunked);
                    break;
                }
            }
        }
        if (hdr_done && resp->body != NULL) {
            while (off < (size_t)n && resp->body_len < resp->body_cap) {
                resp->body[resp->body_len++] = tmp[off++];
            }
            if (has_content_len && resp->body_len >= content_len) {
                break;
            }
        }
    }

    if (hdr_done && is_chunked && resp->body != NULL && resp->body_len > 0u) {
        decode_chunked_inplace(resp->body, &resp->body_len);
    }

    dxb_tls_close(cli);
    return hdr_done ? 0 : -1;
}
