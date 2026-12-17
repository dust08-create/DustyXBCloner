#include "tls_bearssl.h"
#include "tls_trust_anchors.h"
#include "../format/oxb_sync.h"
#include "../util/mem.h"

/* BearSSL epoch offset: days from 0000-01-01 to 1970-01-01. */
#define DXB_BEARSSL_UNIX_EPOCH_DAYS 719528u
#define DXB_SECONDS_PER_DAY         86400u

/*
 * 64-bit / 32-bit binary long division without libgcc (__udivdi3/__umoddi3)
 * so freestanding -nostdlib i686-elf builds link cleanly.
 */
static void u64_divmod_u32(uint64_t num, uint32_t den,
                           uint64_t *q_out, uint32_t *r_out) {
    uint64_t q = 0u;
    uint64_t r = 0u;
    for (int bit = 63; bit >= 0; bit--) {
        r = (r << 1) | ((num >> (unsigned)bit) & 1u);
        if (r >= (uint64_t)den) {
            r -= (uint64_t)den;
            q |= (1ULL << (unsigned)bit);
        }
    }
    if (q_out != NULL) {
        *q_out = q;
    }
    if (r_out != NULL) {
        *r_out = (uint32_t)r;
    }
}

void dxb_tls_unix_to_bearssl_time(uint64_t unix_sec,
                                  uint32_t *days_out,
                                  uint32_t *secs_out) {
    uint64_t days64 = 0u;
    uint32_t secs   = 0u;
    u64_divmod_u32(unix_sec, DXB_SECONDS_PER_DAY, &days64, &secs);
    uint64_t total_days = days64 + (uint64_t)DXB_BEARSSL_UNIX_EPOCH_DAYS;
    if (total_days > 0xFFFFFFFFULL) {
        total_days = 0xFFFFFFFFULL;
    }
    if (days_out != NULL) {
        *days_out = (uint32_t)total_days;
    }
    if (secs_out != NULL) {
        *secs_out = secs;
    }
}

static inline uint64_t read_tsc_counter(void) {
#if defined(__i386__) || defined(__x86_64__)
    uint32_t lo = 0u;
    uint32_t hi = 0u;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
#else
    return 0x5A5A5A5A12345678ULL;
#endif
}

static inline uint32_t read_acpi_pm_timer(void) {
#if defined(__i386__) && !defined(DXB_HOST_TEST) && !defined(__linux__) && !defined(_WIN32)
    uint32_t v = 0u;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"((uint16_t)0x8008u));
    return v;
#else
    return (uint32_t)(read_tsc_counter() & 0x00FFFFFFu);
#endif
}

static uint32_t g_entropy_seq = 0xD7B01234u;

void dxb_tls_gather_entropy(uint8_t out[32],
                            const uint8_t *confounder,
                            size_t confounder_len) {
    if (out == NULL) {
        return;
    }
    oxb_sha256_ctx_t h;
    oxb_sha256_init(&h);

    static const uint8_t domain[] = "DustyXBCloner-TLS-DRBG-v1";
    oxb_sha256_update(&h, domain, sizeof(domain) - 1u);

    g_entropy_seq += 0x9E3779B9u;
    oxb_sha256_update(&h, (const uint8_t *)&g_entropy_seq, sizeof(g_entropy_seq));

    /* Collect multiple rdtsc + ACPI PM timer samples to capture hardware jitter. */
    for (uint32_t i = 0u; i < 8u; i++) {
        uint64_t tsc = read_tsc_counter();
        uint32_t pm  = read_acpi_pm_timer();
        oxb_sha256_update(&h, (const uint8_t *)&tsc, sizeof(tsc));
        oxb_sha256_update(&h, (const uint8_t *)&pm, sizeof(pm));
    }

    if (confounder != NULL && confounder_len > 0u) {
        oxb_sha256_update(&h, confounder, confounder_len);
    }

    /* Fold stack address bits as an extra non-secret tie-breaker. */
    uintptr_t sp_hint = (uintptr_t)&h;
    oxb_sha256_update(&h, (const uint8_t *)&sp_hint, sizeof(sp_hint));

    oxb_sha256_final(&h, out);
}

