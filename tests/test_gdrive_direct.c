#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/tls_client.h"
#include "net/gdrive_client.h"
#include "net/tls_bearssl.h"
#include "net/gdrive_store.h"
#include "net/gdrive_service.h"
#include "net/http_server.h"
#include "ui/qr.h"
#include "ui/fb_ui.h"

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
    char last_path[1024];
    char last_content_range[128];
    char last_range_hdr[64];
    char last_bearer[128];
    char last_body[1024];
    size_t last_body_len;
    const char *quota_json;
    const char *list_json;
    int blob_exists;
    int generic_folder_exists;
    int create_count;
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


    /* Drive storage quota */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/drive/v3/about?fields=storageQuota") == 0 &&
        strcmp(req->method, "GET") == 0) {
        resp->status_code = 200;
        set_resp_body(resp, m->quota_json ? m->quota_json
                                          : "{\"storageQuota\":{\"usage\":\"0\"}}");
        return 0;
    }

    /* Drive children listing (newest-first requested) */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strstr(req->path, "orderBy=modifiedTime") != NULL &&
        strcmp(req->method, "GET") == 0) {
        resp->status_code = 200;
        set_resp_body(resp, m->list_json ? m->list_json : "{\"files\":[]}");
        return 0;
    }

    /* Content-addressed blob lookup (name=<sha256>.oxc, URL-encoded) */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strstr(req->path, ".oxc") != NULL && strcmp(req->method, "GET") == 0) {
        resp->status_code = 200;
        set_resp_body(resp, m->blob_exists
            ? "{\"files\":[{\"id\":\"blob_existing_7\",\"name\":\"blob.oxc\"}]}"
            : "{\"files\":[]}");
        return 0;
    }

    /* Generic folder search (consoles/<id>/checkpoints/<ts>/blobs);
     * the root-folder search below names DustyXBCloner explicitly. */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strncmp(req->path, "/drive/v3/files?", 16) == 0 &&
        strstr(req->path, "q=") != NULL &&
        strstr(req->path, "DustyXBCloner") == NULL &&
        strcmp(req->method, "GET") == 0) {
        resp->status_code = 200;
        set_resp_body(resp, m->generic_folder_exists
            ? "{\"files\":[{\"id\":\"folder_generic_1\",\"name\":\"generic\"}]}"
            : "{\"files\":[]}");
        return 0;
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
        assert(strstr(m->last_body, "application/vnd.google-apps.folder") != NULL);
        resp->status_code = 200;
        if (strstr(m->last_body, "DustyXBCloner") != NULL) {
            set_resp_body(resp, "{\"id\":\"folder_created_42\"}");
        } else {
            char created[64];
            snprintf(created, sizeof(created),
                     "{\"id\":\"folder_created_%d\"}", ++m->create_count);
            set_resp_body(resp, created);
        }
        return 0;
    }

    /* Drive resumable upload session init */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/upload/drive/v3/files?uploadType=resumable") == 0 &&
        strcmp(req->method, "POST") == 0) {
        assert(strstr(m->last_body, "xbox_backup.oxb") != NULL ||
               strstr(m->last_body, "console.json") != NULL ||
               strstr(m->last_body, ".oxc") != NULL || strstr(m->last_body, "manifest.json") != NULL);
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


    /* Generic small-file final chunk PUT (console.json / blob) */
    if (strcmp(req->host, "www.googleapis.com") == 0 &&
        strcmp(req->path, "/upload/drive/v3/files?uploadType=resumable&upload_id=sess_777") == 0 &&
        strcmp(req->method, "PUT") == 0) {
        resp->status_code = 200;
        set_resp_body(resp, "{\"id\":\"file_generic_01\"}");
        return 0;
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

static void test_qr_encoder_and_framebuffer(void) {
    dxb_qr_t qr;
    /* Version selection by byte capacity (17/32/53/78 at ECC-L). */
    assert(dxb_qr_encode_text("HELLO", &qr) == 21 && qr.version == 1);
    assert(dxb_qr_encode_text("https://www.google.com/device?user_code=WDJB-MJHT",
                              &qr) == 29 && qr.version == 3);
    char payload[96];
    memset(payload, 'x', 78);
    payload[78] = '\0';
    assert(dxb_qr_encode_text(payload, &qr) == 33 && qr.version == 4);
    memset(payload, 'x', 79);
    payload[79] = '\0';
    assert(dxb_qr_encode_text(payload, &qr) == 0);
    assert(dxb_qr_encode_text(NULL, &qr) == 0);

    /* Structural modules of the version 3 device-flow code. */
    assert(dxb_qr_encode_text("https://www.google.com/device?user_code=WDJB-MJHT",
                              &qr) == 29);
    assert(qr.mask <= 7);
    /* Finder patterns: dark ring corners, light ring, dark core. */
    assert(dxb_qr_module(&qr, 0, 0) && dxb_qr_module(&qr, 6, 0));
    assert(!dxb_qr_module(&qr, 1, 1) && dxb_qr_module(&qr, 3, 3));
    assert(dxb_qr_module(&qr, 28, 0) && dxb_qr_module(&qr, 0, 28));
    assert(!dxb_qr_module(&qr, 7, 0) && !dxb_qr_module(&qr, 0, 7));
    /* Timing patterns alternate, starting and ending dark. */
    assert(dxb_qr_module(&qr, 8, 6) && !dxb_qr_module(&qr, 9, 6));
    assert(dxb_qr_module(&qr, 6, 8) && !dxb_qr_module(&qr, 6, 9));
    /* Alignment pattern centred at (22,22) in version 3. */
    assert(dxb_qr_module(&qr, 22, 22) && !dxb_qr_module(&qr, 21, 22));
    assert(dxb_qr_module(&qr, 20, 20) && dxb_qr_module(&qr, 24, 24));
    /* Dark module. */
    assert(dxb_qr_module(&qr, 8, 29 - 8));
    /* Format information: BCH(15,5) over (ECC-L=01 || mask), XOR 0x5412. */
    static const int fmt_x[15] = {8, 8, 8, 8, 8, 8, 8, 8, 7, 5, 4, 3, 2, 1, 0};
    static const int fmt_y[15] = {0, 1, 2, 3, 4, 5, 7, 8, 8, 8, 8, 8, 8, 8, 8};
    uint32_t fmt = 0;
    for (int i = 0; i < 15; i++) {
        fmt |= (uint32_t)dxb_qr_module(&qr, fmt_x[i], fmt_y[i]) << i;
    }
    uint32_t unmasked = fmt ^ 0x5412u;
    assert((unmasked >> 10) == ((1u << 3) | qr.mask));
    uint32_t rem = unmasked >> 10;
    for (int i = 0; i < 10; i++) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537u);
    }
    assert((rem & 0x3FFu) == (unmasked & 0x3FFu));

    /* Framebuffer rendering: quiet zone, scaling, fit check. */
    static uint32_t pixels[640 * 480];
    dxb_fb_t fb;
    dxb_fb_init(&fb, pixels, 640, 480, 640 * 4);
    dxb_fb_clear(&fb, 0xFF000000u);
    assert(dxb_fb_draw_qr(&fb, &qr, 10, 10, 4, 0xFF000000u, 0xFFFFFFFFu));
    assert(pixels[10 * 640 + 10] == 0xFFFFFFFFu);          /* quiet zone */
    assert(pixels[(10 + 16) * 640 + (10 + 16)] == 0xFF000000u); /* finder */
    assert(!dxb_fb_draw_qr(&fb, &qr, 600, 10, 4, 0, 0xFFFFFFFFu));
    assert(!dxb_fb_draw_qr(&fb, &qr, 10, 10, 0, 0, 0xFFFFFFFFu));

    assert(dxb_ui_render_gdrive_auth(&fb, "WDJB-MJHT",
                                     "https://www.google.com/device"));
    int dark = 0, light = 0;
    for (size_t i = 0; i < 640u * 480u; i++) {
        if (pixels[i] == 0xFF000000u) dark++;
        if (pixels[i] == 0xFFFFFFFFu) light++;
    }
    assert(dark > 1000 && light > 1000);
    assert(!dxb_ui_render_gdrive_auth(&fb, "", NULL));
}

