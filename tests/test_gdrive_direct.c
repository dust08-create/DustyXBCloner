#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/tls_client.h"
#include "net/gdrive_client.h"

/* -------------------------------------------------------------------------
 * Mock HTTPS transport for OAuth2 Device Flow & Google Drive v3 tests
 * ------------------------------------------------------------------------- */
typedef struct {
    int  call_count;
    int  poll_step;
    int  folder_exists;
    int  resume_empty_range;
    char last_method[16];
    char last_host[128];
    char last_path[256];
    char last_content_range[128];
    char last_range_hdr[64];
    char last_bearer[128];
    char last_body[1024];
    size_t last_body_len;
} mock_https_t;

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void set_resp_body(dxb_https_resp_t *resp, const char *text) {
    size_t n = strlen(text);
    assert(n < resp->body_cap);
    memcpy(resp->body, text, n);
    resp->body[n] = '\0';
    resp->body_len = n;
}

static int mock_https_request(void *user, const dxb_https_req_t *req, dxb_https_resp_t *resp) {
    mock_https_t *m = (mock_https_t *)user;
    m->call_count++;
    copy_str(m->last_method, sizeof(m->last_method), req->method);
    copy_str(m->last_host, sizeof(m->last_host), req->host);
    copy_str(m->last_path, sizeof(m->last_path), req->path);
    copy_str(m->last_content_range, sizeof(m->last_content_range), req->content_range);
    copy_str(m->last_range_hdr, sizeof(m->last_range_hdr), req->range_hdr);
    copy_str(m->last_bearer, sizeof(m->last_bearer), req->bearer_token);
    m->last_body_len = req->body_len;
    if (req->body && req->body_len > 0) {
        size_t cp = req->body_len < sizeof(m->last_body) - 1 ? req->body_len : sizeof(m->last_body) - 1;
        memcpy(m->last_body, req->body, cp);
        m->last_body[cp] = '\0';
    } else {
        m->last_body[0] = '\0';
    }

    resp->location[0] = '\0';
    resp->range_hdr[0] = '\0';
    resp->body_len = 0;

    /* OAuth2 device code start */
    if (strcmp(req->host, "oauth2.googleapis.com") == 0 && strcmp(req->path, "/device/code") == 0) {
        assert(strcmp(req->method, "POST") == 0);
        assert(strstr(m->last_body, "client_id=test-client-id") != NULL);
        assert(strstr(m->last_body, "drive.file") != NULL);
        resp->status_code = 200;
        set_resp_body(resp,
            "{\"device_code\":\"dev_code_abc123\","
            "\"user_code\":\"WDJB-MJHT\","
            "\"verification_url\":\"https://www.google.com/device\","
            "\"expires_in\":1800,"
            "\"interval\":5}");
        return 0;
    }

    /* OAuth2 token polling / refresh */
    if (strcmp(req->host, "oauth2.googleapis.com") == 0 && strcmp(req->path, "/token") == 0) {
        assert(strcmp(req->method, "POST") == 0);
        if (strstr(m->last_body, "grant_type=refresh_token") != NULL) {
            resp->status_code = 200;
            set_resp_body(resp,
                "{\"access_token\":\"ya29.refreshed_token\","
                "\"expires_in\":3599,"
                "\"token_type\":\"Bearer\"}");
            return 0;
        }
        /* Device polling sequence */
        if (m->poll_step == 0) {
            m->poll_step++;
            resp->status_code = 428;
            set_resp_body(resp, "{\"error\":\"authorization_pending\"}");
            return 0;
        } else if (m->poll_step == 1) {
            m->poll_step++;
            resp->status_code = 400;
            set_resp_body(resp, "{\"error\":\"slow_down\"}");
            return 0;
        } else if (m->poll_step == 2) {
            m->poll_step++;
            resp->status_code = 200;
            set_resp_body(resp,
                "{\"access_token\":\"ya29.initial_access\","
                "\"refresh_token\":\"1//0g_refresh_sample\","
                "\"expires_in\":3600,"
                "\"token_type\":\"Bearer\"}");
            return 0;
        } else if (m->poll_step == 10) {
            resp->status_code = 400;
            set_resp_body(resp, "{\"error\":\"expired_token\"}");
            return 0;
        } else if (m->poll_step == 11) {
            resp->status_code = 403;
            set_resp_body(resp, "{\"error\":\"access_denied\"}");
            return 0;
        }
    }

    /* Drive root folder lookup */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strncmp(req->path, "/drive/v3/files?", 16) == 0 && strstr(req->path, "q=") != NULL &&
        strcmp(req->method, "GET") == 0) {
        resp->status_code = 200;
        if (m->folder_exists) {
            set_resp_body(resp, "{\"files\":[{\"id\":\"folder_existing_99\",\"name\":\"DustyXBCloner\"}]}");
        } else {
            set_resp_body(resp, "{\"files\":[]}");
        }
        return 0;
    }

    /* Drive root folder creation */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strncmp(req->path, "/drive/v3/files", 15) == 0 &&
        strcmp(req->method, "POST") == 0) {
        assert(strstr(m->last_body, "DustyXBCloner") != NULL);
        assert(strstr(m->last_body, "application/vnd.google-apps.folder") != NULL);
        resp->status_code = 200;
        set_resp_body(resp, "{\"id\":\"folder_created_42\"}");
        return 0;
    }

    /* Drive resumable upload session init */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/upload/drive/v3/files?uploadType=resumable") == 0 &&
        strcmp(req->method, "POST") == 0) {
        assert(strstr(m->last_body, "xbox_backup.oxb") != NULL);
        resp->status_code = 200;
        copy_str(resp->location, sizeof(resp->location),
                 "https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&upload_id=sess_777");
        return 0;
    }

    /* Drive resumable chunk PUT / status probe */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/upload/drive/v3/files?uploadType=resumable&upload_id=sess_777") == 0 &&
        strcmp(req->method, "PUT") == 0) {
        if (req->content_range && strcmp(req->content_range, "bytes */300000") == 0) {
            resp->status_code = 308;
            if (!m->resume_empty_range) {
                copy_str(resp->range_hdr, sizeof(resp->range_hdr), "bytes=0-262143");
            }
            return 0;
        }
        if (req->content_range && strcmp(req->content_range, "bytes 0-262143/300000") == 0) {
            assert(req->body_len == DXB_GDRIVE_CHUNK_ALIGN);
            resp->status_code = 308;
            copy_str(resp->range_hdr, sizeof(resp->range_hdr), "bytes=0-262143");
            return 0;
        }
        if (req->content_range && strcmp(req->content_range, "bytes 262144-299999/300000") == 0) {
            assert(req->body_len == (300000u - DXB_GDRIVE_CHUNK_ALIGN));
            resp->status_code = 200;
            set_resp_body(resp, "{\"id\":\"file_xbox_backup_01\"}");
            return 0;
        }
    }

    /* Drive range download */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/drive/v3/files/file_xbox_backup_01?alt=media") == 0 &&
        strcmp(req->method, "GET") == 0) {
        assert(req->range_hdr && strcmp(req->range_hdr, "bytes=1024-1039") == 0);
        resp->status_code = 206;
        const char *payload = "OXB_CHUNK_DATA16";
        memcpy(resp->body, payload, 16);
        resp->body_len = 16;
        return 0;
    }

    fprintf(stderr, "Unexpected mock HTTPS call: %s %s%s\n", req->method, req->host, req->path);
    return -1;
}