void dxb_bearssl_init(dxb_bearssl_ctx_t *ctx,
                      const uint8_t *confounder,
                      size_t confounder_len) {
    if (ctx == NULL) {
        return;
    }
    dxb_memset(ctx, 0, sizeof(*ctx));
    if (confounder != NULL && confounder_len > 0u) {
        size_t n = confounder_len > sizeof(ctx->confounder)
                       ? sizeof(ctx->confounder)
                       : confounder_len;
        dxb_memcpy(ctx->confounder, confounder, n);
        ctx->confounder_len = n;
    }
}

void dxb_bearssl_set_utc_time(dxb_bearssl_ctx_t *ctx, uint64_t unix_sec) {
    if (ctx == NULL || unix_sec == 0u) {
        return;
    }
    dxb_tls_unix_to_bearssl_time(unix_sec, &ctx->sntp_days, &ctx->sntp_seconds);
    ctx->have_sntp_time = true;
}

size_t dxb_tls_trust_anchor_count(void) {
    return (size_t)DXB_TLS_TRUST_ANCHOR_COUNT;
}

bool dxb_tls_bearssl_available(void) {
#if defined(DXB_TLS_BACKEND_BEARSSL) && DXB_TLS_BACKEND_BEARSSL
    return true;
#else
    return false;
#endif
}

#if defined(DXB_TLS_BACKEND_BEARSSL) && DXB_TLS_BACKEND_BEARSSL

/* Freestanding Xbox has no OS RNG device; we inject PIII rdtsc+ACPI+MAC entropy explicitly. */
br_prng_seeder br_prng_seeder_system(const char **name) {
    if (name) *name = "none";
    return 0;
}

/*
 * X.509 wrapper around br_x509_minimal_context:
 * Delegates every check (chain, signature, basic constraints, key usage, SAN
 * hostname matching) to br_x509_minimal, and ONLY relaxes BR_ERR_X509_EXPIRED
 * when no SNTP clock is available (dead/removed Xbox clock capacitor).
 */
static void notime_start_chain(const br_x509_class **ctx, const char *server_name) {
    dxb_x509_notime_ctx_t *w = (dxb_x509_notime_ctx_t *)ctx;
    w->inner.vtable->start_chain(&w->inner.vtable, server_name);
}

static void notime_start_cert(const br_x509_class **ctx, uint32_t length) {
    dxb_x509_notime_ctx_t *w = (dxb_x509_notime_ctx_t *)ctx;
    w->inner.vtable->start_cert(&w->inner.vtable, length);
}

static void notime_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
    dxb_x509_notime_ctx_t *w = (dxb_x509_notime_ctx_t *)ctx;
    w->inner.vtable->append(&w->inner.vtable, buf, len);
}

static void notime_end_cert(const br_x509_class **ctx) {
    dxb_x509_notime_ctx_t *w = (dxb_x509_notime_ctx_t *)ctx;
    w->inner.vtable->end_cert(&w->inner.vtable);
}

static unsigned notime_end_chain(const br_x509_class **ctx) {
    dxb_x509_notime_ctx_t *w = (dxb_x509_notime_ctx_t *)ctx;
    unsigned err = w->inner.vtable->end_chain(&w->inner.vtable);
    if (err == BR_ERR_X509_EXPIRED && w->ignore_expiry) {
        w->inner.err = 0;
        return 0u;
    }
    return err;
}

static const br_x509_pkey *notime_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
    const dxb_x509_notime_ctx_t *w = (const dxb_x509_notime_ctx_t *)ctx;
    return w->inner.vtable->get_pkey(&w->inner.vtable, usages);
}

static const br_x509_class g_notime_x509_vtable = {
    sizeof(dxb_x509_notime_ctx_t),
    notime_start_chain,
    notime_start_cert,
    notime_append,
    notime_end_cert,
    notime_end_chain,
    notime_get_pkey
};

static int bearssl_low_read(void *read_ctx, unsigned char *data, size_t len) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)read_ctx;
    if (ctx == NULL || ctx->sock == NULL || ctx->sock->tcp_recv == NULL) {
        return -1;
    }
    int r = ctx->sock->tcp_recv(ctx->sock_user, data, len);
    return (r <= 0) ? -1 : r;
}