static void make_handoff(oxos_handoff_block_t *h) {
    memset(h, 0, sizeof(*h));
    struct { uint32_t idx; uint64_t len; } parts[] = {
        {1, 5000000000ULL}, {2, 500000000ULL}, {6, 100000000000ULL},
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        h->partitions[i].partition_index = parts[i].idx;
        h->partitions[i].flags = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
        h->partitions[i].length_bytes = parts[i].len;
    }
}

static void test_quota_and_restore_space(void) {
    dxb_gdrive_quota_t q;
    const char *str_quota =
        "{\"storageQuota\":{\"limit\":\"16106127360\",\"usage\":\"1073741824\"}}";
    assert(dxb_gdrive_parse_quota(str_quota, strlen(str_quota),
                                  1000000000ULL, 1000000ULL, &q) == DXB_GDRIVE_OK);
    assert(!q.unlimited && q.limit == 16106127360ULL);
    assert(q.remaining == 16106127360ULL - 1073741824ULL);
    assert(dxb_gdrive_parse_quota(str_quota, strlen(str_quota),
                                  q.remaining, 1, &q) == DXB_GDRIVE_ERR_QUOTA);
    assert(dxb_gdrive_parse_quota(str_quota, strlen(str_quota),
                                  UINT64_MAX, 1, &q) == DXB_GDRIVE_ERR_QUOTA);

    const char *int_quota = "{\"storageQuota\":{\"limit\":1000,\"usage\":1000}}";
    assert(dxb_gdrive_parse_quota(int_quota, strlen(int_quota), 1, 0, &q) ==
           DXB_GDRIVE_ERR_QUOTA);
    assert(q.remaining == 0);
    const char *unlimited = "{\"storageQuota\":{\"usage\":\"42\"}}";
    assert(dxb_gdrive_parse_quota(unlimited, strlen(unlimited),
                                  UINT64_MAX, 0, &q) == DXB_GDRIVE_OK);
    assert(q.unlimited && q.usage == 42);
    const char *zero_limit = "{\"storageQuota\":{\"limit\":\"0\",\"usage\":\"42\"}}";
    assert(dxb_gdrive_parse_quota(zero_limit, strlen(zero_limit), 1, 0, &q) ==
           DXB_GDRIVE_OK && q.unlimited);
    assert(dxb_gdrive_parse_quota("{}", 2, 1, 0, &q) == DXB_GDRIVE_ERR_PARSE);
    const char *overflow =
        "{\"storageQuota\":{\"limit\":\"99999999999999999999\",\"usage\":\"0\"}}";
    assert(dxb_gdrive_parse_quota(overflow, strlen(overflow), 1, 0, &q) ==
           DXB_GDRIVE_ERR_PARSE);

    /* Network path through the mock transport. */
    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.quota_json = str_quota;
    dxb_https_ops_t ops = { .request = mock_https_request };
    dxb_gdrive_client_t gd;
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    copy_str(gd.oauth.access_token, sizeof(gd.oauth.access_token), "ya29.test");
    assert(dxb_gdrive_check_quota(&gd, 1000, 1000, &q) == DXB_GDRIVE_OK);
    assert(strcmp(mock.last_path, "/drive/v3/about?fields=storageQuota") == 0);

    /* Restore-space checks against a synthetic handoff. */
    oxos_handoff_block_t h;
    make_handoff(&h);
    const char *ok_manifest =
        "{\"partitions\":[{\"index\":2,\"label\":\"C\",\"length_bytes\":400000000},"
        "{\"label\":\"E:\",\"length_bytes\":\"4000000000\"},"
        "{\"index\":6,\"label\":\"Partition6\",\"length_bytes\":90000000000}],"
        "\"total_bytes\":94400000000}";
    assert(dxb_gdrive_check_restore_space(ok_manifest, strlen(ok_manifest), &h) ==
           DXB_GDRIVE_OK);
    const char *too_big =
        "{\"partitions\":[{\"index\":2,\"length_bytes\":500000001}]}";
    assert(dxb_gdrive_check_restore_space(too_big, strlen(too_big), &h) ==
           DXB_GDRIVE_ERR_SPACE);
    const char *missing =
        "{\"partitions\":[{\"index\":7,\"label\":\"G\",\"length_bytes\":1}]}";
    assert(dxb_gdrive_check_restore_space(missing, strlen(missing), &h) ==
           DXB_GDRIVE_ERR_SPACE);
    const char *mismatch =
        "{\"partitions\":[{\"index\":2,\"label\":\"E\",\"length_bytes\":1}]}";
    assert(dxb_gdrive_check_restore_space(mismatch, strlen(mismatch), &h) ==
           DXB_GDRIVE_ERR_PARSE);
    const char *dup =
        "{\"partitions\":[{\"index\":2,\"length_bytes\":1},"
        "{\"index\":2,\"length_bytes\":1}]}";
    assert(dxb_gdrive_check_restore_space(dup, strlen(dup), &h) ==
           DXB_GDRIVE_ERR_PARSE);
    const char *bad_total =
        "{\"partitions\":[{\"index\":2,\"length_bytes\":400000000}],"
        "\"total_bytes\":600000000}";
    assert(dxb_gdrive_check_restore_space(bad_total, strlen(bad_total), &h) ==
           DXB_GDRIVE_ERR_SPACE);
    assert(dxb_gdrive_check_restore_space("{\"partitions\":[]}", 17, &h) ==
           DXB_GDRIVE_ERR_PARSE);
    /* Unreadable target fails closed. */
    h.partitions[1].flags &= ~OXOS_PART_FLAG_READABLE;
    const char *small = "{\"partitions\":[{\"index\":2,\"length_bytes\":1}]}";
    assert(dxb_gdrive_check_restore_space(small, strlen(small), &h) ==
           DXB_GDRIVE_ERR_SPACE);
}