/* -------------------------------------------------------------------------
 * Mock TCP + TLS engine for dxb_tls_client_t & dxb_https_over_tls_request
 * ------------------------------------------------------------------------- */
typedef struct {
    int  tcp_connected;
    int  tcp_closed;
    int  tls_handshook;
    int  tls_closed;
    char sni_seen[128];
    char tx_buf[2048];
    size_t tx_len;
    const char *rx_data;
    size_t rx_len;
    size_t rx_pos;
} mock_tls_env_t;

static int mock_tcp_connect(void *user, const char *host, uint16_t port) {
    mock_tls_env_t *e = (mock_tls_env_t *)user;
    assert(host != NULL && port == 443);
    e->tcp_connected = 1;
    return 0;
}

static int mock_tcp_send(void *user, const uint8_t *buf, size_t len) {
    (void)user; (void)buf;
    return (int)len;
}

static int mock_tcp_recv(void *user, uint8_t *buf, size_t len) {
    (void)user; (void)buf; (void)len;
    return 0;
}

static void mock_tcp_close(void *user) {
    mock_tls_env_t *e = (mock_tls_env_t *)user;
    e->tcp_closed = 1;
}

static int mock_tls_handshake(void *eng_ctx, const char *sni_host,
                              const dxb_tls_sock_ops_t *sock, void *sock_user,
                              uint8_t *iobuf, size_t iobuf_len) {
    mock_tls_env_t *e = (mock_tls_env_t *)eng_ctx;
    (void)sock; (void)sock_user;
    assert(iobuf != NULL && iobuf_len == DXB_TLS_IOBUF_SIZE * 2u);
    copy_str(e->sni_seen, sizeof(e->sni_seen), sni_host);
    e->tls_handshook = 1;
    return 0;
}