static int bearssl_low_write(void *write_ctx, const unsigned char *data, size_t len) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)write_ctx;
    if (ctx == NULL || ctx->sock == NULL || ctx->sock->tcp_send == NULL) {
        return -1;
    }
    int r = ctx->sock->tcp_send(ctx->sock_user, data, len);
    return (r <= 0) ? -1 : r;
}

/* Trimmed TLS 1.2 profile for Google APIs (fits well within <= 256 KB .xbe). */
static const uint16_t g_trimmed_suites[] = {
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256
};

static void bearssl_init_trimmed_profile(dxb_bearssl_ctx_t *ctx) {
    br_ssl_client_zero(&ctx->sc);
    br_ssl_engine_set_versions(&ctx->sc.eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(&ctx->sc.eng, g_trimmed_suites,
                             sizeof(g_trimmed_suites) / sizeof(g_trimmed_suites[0]));

    br_ssl_client_set_default_rsapub(&ctx->sc);
    br_ssl_engine_set_default_rsavrfy(&ctx->sc.eng);
    br_ssl_engine_set_default_ec(&ctx->sc.eng);
    br_ssl_engine_set_default_ecdsa(&ctx->sc.eng);

    br_ssl_engine_set_hash(&ctx->sc.eng, br_sha256_ID, &br_sha256_vtable);
    br_ssl_engine_set_hash(&ctx->sc.eng, br_sha384_ID, &br_sha384_vtable);
    br_ssl_engine_set_prf_sha256(&ctx->sc.eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_prf_sha384(&ctx->sc.eng, &br_tls12_sha384_prf);

    br_ssl_engine_set_chacha20(&ctx->sc.eng, &br_chacha20_ct_run);
    br_ssl_engine_set_poly1305(&ctx->sc.eng, &br_poly1305_ctmul_run);
    br_ssl_engine_set_aes_ctr(&ctx->sc.eng, &br_aes_ct_ctr_vtable);
    br_ssl_engine_set_ghash(&ctx->sc.eng, &br_ghash_ctmul32);

    br_ssl_engine_set_chapol(&ctx->sc.eng, &br_sslrec_in_chapol_vtable,
                             &br_sslrec_out_chapol_vtable);
    br_ssl_engine_set_gcm(&ctx->sc.eng, &br_sslrec_in_gcm_vtable,
                          &br_sslrec_out_gcm_vtable);

    br_x509_minimal_init(&ctx->xc_wrap.inner, &br_sha256_vtable,
                         DXB_TLS_TRUST_ANCHORS, DXB_TLS_TRUST_ANCHOR_COUNT);
    br_x509_minimal_set_hash(&ctx->xc_wrap.inner, br_sha256_ID, &br_sha256_vtable);
    br_x509_minimal_set_hash(&ctx->xc_wrap.inner, br_sha384_ID, &br_sha384_vtable);
    br_x509_minimal_set_rsa(&ctx->xc_wrap.inner, &br_rsa_i31_pkcs1_vrfy);
    br_x509_minimal_set_ecdsa(&ctx->xc_wrap.inner, &br_ec_all_m31,
                              &br_ecdsa_i31_vrfy_asn1);

    if (ctx->have_sntp_time) {
        br_x509_minimal_set_time(&ctx->xc_wrap.inner, ctx->sntp_days, ctx->sntp_seconds);
        ctx->xc_wrap.ignore_expiry = false;
    } else {
        /* Avoid time(NULL) under -nostdlib; preserve signature/chain/SAN checks. */
        br_x509_minimal_set_time(&ctx->xc_wrap.inner, DXB_BEARSSL_FALLBACK_DAYS, 0u);
        ctx->xc_wrap.ignore_expiry = true;
    }
    ctx->xc_wrap.vtable = &g_notime_x509_vtable;
    br_ssl_engine_set_x509(&ctx->sc.eng, &ctx->xc_wrap.vtable);
}

static int bearssl_handshake(void *eng_ctx, const char *sni_host,
                             const dxb_tls_sock_ops_t *sock, void *sock_user,
                             uint8_t *iobuf, size_t iobuf_len) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)eng_ctx;
    if (ctx == NULL || sni_host == NULL || sock == NULL ||
        iobuf == NULL || iobuf_len < BR_SSL_BUFSIZE_BIDI) {
        return DXB_TLS_ERR_INVALID;
    }

    ctx->sock          = sock;
    ctx->sock_user     = sock_user;
    ctx->last_br_error = 0;

    bearssl_init_trimmed_profile(ctx);
    br_ssl_engine_set_buffer(&ctx->sc.eng, iobuf, iobuf_len, 1);

    uint8_t seed[32];
    dxb_tls_gather_entropy(seed, ctx->confounder, ctx->confounder_len);
    br_ssl_engine_inject_entropy(&ctx->sc.eng, seed, sizeof(seed));
    dxb_memset(seed, 0, sizeof(seed));

    if (!br_ssl_client_reset(&ctx->sc, sni_host, 0)) {
        ctx->last_br_error = br_ssl_engine_last_error(&ctx->sc.eng);
        return DXB_TLS_ERR_HANDSHAKE;
    }

    br_sslio_init(&ctx->ioc, &ctx->sc.eng,
                  bearssl_low_read, ctx,
                  bearssl_low_write, ctx);

    if (br_sslio_flush(&ctx->ioc) != 0) {
        ctx->last_br_error = br_ssl_engine_last_error(&ctx->sc.eng);
        return DXB_TLS_ERR_HANDSHAKE;
    }

    if (br_ssl_engine_current_state(&ctx->sc.eng) == BR_SSL_CLOSED) {
        ctx->last_br_error = br_ssl_engine_last_error(&ctx->sc.eng);
        return DXB_TLS_ERR_HANDSHAKE;
    }
    return 0;
}