static void test_console_layout_and_dedup(void) {
    /* console_id: deterministic, non-reversible-looking, no raw bytes. */
    uint8_t eeprom[256];
    memset(eeprom, 0xA5, sizeof(eeprom));
    memcpy(eeprom, "SYNTHETIC-SERIAL-0001", 21);
    char id1[DXB_GDRIVE_CONSOLE_ID_MAX], id2[DXB_GDRIVE_CONSOLE_ID_MAX];
    assert(dxb_gdrive_console_id(eeprom, sizeof(eeprom), id1, sizeof(id1)));
    assert(dxb_gdrive_console_id(eeprom, sizeof(eeprom), id2, sizeof(id2)));
    assert(strcmp(id1, id2) == 0 && strlen(id1) == 32);
    assert(strstr(id1, "SYNTHETIC") == NULL);
    eeprom[100] ^= 0xFF;
    assert(dxb_gdrive_console_id(eeprom, sizeof(eeprom), id2, sizeof(id2)));
    assert(strcmp(id1, id2) != 0);
    assert(!dxb_gdrive_console_id(eeprom, 0, id2, sizeof(id2)));

    oxos_handoff_block_t h;
    make_handoff(&h);
    char json[1024];
    size_t n = dxb_gdrive_format_console_json(json, sizeof(json), id1, 64,
                                              "1.0.5838.1", &h);
    assert(n > 0 && strstr(json, id1) != NULL);
    assert(strstr(json, "\"ram_mb\":64") != NULL);
    assert(strstr(json, "\"label\":\"C\"") != NULL);
    assert(strstr(json, "SYNTHETIC") == NULL);
    assert(dxb_gdrive_format_console_json(json, sizeof(json), "not-hex!",
                                          64, NULL, &h) == 0);

    char blob[DXB_GDRIVE_BLOB_NAME_MAX];
    const char *sha =
        "ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789";
    assert(dxb_gdrive_blob_name(sha, blob, sizeof(blob)));
    assert(strcmp(blob,
                  "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789.oxc") == 0);
    assert(!dxb_gdrive_blob_name("abcd", blob, sizeof(blob)));

    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    dxb_https_ops_t ops = { .request = mock_https_request };
    dxb_gdrive_client_t gd;
    dxb_gdrive_init(&gd, &ops, &mock, "test-client-id", NULL);
    copy_str(gd.oauth.access_token, sizeof(gd.oauth.access_token), "ya29.test");
    copy_str(gd.root_folder_id, sizeof(gd.root_folder_id), "root_folder_1");

    /* Layout: consoles/<id>/checkpoints/<ts>/ plus blobs/, all created. */
    dxb_gdrive_layout_t layout;
    assert(dxb_gdrive_ensure_console_layout(&gd, id1, "20261217T162147Z",
                                            &layout) == DXB_GDRIVE_OK);
    assert(mock.create_count == 5);
    assert(strcmp(layout.consoles_id, layout.blobs_id) != 0);
    assert(strcmp(layout.checkpoint_id, layout.checkpoints_id) != 0);
    assert(dxb_gdrive_ensure_console_layout(&gd, "zz", "20261217T162147Z",
                                            &layout) == DXB_GDRIVE_ERR_INVALID);
    assert(dxb_gdrive_ensure_console_layout(&gd, id1, "../escape",
                                            &layout) == DXB_GDRIVE_ERR_INVALID);

    /* Dedup: existing blob skips the upload entirely. */
    char found_id[DXB_GDRIVE_ID_MAX];
    bool found = false, skipped = false;
    mock.blob_exists = 1;
    assert(dxb_gdrive_find_blob(&gd, layout.blobs_id, sha, found_id,
                                sizeof(found_id), &found) == DXB_GDRIVE_OK);
    assert(found && strcmp(found_id, "blob_existing_7") == 0);
    int calls_before = mock.call_count;
    const uint8_t blob_data[] = {1, 2, 3, 4};
    assert(dxb_gdrive_upload_blob_if_missing(&gd, layout.blobs_id, sha,
                                             blob_data, sizeof(blob_data),
                                             &skipped) == DXB_GDRIVE_OK);
    assert(skipped && mock.call_count == calls_before + 1); /* lookup only */

    mock.blob_exists = 0;
    assert(dxb_gdrive_find_blob(&gd, layout.blobs_id, sha, found_id,
                                sizeof(found_id), &found) == DXB_GDRIVE_OK);
    assert(!found);
    assert(dxb_gdrive_upload_blob_if_missing(&gd, layout.blobs_id, sha,
                                             blob_data, sizeof(blob_data),
                                             &skipped) == DXB_GDRIVE_OK);
    assert(!skipped);

    assert(dxb_gdrive_upload_console_json(&gd, layout.console_id_folder, id1,
                                          64, "1.0.5838.1", &h) == DXB_GDRIVE_OK);
    assert(strstr(mock.last_body, "console.json") == NULL); /* chunk, not meta */

    /* Listing: newest-first, timestamp name breaks ties. */
    mock.list_json =
        "{\"files\":["
        "{\"id\":\"a\",\"name\":\"20261215T000000Z\",\"modifiedTime\":\"2026-12-15T00:00:00.000Z\"},"
        "{\"id\":\"b\",\"name\":\"20261217T000000Z\",\"modifiedTime\":\"2026-12-17T00:00:00.000Z\"},"
        "{\"id\":\"c\",\"name\":\"20261216T000000Z\",\"modifiedTime\":\"2026-12-17T00:00:00.000Z\"}]}";
    dxb_gdrive_entry_t entries[8];
    size_t count = 0;
    assert(dxb_gdrive_list_children(&gd, layout.checkpoints_id, entries, 8,
                                    &count) == DXB_GDRIVE_OK);
    assert(count == 3);
    assert(strcmp(entries[0].id, "b") == 0);
    assert(strcmp(entries[1].id, "c") == 0);
    assert(strcmp(entries[2].id, "a") == 0);
}


