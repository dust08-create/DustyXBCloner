#ifndef DUSTYXBCLONER_NET_TLS_BEARSSL_H
#define DUSTYXBCLONER_NET_TLS_BEARSSL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "tls_client.h"

#if defined(DXB_TLS_BACKEND_BEARSSL) && DXB_TLS_BACKEND_BEARSSL
#include <bearssl.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Static-RAM BearSSL TLS 1.2 Client Engine for Original Xbox (64 MB RAM)
 *
 * - Zero malloc/free: all BearSSL contexts live inside caller-owned static
 *   dxb_bearssl_ctx_t (~6 KiB) and reuse dxb_tls_client_t.iobuf (33 KiB).
 * - Trimmed TLS 1.2 cipher suite profile for Google APIs:
 *     ECDHE_ECDSA / ECDHE_RSA with CHACHA20_POLY1305_SHA256 & AES_128_GCM_SHA256
 * - Minimal embedded public root CA trust anchors:
 *     GTS Root R1, GTS Root R4, ISRG Root X1 (zero secrets).
 * - Handles dead/removed Xbox clock capacitors safely via optional SNTP UTC
 *   time or a signature-preserving no-time X.509 wrapper hook.
 * - Entropy seeded from x86 rdtsc + ACPI PM timer (0x8008) + EEPROM/MAC
 *   confounder (no RDRAND on Pentium III).
 */

#define DXB_BEARSSL_STATIC_BUDGET (16u * 1024u)

/* Baseline build-era date (2026-12-17 00:00:00 UTC) in BearSSL days since 0000-01-01. */
#define DXB_BEARSSL_FALLBACK_DAYS 740332u

#if defined(DXB_TLS_BACKEND_BEARSSL) && DXB_TLS_BACKEND_BEARSSL
typedef struct {
    const br_x509_class     *vtable;
    br_x509_minimal_context  inner;
    bool                     ignore_expiry;
} dxb_x509_notime_ctx_t;
#endif

typedef struct {
#if defined(DXB_TLS_BACKEND_BEARSSL) && DXB_TLS_BACKEND_BEARSSL
    br_ssl_client_context    sc;
    dxb_x509_notime_ctx_t    xc_wrap;
    br_sslio_context         ioc;
#endif
    const dxb_tls_sock_ops_t *sock;
    void                     *sock_user;
    uint8_t                  confounder[32];
    size_t                   confounder_len;
    uint32_t                 sntp_days;
    uint32_t                 sntp_seconds;
    bool                     have_sntp_time;
    int                      last_br_error;
} dxb_bearssl_ctx_t;

#ifdef __cplusplus
static_assert(sizeof(dxb_bearssl_ctx_t) <= DXB_BEARSSL_STATIC_BUDGET,
              "dxb_bearssl_ctx_t must stay within 16 KiB static RAM budget");
#else
_Static_assert(sizeof(dxb_bearssl_ctx_t) <= DXB_BEARSSL_STATIC_BUDGET,
               "dxb_bearssl_ctx_t must stay within 16 KiB static RAM budget");
#endif

/* Initialize static BearSSL context with optional EEPROM/MAC entropy confounder. */
void dxb_bearssl_init(dxb_bearssl_ctx_t *ctx,
                      const uint8_t *confounder,
                      size_t confounder_len);

/* Supply verified UTC time (e.g. from SNTP UDP :123) for strict X.509 date checks. */
void dxb_bearssl_set_utc_time(dxb_bearssl_ctx_t *ctx, uint64_t unix_sec);

/* Convert Unix epoch seconds to BearSSL (days since 0000-01-01, seconds in day).
 * Uses 32-bit-safe division (no __udivdi3/__umoddi3 under -nostdlib). */
void dxb_tls_unix_to_bearssl_time(uint64_t unix_sec,
                                  uint32_t *days_out,
                                  uint32_t *secs_out);

/* Gather 32 bytes of entropy from rdtsc, ACPI PM timer (on Xbox), and confounder. */
void dxb_tls_gather_entropy(uint8_t out[32],
                            const uint8_t *confounder,
                            size_t confounder_len);

/* Returns the BearSSL engine ops table for dxb_tls_init(). */
const dxb_tls_engine_ops_t *dxb_tls_bearssl_ops(void);

/* Returns true when compiled with DXB_TLS_BACKEND_BEARSSL=1. */
bool dxb_tls_bearssl_available(void);

/* Returns number of embedded public root CA trust anchors (3). */
size_t dxb_tls_trust_anchor_count(void);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_TLS_BEARSSL_H */
