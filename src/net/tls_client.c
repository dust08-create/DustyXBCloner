#include "tls_client.h"

static void tls_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) {
        p[i] = 0u;
    }
}

static size_t tls_strlcpy(char *dst, const char *src, size_t cap) {
    if (cap == 0u) {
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

static bool tls_valid_hostname(const char *host) {
    if (host == NULL || host[0] == '\0') {
        return false;
    }
    size_t n = 0u;
    while (host[n] != '\0') {
        char c = host[n];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok) {
            return false;
        }
        n++;
        if (n >= DXB_TLS_HOST_MAX) {
            return false;
        }
    }
    return true;
}

void dxb_tls_init(dxb_tls_client_t *cli,
                  const dxb_tls_sock_ops_t *sock,
                  void *sock_user,
                  const dxb_tls_engine_ops_t *engine,
                  void *eng_ctx) {
    if (cli == NULL) {
        return;
    }
    tls_zero(cli, sizeof(*cli));
    if (sock != NULL) {
        cli->sock = *sock;
    }
    cli->sock_user = sock_user;
    if (engine != NULL) {
        cli->engine = *engine;
    }
    cli->eng_ctx = eng_ctx;
}

dxb_tls_err_t dxb_tls_connect(dxb_tls_client_t *cli, const char *host, uint16_t port) {
    if (cli == NULL || !tls_valid_hostname(host) || port == 0u) {
        return DXB_TLS_ERR_INVALID;
    }
    if (cli->sock.tcp_connect == NULL || cli->sock.tcp_send == NULL ||
        cli->sock.tcp_recv == NULL) {
        return DXB_TLS_ERR_INVALID;
    }
    if (cli->engine.handshake == NULL || cli->engine.write == NULL ||
        cli->engine.read == NULL) {
        return DXB_TLS_ERR_NOBACKEND;
    }
    if (cli->connected) {
        dxb_tls_close(cli);
    }

    tls_strlcpy(cli->sni_host, host, sizeof(cli->sni_host));
    cli->port = port;

    if (cli->sock.tcp_connect(cli->sock_user, cli->sni_host, port) != 0) {
        return DXB_TLS_ERR_CONNECT;
    }

    if (cli->engine.handshake(cli->eng_ctx, cli->sni_host,
                              &cli->sock, cli->sock_user,
                              cli->iobuf, sizeof(cli->iobuf)) != 0) {
        if (cli->sock.tcp_close != NULL) {
            cli->sock.tcp_close(cli->sock_user);
        }
        return DXB_TLS_ERR_HANDSHAKE;
    }

    cli->connected = true;
    return DXB_TLS_OK;
}

int dxb_tls_write_all(dxb_tls_client_t *cli, const uint8_t *buf, size_t len) {
    if (cli == NULL || !cli->connected || cli->engine.write == NULL) {
        return DXB_TLS_ERR_INVALID;
    }
    if (len == 0u) {
        return 0;
    }
    if (buf == NULL) {
        return DXB_TLS_ERR_INVALID;
    }

    size_t sent = 0u;
    while (sent < len) {
        int rc = cli->engine.write(cli->eng_ctx, buf + sent, len - sent);
        if (rc <= 0) {
            return DXB_TLS_ERR_IO;
        }
        sent += (size_t)rc;
    }
    return (int)sent;
}

int dxb_tls_read(dxb_tls_client_t *cli, uint8_t *buf, size_t cap) {
    if (cli == NULL || !cli->connected || cli->engine.read == NULL) {
        return DXB_TLS_ERR_INVALID;
    }
    if (cap == 0u) {
        return 0;
    }
    if (buf == NULL) {
        return DXB_TLS_ERR_INVALID;
    }
    int rc = cli->engine.read(cli->eng_ctx, buf, cap);
    if (rc < 0) {
        return DXB_TLS_ERR_IO;
    }
    return rc;
}

void dxb_tls_close(dxb_tls_client_t *cli) {
    if (cli == NULL) {
        return;
    }
    if (cli->connected && cli->engine.close != NULL) {
        cli->engine.close(cli->eng_ctx);
    }
    if (cli->connected && cli->sock.tcp_close != NULL) {
        cli->sock.tcp_close(cli->sock_user);
    }
    cli->connected = false;
}