typedef struct {
    char    oauth_path[DXB_GDRIVE_PATH_MAX];
    uint8_t oauth_data[DXB_GDRIVE_FILE_IO_MAX];
    size_t  oauth_len;
    char    token_path[DXB_GDRIVE_PATH_MAX];
    uint8_t token_data[DXB_GDRIVE_FILE_IO_MAX];
    size_t  token_len;
} mock_fs_t;

static int mock_fs_read(void *user, const char *path, uint8_t *buf, size_t cap, size_t *out_len) {
    mock_fs_t *fs = (mock_fs_t *)user;
    if (strcmp(path, fs->oauth_path) == 0 && fs->oauth_len > 0 && fs->oauth_len <= cap) {
        memcpy(buf, fs->oauth_data, fs->oauth_len);
        *out_len = fs->oauth_len;
        return 0;
    }
    if (strcmp(path, fs->token_path) == 0 && fs->token_len > 0 && fs->token_len <= cap) {
        memcpy(buf, fs->token_data, fs->token_len);
        *out_len = fs->token_len;
        return 0;
    }
    *out_len = 0;
    return -1;
}

static int mock_fs_write(void *user, const char *path, const uint8_t *buf, size_t len) {
    mock_fs_t *fs = (mock_fs_t *)user;
    if (strstr(path, "oauth.json") != NULL && len <= sizeof(fs->oauth_data)) {
        copy_str(fs->oauth_path, sizeof(fs->oauth_path), path);
        memcpy(fs->oauth_data, buf, len);
        fs->oauth_len = len;
        return 0;
    }
    if (strstr(path, "token.json") != NULL && len <= sizeof(fs->token_data)) {
        copy_str(fs->token_path, sizeof(fs->token_path), path);
        memcpy(fs->token_data, buf, len);
        fs->token_len = len;
        return 0;
    }
    return -1;
}

