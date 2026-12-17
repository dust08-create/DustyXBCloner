#ifndef DUSTYXBCLONER_UI_QR_H
#define DUSTYXBCLONER_UI_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Compact freestanding QR Code encoder: byte mode, ECC level L,
 * versions 1-4 (21x21 .. 33x33 modules). Zero allocation; the caller
 * owns the fixed-size dxb_qr_t. Byte capacities are 17/32/53/78, so
 * the 48-byte Google device-flow URL fits version 3 with headroom.
 */
#define DXB_QR_MAX_VERSION 4u
#define DXB_QR_MAX_SIZE    33u
#define DXB_QR_MAX_PAYLOAD 78u

typedef struct {
    uint8_t version; /* 1..4, 0 if not encoded */
    uint8_t size;    /* modules per side: 21, 25, 29 or 33 */
    uint8_t mask;    /* chosen mask pattern 0..7 */
    /* Row-major modules, 1 = dark. Only the size*size prefix is valid. */
    uint8_t modules[DXB_QR_MAX_SIZE * DXB_QR_MAX_SIZE];
} dxb_qr_t;

/* Encode len bytes (not NUL-terminated input). Returns the module
 * dimension (21/25/29/33), or 0 if the payload exceeds version 4
 * ECC-L capacity or an argument is invalid. */
uint32_t dxb_qr_encode(const uint8_t *data, size_t len, dxb_qr_t *out);

/* Convenience wrapper for NUL-terminated text. */
uint32_t dxb_qr_encode_text(const char *text, dxb_qr_t *out);

/* Module lookup; out-of-range coordinates read as light (0), which
 * lets renderers fold the quiet zone into the same loop. */
static inline int dxb_qr_module(const dxb_qr_t *qr, int x, int y) {
    if (qr == NULL || x < 0 || y < 0 || x >= (int)qr->size ||
        y >= (int)qr->size) {
        return 0;
    }
    return qr->modules[(size_t)y * DXB_QR_MAX_SIZE + (size_t)x] != 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_UI_QR_H */