static int mock_tls_write(void *eng_ctx, const uint8_t *buf, size_t len) {
    mock_tls_env_t *e = (mock_tls_env_t *)eng_ctx;
    assert(e->tx_len + len < sizeof(e->tx_buf));
    memcpy(e->tx_buf + e->tx_len, buf, len);
    e->tx_len += len;
    e->tx_buf[e->tx_len] = '\0';
    return (int)len;
}

static int mock_tls_read(void *eng_ctx, uint8_t *buf, size_t len) {
    mock_tls_env_t *e = (mock_tls_env_t *)eng_ctx;
    if (e->rx_pos >= e->rx_len) return 0;
    size_t avail = e->rx_len - e->rx_pos;
    size_t n = avail < len ? avail : len;
    /* Return in small 19-byte fragments to stress HTTP header/body reassembly */
    if (n > 19) n = 19;
    memcpy(buf, e->rx_data + e->rx_pos, n);
    e->rx_pos += n;
    return (int)n;
}

static void mock_tls_close(void *eng_ctx) {
    mock_tls_env_t *e = (mock_tls_env_t *)eng_ctx;
    e->tls_closed = 1;
}

/* -------------------------------------------------------------------------
 * Test cases
 * ------------------------------------------------------------------------- */
static void test_oauth_device_flow_and_token_json(void) {
    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    dxb_https_ops_t ops = { .request = mock_https_request };

    dxb_gdrive_client_t gd;
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);

    /* 1. Start device flow */
    assert(dxb_gdrive_device_start(&gd) == DXB_GDRIVE_OK);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_PENDING);
    assert(strcmp(gd.oauth.user_code, "WDJB-MJHT") == 0);
    assert(strcmp(gd.oauth.verification_url, "https://www.google.com/device") == 0);
    assert(gd.oauth.poll_interval_sec == 5);
    assert(gd.oauth.expires_in_sec == 1800);

    /* 2. Poll -> authorization_pending */
    assert(dxb_gdrive_device_poll(&gd) == DXB_GDRIVE_PENDING);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_PENDING);
    assert(gd.oauth.poll_interval_sec == 5);

    /* 3. Poll -> slow_down (+5s backoff) */
    assert(dxb_gdrive_device_poll(&gd) == DXB_GDRIVE_PENDING);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_PENDING);
    assert(gd.oauth.poll_interval_sec == 10);

    /* 4. Poll -> authorized */
    assert(dxb_gdrive_device_poll(&gd) == DXB_GDRIVE_OK);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_AUTHORIZED);
    assert(strcmp(gd.oauth.access_token, "ya29.initial_access") == 0);
    assert(strcmp(gd.oauth.refresh_token, "1//0g_refresh_sample") == 0);
    assert(gd.oauth.token_expires_in_sec == 3600);

    /* 5. Serialize & parse token.json */
    char json_buf[512];
    size_t n = dxb_gdrive_token_serialize_json(&gd.oauth, json_buf, sizeof(json_buf));
    assert(n > 0);

    dxb_gdrive_oauth_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    assert(dxb_gdrive_token_parse_json(json_buf, n, &parsed));
    assert(parsed.state == DXB_GDRIVE_AUTH_AUTHORIZED);
    assert(strcmp(parsed.refresh_token, "1//0g_refresh_sample") == 0);
    assert(strcmp(parsed.access_token, "ya29.initial_access") == 0);
    assert(parsed.token_expires_in_sec == 3600);

    /* 6. Refresh access token */
    assert(dxb_gdrive_refresh_token(&gd) == DXB_GDRIVE_OK);
    assert(strcmp(gd.oauth.access_token, "ya29.refreshed_token") == 0);
    assert(gd.oauth.token_expires_in_sec == 3599);

    /* 7. Error transitions: expired_token and access_denied */
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    assert(dxb_gdrive_device_start(&gd) == DXB_GDRIVE_OK);
    mock.poll_step = 10;
    assert(dxb_gdrive_device_poll(&gd) == DXB_GDRIVE_ERR_EXPIRED);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_EXPIRED);

    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    assert(dxb_gdrive_device_start(&gd) == DXB_GDRIVE_OK);
    mock.poll_step = 11;
    assert(dxb_gdrive_device_poll(&gd) == DXB_GDRIVE_ERR_DENIED);
    assert(gd.oauth.state == DXB_GDRIVE_AUTH_DENIED);
}