static uint32_t g_test_clock_ms = 1000u;
static uint32_t test_now_ms(void) {
    return g_test_clock_ms;
}

typedef struct {
    uint8_t *data;
    size_t   len;
} mock_part_t;

static bool mock_part_read_at(void *user, uint64_t offset, uint8_t *dst, uint32_t len) {
    mock_part_t *p = (mock_part_t *)user;
    if (offset + len > p->len) {
        return false;
    }
    memcpy(dst, p->data + offset, len);
    g_test_clock_ms += 250u; /* simulate 250 ms per 64 KiB block */
    return true;
}

static void test_bearssl_helpers_and_store(void) {
    assert(sizeof(dxb_bearssl_ctx_t) <= DXB_BEARSSL_STATIC_BUDGET);
    assert(dxb_tls_trust_anchor_count() == 3u);

    /* Unix epoch -> BearSSL (days, secs) */
    uint32_t days = 0, secs = 0;
    dxb_tls_unix_to_bearssl_time(0u, &days, &secs);
    assert(days == 719528u && secs == 0u);
    dxb_tls_unix_to_bearssl_time(20804ULL * 86400ULL + 1234ULL, &days, &secs);
    assert(days == 719528u + 20804u && secs == 1234u);

    /* Entropy seed generation */
    uint8_t e1[32], e2[32];
    const uint8_t conf[6] = {0x00, 0x50, 0xF2, 0x11, 0x22, 0x33};
    dxb_tls_gather_entropy(e1, conf, sizeof(conf));
    dxb_tls_gather_entropy(e2, conf, sizeof(conf));
    assert(memcmp(e1, e2, 32) != 0);

    /* Rename-safe launch path resolution */
    char resolved[DXB_GDRIVE_PATH_MAX];
    assert(dxb_gdrive_resolve_launch_path(
        "\\Device\\Harddisk0\\Partition1\\Apps\\RenamedCloner\\default.xbe",
        "oauth.json", resolved, sizeof(resolved)));
    assert(strcmp(resolved, "\\Device\\Harddisk0\\Partition1\\Apps\\RenamedCloner\\oauth.json") == 0);
    assert(dxb_gdrive_resolve_launch_path(NULL, "token.json", resolved, sizeof(resolved)));
    assert(strcmp(resolved, "\\??\\D:\\token.json") == 0);
    assert(!dxb_gdrive_resolve_launch_path("D:\\Cloner\\default.xbe", "../evil.json", resolved, sizeof(resolved)));

    /* oauth.json serialize/parse + mock FS round-trip */
    mock_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    dxb_file_io_ops_t io = { mock_fs_read, mock_fs_write };
    dxb_gdrive_creds_t creds, loaded;
    memset(&creds, 0, sizeof(creds));
    copy_str(creds.client_id, sizeof(creds.client_id), "sample-tv-client.apps.googleusercontent.com");
    copy_str(creds.client_secret, sizeof(creds.client_secret), "sample-secret-value");

    const char *lp = "\\Device\\Harddisk0\\Partition1\\Apps\\MyFolder\\default.xbe";
    assert(dxb_gdrive_store_save_oauth(lp, &io, &fs, &creds));
    assert(dxb_gdrive_store_load_oauth(lp, &io, &fs, &loaded));
    assert(strcmp(loaded.client_id, creds.client_id) == 0);
    assert(strcmp(loaded.client_secret, creds.client_secret) == 0);

    /* Reject missing client_id */
    assert(!dxb_gdrive_oauth_parse_json("{\"client_secret\":\"only\"}", 24, &loaded));

    /* Throughput calculation */
    assert(dxb_calc_mb_per_sec_x100(0, 1000) == 0);
    assert(dxb_calc_mb_per_sec_x100(1048576ULL * 5ULL, 1000u) == 500u); /* 5.00 MB/s */
    char rate[16];
    assert(dxb_format_mb_per_sec(525u, rate, sizeof(rate)) == 4u);
    assert(strcmp(rate, "5.25") == 0);
}

