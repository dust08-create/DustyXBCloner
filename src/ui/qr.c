#include "qr.h"

/*
 * QR Code (ISO/IEC 18004) encoder subset: byte mode, ECC level L,
 * versions 1-4, single ECC block. Freestanding C11, zero allocation,
 * no 64-bit division, no libc calls.
 *
 * Per-version parameters (ECC level L, one block in every case):
 *   version   size  data cw  ecc cw  byte capacity  alignment centre
 *   1         21    19       7       17             -
 *   2         25    34       10      32             18
 *   3         29    55       15      53             22
 *   4         33    80       20      78             26
 */
static const uint8_t k_data_cw[5] = {0u, 19u, 34u, 55u, 80u};
static const uint8_t k_ecc_cw[5] = {0u, 7u, 10u, 15u, 20u};
static const uint8_t k_align[5] = {0u, 0u, 18u, 22u, 26u};

#define QR_MAX_CW 100u /* version 4 total codewords */

typedef struct {
    uint8_t size;
    uint8_t mod[DXB_QR_MAX_SIZE][DXB_QR_MAX_SIZE];
    uint8_t fn[DXB_QR_MAX_SIZE][DXB_QR_MAX_SIZE]; /* function module */
} qr_canvas_t;

static void canvas_set(qr_canvas_t *c, int x, int y, int dark) {
    if (x >= 0 && y >= 0 && x < (int)c->size && y < (int)c->size) {
        c->mod[y][x] = dark ? 1u : 0u;
        c->fn[y][x] = 1u;
    }
}

/* ---- Reed-Solomon over GF(256), primitive polynomial 0x11D ---- */

static uint8_t gf_mul(uint8_t x, uint8_t y) {
    uint32_t z = 0u;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11Du);
        if (((y >> i) & 1u) != 0u) {
            z ^= x;
        }
    }
    return (uint8_t)z;
}

static void rs_ecc(const uint8_t *data, size_t data_len, uint8_t degree,
                   uint8_t *ecc_out) {
    /* Generator polynomial coefficients (highest degree first, the
     * leading 1 is implicit in the division loop below). */
    uint8_t gen[20];
    for (uint8_t i = 0u; i < degree; i++) {
        gen[i] = 0u;
    }
    gen[degree - 1u] = 1u;
    uint8_t root = 1u;
    for (uint8_t i = 0u; i < degree; i++) {
        for (uint8_t j = 0u; j < degree; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1u < degree) {
                gen[j] ^= gen[j + 1u];
            }
        }
        root = gf_mul(root, 0x02u);
    }

    uint8_t rem[20];
    for (uint8_t i = 0u; i < degree; i++) {
        rem[i] = 0u;
    }
    for (size_t i = 0u; i < data_len; i++) {
        uint8_t factor = (uint8_t)(data[i] ^ rem[0]);
        for (uint8_t j = 0u; j + 1u < degree; j++) {
            rem[j] = rem[j + 1u];
        }
        rem[degree - 1u] = 0u;
        for (uint8_t j = 0u; j < degree; j++) {
            rem[j] ^= gf_mul(gen[j], factor);
        }
    }
    for (uint8_t i = 0u; i < degree; i++) {
        ecc_out[i] = rem[i];
    }
}

/* ---- Data bitstream ---- */