static void test_root_folder_lookup_and_create(void) {
    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    dxb_https_ops_t ops = { .request = mock_https_request };

    dxb_gdrive_client_t gd;
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    copy_str(gd.oauth.access_token, sizeof(gd.oauth.access_token), "ya29.test");

    /* Case A: folder already exists */
    mock.folder_exists = 1;
    assert(dxb_gdrive_ensure_root_folder(&gd) == DXB_GDRIVE_OK);
    assert(strcmp(gd.root_folder_id, "folder_existing_99") == 0);

    /* Case B: folder does not exist -> auto-created */
    gd.root_folder_id[0] = '\0';
    mock.folder_exists = 0;
    assert(dxb_gdrive_ensure_root_folder(&gd) == DXB_GDRIVE_OK);
    assert(strcmp(gd.root_folder_id, "folder_created_42") == 0);
}

static void test_resumable_upload_and_disconnect_recovery(void) {
    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.folder_exists = 1;
    dxb_https_ops_t ops = { .request = mock_https_request };

    dxb_gdrive_client_t gd;
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    copy_str(gd.oauth.access_token, sizeof(gd.oauth.access_token), "ya29.test");
    assert(dxb_gdrive_ensure_root_folder(&gd) == DXB_GDRIVE_OK);

    dxb_gdrive_upload_t up;
    const uint64_t total_size = 300000u;
    assert(dxb_gdrive_upload_begin(&gd, "xbox_backup.oxb", "application/octet-stream", total_size, &up) == DXB_GDRIVE_OK);
    assert(up.active && !up.complete);
    assert(up.offset == 0);

    /* Reject unaligned non-final chunk */
    static uint8_t chunk_buf[DXB_GDRIVE_CHUNK_ALIGN];
    memset(chunk_buf, 0x5A, sizeof(chunk_buf));
    assert(dxb_gdrive_upload_chunk(&gd, &up, chunk_buf, 4096u) == DXB_GDRIVE_ERR_ALIGN);

    /* Upload first 256 KiB chunk -> 308 Resume Incomplete */
    assert(dxb_gdrive_upload_chunk(&gd, &up, chunk_buf, DXB_GDRIVE_CHUNK_ALIGN) == DXB_GDRIVE_OK);
    assert(up.offset == DXB_GDRIVE_CHUNK_ALIGN);
    assert(up.active && !up.complete);

    /* Simulate disconnect: corrupt local offset to 0, then query server resume offset */
    up.offset = 0;
    assert(dxb_gdrive_upload_query_resume(&gd, &up) == DXB_GDRIVE_OK);
    assert(up.offset == DXB_GDRIVE_CHUNK_ALIGN);

    /* Also verify empty Range header resets offset to 0 */
    mock.resume_empty_range = 1;
    assert(dxb_gdrive_upload_query_resume(&gd, &up) == DXB_GDRIVE_OK);
    assert(up.offset == 0);
    mock.resume_empty_range = 0;
    assert(dxb_gdrive_upload_query_resume(&gd, &up) == DXB_GDRIVE_OK);
    assert(up.offset == DXB_GDRIVE_CHUNK_ALIGN);

    /* Upload final 37856-byte chunk -> 200 OK */
    assert(dxb_gdrive_upload_chunk(&gd, &up, chunk_buf, (size_t)(total_size - DXB_GDRIVE_CHUNK_ALIGN)) == DXB_GDRIVE_OK);
    assert(up.complete && !up.active);
    assert(up.offset == total_size);
    assert(strcmp(up.file_id, "file_xbox_backup_01") == 0);

    /* Range download verification */
    uint8_t dl_buf[32];
    size_t dl_len = 0;
    assert(dxb_gdrive_download_range(&gd, up.file_id, 1024, 1039, dl_buf, sizeof(dl_buf), &dl_len) == DXB_GDRIVE_OK);
    assert(dl_len == 16);
    assert(memcmp(dl_buf, "OXB_CHUNK_DATA16", 16) == 0);
}