static int bearssl_write(void *eng_ctx, const uint8_t *buf, size_t len) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)eng_ctx;
    if (ctx == NULL || buf == NULL) {
        return -1;
    }
    if (len == 0u) {
        return 0;
    }
    if (br_sslio_write_all(&ctx->ioc, buf, len) != 0 ||
        br_sslio_flush(&ctx->ioc) != 0) {
        ctx->last_br_error = br_ssl_engine_last_error(&ctx->sc.eng);
        return -1;
    }
    return (int)len;
}

static int bearssl_read(void *eng_ctx, uint8_t *buf, size_t len) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)eng_ctx;
    if (ctx == NULL || buf == NULL) {
        return -1;
    }
    if (len == 0u) {
        return 0;
    }
    int r = br_sslio_read(&ctx->ioc, buf, len);
    if (r < 0) {
        int err = br_ssl_engine_last_error(&ctx->sc.eng);
        ctx->last_br_error = err;
        if (err == BR_ERR_OK) {
            return 0; /* clean TLS close_notify EOF */
        }
        return -1;
    }
    return r;
}

static void bearssl_close(void *eng_ctx) {
    dxb_bearssl_ctx_t *ctx = (dxb_bearssl_ctx_t *)eng_ctx;
    if (ctx == NULL) {
        return;
    }
    (void)br_sslio_close(&ctx->ioc);
}

#else /* !DXB_TLS_BACKEND_BEARSSL */

static int bearssl_handshake(void *eng_ctx, const char *sni_host,
                             const dxb_tls_sock_ops_t *sock, void *sock_user,
                             uint8_t *iobuf, size_t iobuf_len) {
    (void)eng_ctx; (void)sni_host; (void)sock; (void)sock_user;
    (void)iobuf; (void)iobuf_len;
    return DXB_TLS_ERR_NOBACKEND;
}

static int bearssl_write(void *eng_ctx, const uint8_t *buf, size_t len) {
    (void)eng_ctx; (void)buf; (void)len;
    return DXB_TLS_ERR_NOBACKEND;
}

static int bearssl_read(void *eng_ctx, uint8_t *buf, size_t len) {
    (void)eng_ctx; (void)buf; (void)len;
    return DXB_TLS_ERR_NOBACKEND;
}

static void bearssl_close(void *eng_ctx) {
    (void)eng_ctx;
}

#endif /* DXB_TLS_BACKEND_BEARSSL */

static const dxb_tls_engine_ops_t g_bearssl_ops = {
    bearssl_handshake,
    bearssl_write,
    bearssl_read,
    bearssl_close
};

const dxb_tls_engine_ops_t *dxb_tls_bearssl_ops(void) {
    return &g_bearssl_ops;
}