static size_t build_data_codewords(const uint8_t *data, size_t len,
                                   uint8_t version, uint8_t *cw_out) {
    size_t cap_bits = (size_t)k_data_cw[version] * 8u;
    size_t bit_len = 0u;
    for (size_t i = 0u; i < (size_t)k_data_cw[version]; i++) {
        cw_out[i] = 0u;
    }
    /* Append val's low nbits, most significant bit first. */
    /* Mode indicator 0100 (byte), then 8-bit length (versions <= 9). */
    struct {
        uint32_t val;
        int nbits;
    } head[2] = {{0x4u, 4}, {(uint32_t)len, 8}};
    for (int h = 0; h < 2; h++) {
        for (int i = head[h].nbits - 1; i >= 0; i--) {
            if (((head[h].val >> i) & 1u) != 0u) {
                cw_out[bit_len >> 3] |= (uint8_t)(0x80u >> (bit_len & 7u));
            }
            bit_len++;
        }
    }
    for (size_t k = 0u; k < len; k++) {
        for (int i = 7; i >= 0; i--) {
            if (((data[k] >> i) & 1u) != 0u) {
                cw_out[bit_len >> 3] |= (uint8_t)(0x80u >> (bit_len & 7u));
            }
            bit_len++;
        }
    }
    /* Terminator (up to 4 zero bits), pad to a byte, then EC/11 pads.
     * The buffer is pre-zeroed, so only the pad bytes need writing. */
    size_t term = cap_bits - bit_len;
    if (term > 4u) {
        term = 4u;
    }
    bit_len += term;
    bit_len = (bit_len + 7u) & ~(size_t)7u;
    uint8_t pad = 0xECu;
    while (bit_len < cap_bits) {
        cw_out[bit_len >> 3] = pad;
        pad ^= 0xECu ^ 0x11u;
        bit_len += 8u;
    }
    return (size_t)k_data_cw[version];
}

/* ---- Function patterns ---- */

static void draw_function_patterns(qr_canvas_t *c, uint8_t version) {
    int size = (int)c->size;
    /* Timing patterns. */
    for (int i = 0; i < size; i++) {
        canvas_set(c, i, 6, i % 2 == 0);
        canvas_set(c, 6, i, i % 2 == 0);
    }
    /* Finder patterns with separators (centres at the three corners). */
    static const int8_t fc[3][2] = {{3, 3}, {0, 3}, {3, 0}};
    for (int k = 0; k < 3; k++) {
        int cx = (k == 1) ? size - 4 : fc[k][0];
        int cy = (k == 2) ? size - 4 : fc[k][1];
        for (int dy = -4; dy <= 4; dy++) {
            for (int dx = -4; dx <= 4; dx++) {
                int dist = dx > dy ? dx : dy;
                int adx = dx < 0 ? -dx : dx;
                int ady = dy < 0 ? -dy : dy;
                dist = adx > ady ? adx : ady;
                canvas_set(c, cx + dx, cy + dy, dist != 2 && dist != 4);
            }
        }
    }
    /* Alignment pattern (versions 2-4 have exactly one off-axis). */
    if (version >= 2u) {
        int a = (int)k_align[version];
        for (int dy = -2; dy <= 2; dy++) {
            for (int dx = -2; dx <= 2; dx++) {
                int adx = dx < 0 ? -dx : dx;
                int ady = dy < 0 ? -dy : dy;
                int dist = adx > ady ? adx : ady;
                canvas_set(c, a + dx, a + dy, dist != 1);
            }
        }
    }
    /* Reserve format-information cells (drawn per mask candidate).
     * Dummy light values for now; draw_format_bits overwrites them. */
    for (int i = 0; i <= 5; i++) {
        canvas_set(c, 8, i, 0);
        canvas_set(c, i, 8, 0);
    }
    canvas_set(c, 8, 7, 0);
    canvas_set(c, 8, 8, 0);
    canvas_set(c, 7, 8, 0);
    for (int i = 0; i < 8; i++) {
        canvas_set(c, size - 1 - i, 8, 0);
        canvas_set(c, 8, size - 1 - i, 0);
    }
    canvas_set(c, 8, size - 8, 1); /* dark module */
}

static int mask_bit(uint8_t mask, int x, int y) {
    switch (mask) {
        case 0: return (x + y) % 2 == 0;
        case 1: return y % 2 == 0;
        case 2: return x % 3 == 0;
        case 3: return (x + y) % 3 == 0;
        case 4: return (x / 3 + y / 2) % 2 == 0;
        case 5: return (x * y) % 2 + (x * y) % 3 == 0;
        case 6: return ((x * y) % 2 + (x * y) % 3) % 2 == 0;
        default: return ((x + y) % 2 + (x * y) % 3) % 2 == 0;
    }
}