static void test_tls_client_and_https_over_tls(void) {
    assert(sizeof(dxb_tls_client_t) <= DXB_TLS_STATIC_BUDGET);

    mock_tls_env_t env;
    memset(&env, 0, sizeof(env));
    static const char fake_http_resp[] =
        "HTTP/1.1 308 Resume Incomplete\r\n"
        "Location: https://www.googleapis.com/upload/drive/v3/files?upload_id=abc\r\n"
        "Range: bytes=0-262143\r\n"
        "Content-Length: 11\r\n"
        "\r\n"
        "{\"ok\":true}";
    env.rx_data = fake_http_resp;
    env.rx_len = strlen(fake_http_resp);

    dxb_tls_sock_ops_t sock_ops = {
        .tcp_connect = mock_tcp_connect,
        .tcp_send = mock_tcp_send,
        .tcp_recv = mock_tcp_recv,
        .tcp_close = mock_tcp_close
    };
    dxb_tls_engine_ops_t eng_ops = {
        .handshake = mock_tls_handshake,
        .write = mock_tls_write,
        .read = mock_tls_read,
        .close = mock_tls_close
    };

    static dxb_tls_client_t tls;
    dxb_tls_init(&tls, &sock_ops, &env, &eng_ops, &env);

    dxb_https_req_t req;
    memset(&req, 0, sizeof(req));
    req.method = "PUT";
    req.host = "www.googleapis.com";
    req.port = 443;
    req.path = "/upload/drive/v3/files?upload_id=abc";
    req.bearer_token = "ya29.unit";
    req.content_range = "bytes */524288";

    uint8_t body[128];
    dxb_https_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    resp.body = body;
    resp.body_cap = sizeof(body);

    assert(dxb_https_over_tls_request(&tls, &req, &resp) == 0);
    assert(env.tcp_connected == 1);
    assert(env.tls_handshook == 1);
    assert(env.tls_closed == 1);
    assert(env.tcp_closed == 1);
    assert(strcmp(env.sni_seen, "www.googleapis.com") == 0);
    assert(strstr(env.tx_buf, "Authorization: Bearer ya29.unit\r\n") != NULL);
    assert(strstr(env.tx_buf, "Content-Range: bytes */524288\r\n") != NULL);
    assert(resp.status_code == 308);
    assert(strcmp(resp.range_hdr, "bytes=0-262143") == 0);
    assert(strcmp(resp.location, "https://www.googleapis.com/upload/drive/v3/files?upload_id=abc") == 0);
    assert(resp.body_len == 11);
    assert(memcmp(resp.body, "{\"ok\":true}", 11) == 0);
}

int main(void) {
    test_oauth_device_flow_and_token_json();
    test_root_folder_lookup_and_create();
    test_resumable_upload_and_disconnect_recovery();
    test_tls_client_and_https_over_tls();
    printf("PASS: all direct Google Drive & TLS unit tests passed (sizeof(dxb_tls_client_t)=%zu bytes)\n",
           sizeof(dxb_tls_client_t));
    return 0;
}
