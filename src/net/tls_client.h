#ifndef DUSTYXBCLONER_NET_TLS_CLIENT_H
#define DUSTYXBCLONER_NET_TLS_CLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Static-RAM Minimal TLS 1.2/1.3 Client Abstraction for Original Xbox (64 MB RAM)
 *
 * - Zero dynamic heap allocation (no malloc/free): all record I/O buffers live
 *   inside caller-owned static dxb_tls_client_t (~36 KiB total, well inside the
 *   512 KiB TLS/HTTP session budget in docs/DESIGN.md).
 * - Pluggable TCP socket ops (OXOS lwIP TCP sockets on Xbox; mock socket on host).
 * - Backend selection:
 *     - DXB_TLS_BACKEND_BEARSSL : BearSSL static-RAM profile (br_ssl_client_context)
 *     - DXB_TLS_BACKEND_MBEDTLS : mbedTLS 3.6 LTS TLS 1.3 (ChaCha20-Poly1305)
 *     - default (host/stub)     : compiles cleanly freestanding and supports mock
 *                                 transport injection for unit tests.
 */

#define DXB_TLS_IOBUF_SIZE     (16u * 1024u + 512u) /* 16.5 KiB per direction (RFC max record + overhead) */
#define DXB_TLS_HOST_MAX       128u
#define DXB_TLS_STATIC_BUDGET  (48u * 1024u)

typedef enum {
    DXB_TLS_OK           = 0,
    DXB_TLS_ERR_INVALID  = -1,
    DXB_TLS_ERR_CONNECT  = -2,
    DXB_TLS_ERR_HANDSHAKE = -3,
    DXB_TLS_ERR_IO       = -4,
    DXB_TLS_ERR_CLOSED   = -5,
    DXB_TLS_ERR_NOBACKEND = -6
} dxb_tls_err_t;

/* Underlying TCP stream callbacks (mapped to OXOS lwIP sockets on Xbox). */
typedef struct {
    int (*tcp_connect)(void *user, const char *host, uint16_t port);
    int (*tcp_send)(void *user, const uint8_t *buf, size_t len);
    int (*tcp_recv)(void *user, uint8_t *buf, size_t len);
    void (*tcp_close)(void *user);
} dxb_tls_sock_ops_t;

/* Optional TLS engine hooks (filled by BearSSL/mbedTLS glue or unit-test mock). */
typedef struct {
    int (*handshake)(void *eng_ctx, const char *sni_host,
                     const dxb_tls_sock_ops_t *sock, void *sock_user,
                     uint8_t *iobuf, size_t iobuf_len);
    int (*write)(void *eng_ctx, const uint8_t *buf, size_t len);
    int (*read)(void *eng_ctx, uint8_t *buf, size_t len);
    void (*close)(void *eng_ctx);
} dxb_tls_engine_ops_t;

typedef struct {
    dxb_tls_sock_ops_t   sock;
    void                *sock_user;
    dxb_tls_engine_ops_t engine;
    void                *eng_ctx;
    char                 sni_host[DXB_TLS_HOST_MAX];
    uint16_t             port;
    bool                 connected;
    /* Static bidirectional TLS record I/O buffer (33 KiB, zero malloc). */
    uint8_t              iobuf[DXB_TLS_IOBUF_SIZE * 2u];
} dxb_tls_client_t;

#ifdef __cplusplus
static_assert(sizeof(dxb_tls_client_t) <= DXB_TLS_STATIC_BUDGET,
              "dxb_tls_client_t must stay within 48 KiB static RAM budget");
#else
_Static_assert(sizeof(dxb_tls_client_t) <= DXB_TLS_STATIC_BUDGET,
               "dxb_tls_client_t must stay within 48 KiB static RAM budget");
#endif

void dxb_tls_init(dxb_tls_client_t *cli,
                  const dxb_tls_sock_ops_t *sock,
                  void *sock_user,
                  const dxb_tls_engine_ops_t *engine,
                  void *eng_ctx);

dxb_tls_err_t dxb_tls_connect(dxb_tls_client_t *cli, const char *host, uint16_t port);
int           dxb_tls_write_all(dxb_tls_client_t *cli, const uint8_t *buf, size_t len);
int           dxb_tls_read(dxb_tls_client_t *cli, uint8_t *buf, size_t cap);
void          dxb_tls_close(dxb_tls_client_t *cli);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_TLS_CLIENT_H */