static void draw_format_bits(qr_canvas_t *c, uint8_t mask) {
    int size = (int)c->size;
    /* ECC level L indicator is 01; 5 data bits, BCH(15,5) with
     * generator 0x537, XOR mask 0x5412. */
    uint32_t data = (1u << 3) | mask;
    uint32_t rem = data;
    for (int i = 0; i < 10; i++) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537u);
    }
    uint32_t bits = ((data << 10) | (rem & 0x3FFu)) ^ 0x5412u;
    /* First copy, around the top-left finder. */
    for (int i = 0; i <= 5; i++) {
        canvas_set(c, 8, i, (int)((bits >> i) & 1u));
    }
    canvas_set(c, 8, 7, (int)((bits >> 6) & 1u));
    canvas_set(c, 8, 8, (int)((bits >> 7) & 1u));
    canvas_set(c, 7, 8, (int)((bits >> 8) & 1u));
    for (int i = 9; i < 15; i++) {
        canvas_set(c, 14 - i, 8, (int)((bits >> i) & 1u));
    }
    /* Second copy, split along the other two finders. */
    for (int i = 0; i < 8; i++) {
        canvas_set(c, size - 1 - i, 8, (int)((bits >> i) & 1u));
    }
    for (int i = 8; i < 15; i++) {
        canvas_set(c, 8, size - 15 + i, (int)((bits >> i) & 1u));
    }
    canvas_set(c, 8, size - 8, 1); /* dark module */
}

static void place_data(qr_canvas_t *c, const uint8_t *cw, size_t cw_len,
                       uint8_t mask) {
    int size = (int)c->size;
    /* Remainder bits: none in version 1, seven in versions 2-4. */
    size_t total_bits = cw_len * 8u + (size == 21 ? 0u : 7u);
    size_t i = 0u;
    /* Two-column zigzag from the bottom right, skipping column 6. */
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (int vert = 0; vert < size; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int upward = ((right + 1) & 2) == 0;
                int y = upward ? size - 1 - vert : vert;
                if (c->fn[y][x] == 0u && i < total_bits) {
                    int bit = 0;
                    if (i < cw_len * 8u) {
                        bit = (cw[i >> 3] >> (7u - (i & 7u))) & 1u;
                    }
                    if (mask_bit(mask, x, y)) {
                        bit ^= 1;
                    }
                    c->mod[y][x] = (uint8_t)bit;
                    i++;
                }
            }
        }
    }
}

/* ---- Mask penalty scoring (ISO/IEC 18004 evaluation rules) ---- */

static int penalty_score(const qr_canvas_t *c) {
    int size = (int)c->size;
    int score = 0;
    /* Rule 1: runs of >= 5 same-colour modules in rows/columns. */
    for (int y = 0; y < size; y++) {
        int run = 1;
        for (int x = 1; x < size; x++) {
            if (c->mod[y][x] == c->mod[y][x - 1]) {
                run++;
            } else {
                if (run >= 5) {
                    score += 3 + (run - 5);
                }
                run = 1;
            }
        }
        if (run >= 5) {
            score += 3 + (run - 5);
        }
    }
    for (int x = 0; x < size; x++) {
        int run = 1;
        for (int y = 1; y < size; y++) {
            if (c->mod[y][x] == c->mod[y - 1][x]) {
                run++;
            } else {
                if (run >= 5) {
                    score += 3 + (run - 5);
                }
                run = 1;
            }
        }
        if (run >= 5) {
            score += 3 + (run - 5);
        }
    }
    /* Rule 2: 2x2 blocks of one colour. */
    for (int y = 0; y + 1 < size; y++) {
        for (int x = 0; x + 1 < size; x++) {
            uint8_t v = c->mod[y][x];
            if (v == c->mod[y][x + 1] && v == c->mod[y + 1][x] &&
                v == c->mod[y + 1][x + 1]) {
                score += 3;
            }
        }
    }
    /* Rule 3: finder-like 1011101 with a 4-module light run on
     * either side, in rows and columns. */
    static const uint8_t pat[7] = {1u, 0u, 1u, 1u, 1u, 0u, 1u};
    for (int y = 0; y < size; y++) {
        for (int x = 0; x + 7 <= size; x++) {
            int match = 1;
            for (int k = 0; k < 7; k++) {
                if (c->mod[y][x + k] != pat[k]) {
                    match = 0;
                    break;
                }
            }
            if (!match) {
                continue;
            }
            int before = (x >= 4);
            for (int k = 1; k <= 4 && before; k++) {
                before = c->mod[y][x - k] == 0u;
            }
            int after = (x + 11 <= size);
            for (int k = 7; k < 11 && after; k++) {
                after = c->mod[y][x + k] == 0u;
            }
            if (before || after) {
                score += 40;
            }
        }
    }
    for (int x = 0; x < size; x++) {
        for (int y = 0; y + 7 <= size; y++) {
            int match = 1;
            for (int k = 0; k < 7; k++) {
                if (c->mod[y + k][x] != pat[k]) {
                    match = 0;
                    break;
                }
            }
            if (!match) {
                continue;
            }
            int before = (y >= 4);
            for (int k = 1; k <= 4 && before; k++) {
                before = c->mod[y - k][x] == 0u;
            }
            int after = (y + 11 <= size);
            for (int k = 7; k < 11 && after; k++) {
                after = c->mod[y + k][x] == 0u;
            }
            if (before || after) {
                score += 40;
            }
        }
    }
    /* Rule 4: deviation of the dark-module proportion from 50%. */
    int dark = 0;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            dark += c->mod[y][x];
        }
    }
    int total = size * size;
    int num = dark * 20 - total * 10;
    if (num < 0) {
        num = -num;
    }
    int k = (num + total - 1) / total - 1;
    if (k > 0) {
        score += k * 10;
    }
    return score;
}