static void test_gdrive_service_http_and_backup_flow(void) {
    static dxb_gdrive_service_t svc;
    static uint32_t fb_pixels[640 * 480];
    static uint8_t part_img[OXC_BLOCK_SIZE * 3u];
    memset(part_img, 0, sizeof(part_img));
    /* Block 0: all zero (sparse skip) */
    /* Block 1: compressible pattern */
    memset(part_img + OXC_BLOCK_SIZE, 0x42, OXC_BLOCK_SIZE);
    /* Block 2: same pattern (uploaded or deduped) */
    for (size_t i = 0; i < OXC_BLOCK_SIZE; i++) {
        part_img[OXC_BLOCK_SIZE * 2u + i] = (uint8_t)(i & 0xFFu);
    }

    oxos_handoff_block_t h;
    memset(&h, 0, sizeof(h));
    h.ram_total_bytes = 64u * 1024u * 1024u;
    h.krnl_major = 1; h.krnl_minor = 0; h.krnl_build = 5838; h.krnl_qfe = 1;
    copy_str(h.launch_path, sizeof(h.launch_path), "D:\\CustomFolder\\default.xbe");
    memset(h.eeprom, 0x3C, sizeof(h.eeprom));
    h.partitions[2].partition_index = 2u;
    h.partitions[2].flags = OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
    h.partitions[2].length_bytes = sizeof(part_img);

    mock_https_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.quota_json = "{\"storageQuota\":{\"limit\":\"16106127360\",\"usage\":\"1048576\"}}";
    dxb_https_ops_t https_ops = { .request = mock_https_request };

    mock_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    dxb_file_io_ops_t io = { mock_fs_read, mock_fs_write };

    g_test_clock_ms = 1000u;
    dxb_gdrive_svc_init(&svc, &h, NULL, NULL, &https_ops, &mock, &io, &fs, test_now_ms);
    assert(svc.state == DXB_GD_SVC_UNCONFIGURED);

    dxb_http_context_t hctx;
    memset(&hctx, 0, sizeof(hctx));
    hctx.handoff = &h;
    hctx.ip_str  = "192.168.1.99";
    hctx.gdrive  = &svc;

    dxb_http_request_t req;
    dxb_http_response_t resp;
    char scratch[2048];

    /* 1. POST /api/v1/gdrive/oauth */
    const char *oauth_req =
        "POST /api/v1/gdrive/oauth HTTP/1.1\r\n"
        "Host: xbox\r\n"
        "Content-Length: 60\r\n\r\n"
        "{\"client_id\":\"test-client-id\",\"client_secret\":\"test-sec\"}";
    assert(dxb_http_parse_request(oauth_req, strlen(oauth_req), &req));
    dxb_http_route(&hctx, &req, &resp, scratch, sizeof(scratch));
    assert(resp.status_code == 200);
    assert(svc.state == DXB_GD_SVC_NEED_SIGNIN);
    assert(strstr((const char *)resp.body_ptr, "\"state\":\"need_signin\"") != NULL);

    /* 2. POST /api/v1/gdrive/signin -> pending + user_code */
    const char *signin_req = "POST /api/v1/gdrive/signin HTTP/1.1\r\nHost: xbox\r\n\r\n";
    assert(dxb_http_parse_request(signin_req, strlen(signin_req), &req));
    dxb_http_route(&hctx, &req, &resp, scratch, sizeof(scratch));
    assert(resp.status_code == 200);
    assert(svc.state == DXB_GD_SVC_PENDING);
    assert(strstr((const char *)resp.body_ptr, "WDJB-MJHT") != NULL);

    /* 3. Poll until authorized + token.json saved */
    mock.poll_step = 2; /* next poll returns authorized */
    g_test_clock_ms += 10000u;
    assert(dxb_gdrive_svc_poll_auth(&svc));
    assert(svc.state == DXB_GD_SVC_AUTHORIZED);
    assert(fs.token_len > 0u);

    /* 4. POST /api/v1/gdrive/backup -> 202 Accepted */
    const char *bak_req =
        "POST /api/v1/gdrive/backup HTTP/1.1\r\n"
        "Host: xbox\r\n"
        "Content-Length: 15\r\n\r\n"
        "{\"partition\":2}";
    assert(dxb_http_parse_request(bak_req, strlen(bak_req), &req));
    dxb_http_route(&hctx, &req, &resp, scratch, sizeof(scratch));
    assert(resp.status_code == 202);
    assert(svc.backup_requested && svc.requested_part_index == 2u);

    /* 5. Run sparse LZ4 backup + live MB/s + TV framebuffer progress */
    mock_part_t mp = { part_img, sizeof(part_img) };
    assert(dxb_gdrive_svc_run_backup(&svc, 2u, "20261217T171500Z",
                                     mock_part_read_at, &mp, NULL, NULL));
    assert(svc.state == DXB_GD_SVC_DONE);
    assert(svc.backup_blocks_total == 3u);
    assert(svc.backup_blocks_zero == 1u);
    assert(svc.backup_blocks_uploaded == 2u);
    assert(svc.backup_bytes_done == sizeof(part_img));
    assert(svc.mb_per_sec_x100 > 0u);

    /* 6. GET /api/v1/gdrive/status reflects done + quota + mb_per_sec */
    const char *st_req = "GET /api/v1/gdrive/status HTTP/1.1\r\nHost: xbox\r\n\r\n";
    assert(dxb_http_parse_request(st_req, strlen(st_req), &req));
    dxb_http_route(&hctx, &req, &resp, scratch, sizeof(scratch));
    assert(resp.status_code == 200);
    assert(strstr((const char *)resp.body_ptr, "\"state\":\"done\"") != NULL);
    assert(strstr((const char *)resp.body_ptr, "\"mb_per_sec\":") != NULL);
    assert(strstr((const char *)resp.body_ptr, "\"blocks_zero\":1") != NULL);

    /* 7. TV progress screen renders cleanly */
    dxb_fb_t fb;
    dxb_fb_init(&fb, fb_pixels, 640, 480, 640 * 4);
    dxb_ui_render_gdrive_progress(&fb, "done", "C",
                                  svc.backup_bytes_done, svc.backup_bytes_total,
                                  svc.mb_per_sec_x100,
                                  svc.backup_blocks_uploaded,
                                  svc.backup_blocks_deduped,
                                  svc.backup_blocks_zero);
    assert(fb_pixels[10 * 640 + 10] == 0xFF107C10u);
}

int main(void) {
    test_oauth_device_flow_and_token_json();
    test_root_folder_lookup_and_create();
    test_resumable_upload_and_disconnect_recovery();
    test_tls_client_and_https_over_tls();
    test_qr_encoder_and_framebuffer();
    test_quota_and_restore_space();
    test_console_layout_and_dedup();
    test_bearssl_helpers_and_store();
    test_gdrive_service_http_and_backup_flow();
    printf("PASS: all direct Google Drive & TLS unit tests passed (sizeof(dxb_tls_client_t)=%zu bytes)\n",
           sizeof(dxb_tls_client_t));
    return 0;
}