uint32_t dxb_qr_encode(const uint8_t *data, size_t len, dxb_qr_t *out) {
    if (out == NULL || (data == NULL && len > 0u) ||
        len > DXB_QR_MAX_PAYLOAD) {
        return 0u;
    }
    uint8_t version = 1u;
    while (version < DXB_QR_MAX_VERSION &&
           len > (size_t)k_data_cw[version] - 2u) {
        version++;
    }
    if (len > (size_t)k_data_cw[version] - 2u) {
        return 0u;
    }

    uint8_t cw[QR_MAX_CW];
    size_t data_len = build_data_codewords(data, len, version, cw);
    rs_ecc(cw, data_len, k_ecc_cw[version], cw + data_len);
    size_t total_cw = data_len + k_ecc_cw[version];

    qr_canvas_t base;
    for (int y = 0; y < (int)DXB_QR_MAX_SIZE; y++) {
        for (int x = 0; x < (int)DXB_QR_MAX_SIZE; x++) {
            base.mod[y][x] = 0u;
            base.fn[y][x] = 0u;
        }
    }
    base.size = (uint8_t)(17u + 4u * version);
    draw_function_patterns(&base, version);

    /* Keep only base + candidate canvases on the stack (~2.2 KiB
     * each); the best candidate so far is copied into *out. */
    int best_score = -1;
    uint8_t best_mask = 0u;
    out->version = version;
    out->size = base.size;
    for (uint8_t mask = 0u; mask < 8u; mask++) {
        qr_canvas_t cand = base;
        place_data(&cand, cw, total_cw, mask);
        draw_format_bits(&cand, mask);
        int score = penalty_score(&cand);
        if (best_score < 0 || score < best_score) {
            best_score = score;
            best_mask = mask;
            for (int y = 0; y < (int)DXB_QR_MAX_SIZE; y++) {
                for (int x = 0; x < (int)DXB_QR_MAX_SIZE; x++) {
                    out->modules[(size_t)y * DXB_QR_MAX_SIZE + (size_t)x] =
                        (x < (int)cand.size && y < (int)cand.size)
                            ? cand.mod[y][x]
                            : 0u;
                }
            }
        }
    }
    out->mask = best_mask;
    return base.size;
}

uint32_t dxb_qr_encode_text(const char *text, dxb_qr_t *out) {
    if (text == NULL) {
        return 0u;
    }
    size_t len = 0u;
    while (text[len] != '\0') {
        len++;
        if (len > DXB_QR_MAX_PAYLOAD) {
            return 0u;
        }
    }
    return dxb_qr_encode((const uint8_t *)text, len, out);
}
