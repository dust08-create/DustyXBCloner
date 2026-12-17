/*
 * DustyXBCloner - oxb-v1 block-hashed incremental sync + LZ4/sparse streamer
 * Copyright (C) DustyXBCloner contributors
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * See oxb_sync.h and docs/OXB_V1_SYNC.md. Zero allocation, no libc:
 * the small mem helpers below keep this file freestanding-safe on the
 * Xbox target and host-testable without the rest of the tree.
 */
#include "oxb_sync.h"

static void oxb_memset(void *dst, uint8_t v, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < len; i++) {
        d[i] = v;
    }
}

static void oxb_memcpy(void *dst, const void *src, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < len; i++) {
        d[i] = s[i];
    }
}

static uint32_t load_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* ------------------------------------------------------------------ */
/* SHA-256                                                            */
/* ------------------------------------------------------------------ */

static const uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32u - (n))))

static void sha256_compress(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROTR32(w[i - 15], 7) ^ ROTR32(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = ROTR32(w[i - 2], 17) ^ ROTR32(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = ROTR32(e, 6) ^ ROTR32(e, 11) ^ ROTR32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k_sha256_k[i] + w[i];
        uint32_t s0 = ROTR32(a, 2) ^ ROTR32(a, 13) ^ ROTR32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

void oxb_sha256_init(oxb_sha256_ctx_t *ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->total_len = 0;
    ctx->block_len = 0;
}

void oxb_sha256_update(oxb_sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (len == 0u) {
        return;
    }
    ctx->total_len += (uint64_t)len;
    while (len > 0u) {
        uint32_t room = OXB_SHA256_BLOCK_SIZE - ctx->block_len;
        uint32_t take = (len < (size_t)room) ? (uint32_t)len : room;
        oxb_memcpy(ctx->block + ctx->block_len, data, take);
        ctx->block_len += take;
        data += take;
        len -= take;
        if (ctx->block_len == OXB_SHA256_BLOCK_SIZE) {
            sha256_compress(ctx->state, ctx->block);
            ctx->block_len = 0;
        }
    }
}

void oxb_sha256_final(oxb_sha256_ctx_t *ctx, uint8_t out[OXB_SHA256_DIGEST_SIZE]) {
    uint64_t bit_len = ctx->total_len * 8u;
    uint8_t pad = 0x80u;
    /* Feed padding through update() without disturbing total_len. */
    uint64_t saved_total = ctx->total_len;
    oxb_sha256_update(ctx, &pad, 1u);
    uint8_t zero = 0u;
    while (ctx->block_len != 56u) {
        oxb_sha256_update(ctx, &zero, 1u);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++) {
        len_be[i] = (uint8_t)((bit_len >> (56 - i * 8)) & 0xFFu);
    }
    oxb_sha256_update(ctx, len_be, 8u);
    ctx->total_len = saved_total;
    for (int i = 0; i < 8; i++) {
        out[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xFFu);
    }
    oxb_memset(ctx, 0, sizeof(*ctx));
}

void oxb_sha256(const uint8_t *data, size_t len,
                uint8_t out[OXB_SHA256_DIGEST_SIZE]) {
    oxb_sha256_ctx_t ctx;
    oxb_sha256_init(&ctx);
    oxb_sha256_update(&ctx, data, len);
    oxb_sha256_final(&ctx, out);
}

bool oxb_sha256_equal(const uint8_t a[OXB_SHA256_DIGEST_SIZE],
                      const uint8_t b[OXB_SHA256_DIGEST_SIZE]) {
    uint8_t diff = 0u;
    for (uint32_t i = 0; i < OXB_SHA256_DIGEST_SIZE; i++) {
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    }
    return diff == 0u;
}

/* ------------------------------------------------------------------ */
/* LZ4 block codec                                                    */
/* ------------------------------------------------------------------ */

#define LZ4_MIN_MATCH 4u
#define LZ4_MAX_OFFSET 0xFFFFu

static uint32_t lz4_hash4(const uint8_t *p) {
    return (load_u32le(p) * 2654435761u) >> 20; /* 12-bit hash */
}

/* Emit a length extension run (255-terminated) for len >= 15 part. */
static bool lz4_emit_len(uint8_t *dst, uint32_t dst_cap, uint32_t *op,
                         uint32_t len) {
    while (len >= 255u) {
        if (*op >= dst_cap) {
            return false;
        }
        dst[(*op)++] = 255u;
        len -= 255u;
    }
    if (*op >= dst_cap) {
        return false;
    }
    dst[(*op)++] = (uint8_t)len;
    return true;
}

static bool lz4_emit_literals(uint8_t *dst, uint32_t dst_cap, uint32_t *op,
                              const uint8_t *lit, uint32_t lit_len,
                              uint32_t match_len) {
    /* token */
    if (*op >= dst_cap) {
        return false;
    }
    uint32_t token_pos = (*op)++;
    uint32_t lit_nib = (lit_len < 15u) ? lit_len : 15u;
    uint32_t match_nib = 0u;
    if (match_len > 0u) {
        uint32_t m = match_len - LZ4_MIN_MATCH;
        match_nib = (m < 15u) ? m : 15u;
    }
    dst[token_pos] = (uint8_t)((lit_nib << 4) | match_nib);
    if (lit_len >= 15u && !lz4_emit_len(dst, dst_cap, op, lit_len - 15u)) {
        return false;
    }
    if (*op + lit_len > dst_cap) {
        return false;
    }
    oxb_memcpy(dst + *op, lit, lit_len);
    *op += lit_len;
    return true;
}

uint32_t oxb_lz4_compress_block(oxb_lz4_scratch_t *scratch,
                                const uint8_t *src, uint32_t src_len,
                                uint8_t *dst, uint32_t dst_cap) {
    if (scratch == NULL || src == NULL || dst == NULL || src_len == 0u) {
        return 0u;
    }
    /* Table stores position+1 so 0 means empty. */
    oxb_memset(scratch->table, 0, sizeof(scratch->table));

    uint32_t op = 0u;
    uint32_t anchor = 0u; /* start of pending literals */
    uint32_t ip = 0u;
    /* Reference-decoder safety rules: a match may not start in the
     * last 12 bytes and may not end in the last 5 bytes. */
    if (src_len > 12u) {
        uint32_t match_limit = src_len - 5u;
        uint32_t search_limit = src_len - 12u;
        uint32_t step = 1u;
        uint32_t search_match = 0u;
        while (ip <= search_limit) {
            uint32_t h = lz4_hash4(src + ip);
            uint32_t cand_plus = scratch->table[h];
            scratch->table[h] = ip + 1u;
            bool found = false;
            if (cand_plus != 0u) {
                uint32_t cand = cand_plus - 1u;
                if (cand < ip && ip - cand <= LZ4_MAX_OFFSET &&
                    load_u32le(src + cand) == load_u32le(src + ip)) {
                    search_match = cand;
                    found = true;
                }
            }
            if (!found) {
                ip += step;
                step = (step < 64u) ? step + 1u : step;
                continue;
            }
            step = 1u;
            /* Extend the match backwards into the literals if possible. */
            while (ip > anchor && search_match > 0u &&
                   src[ip - 1u] == src[search_match - 1u]) {
                ip--;
                search_match--;
            }
            uint32_t match_len = LZ4_MIN_MATCH;
            while (ip + match_len < match_limit &&
                   src[search_match + match_len] == src[ip + match_len]) {
                match_len++;
            }
            if (!lz4_emit_literals(dst, dst_cap, &op, src + anchor,
                                   ip - anchor, match_len)) {
                return 0u;
            }
            if (op + 2u > dst_cap) {
                return 0u;
            }
            uint32_t offset = ip - search_match;
            dst[op++] = (uint8_t)(offset & 0xFFu);
            dst[op++] = (uint8_t)((offset >> 8) & 0xFFu);
            if (match_len - LZ4_MIN_MATCH >= 15u &&
                !lz4_emit_len(dst, dst_cap, &op,
                              match_len - LZ4_MIN_MATCH - 15u)) {
                return 0u;
            }
            ip += match_len;
            anchor = ip;
            /* Seed the table near the match end to find the next one. */
            if (ip >= 2u && ip - 2u <= search_limit) {
                scratch->table[lz4_hash4(src + ip - 2u)] = ip - 2u + 1u;
            }
        }
    }
    /* Final literals-only sequence. */
    if (!lz4_emit_literals(dst, dst_cap, &op, src + anchor,
                           src_len - anchor, 0u)) {
        return 0u;
    }
    return op;
}

bool oxb_lz4_decompress_block(const uint8_t *src, uint32_t src_len,
                              uint8_t *dst, uint32_t dst_len) {
    if (src == NULL || dst == NULL) {
        return false;
    }
    uint32_t ip = 0u;
    uint32_t op = 0u;
    while (ip < src_len) {
        uint8_t token = src[ip++];
        uint32_t lit_len = (uint32_t)(token >> 4);
        if (lit_len == 15u) {
            uint8_t b;
            do {
                if (ip >= src_len) {
                    return false;
                }
                b = src[ip++];
                lit_len += b;
                if (lit_len > dst_len) { /* overflow / nonsense guard */
                    return false;
                }
            } while (b == 255u);
        }
        if (lit_len > src_len - ip || lit_len > dst_len - op) {
            return false;
        }
        oxb_memcpy(dst + op, src + ip, lit_len);
        ip += lit_len;
        op += lit_len;
        if (ip == src_len) {
            break; /* final literals-only sequence */
        }
        if (src_len - ip < 2u) {
            return false;
        }
        uint32_t offset = (uint32_t)src[ip] | ((uint32_t)src[ip + 1u] << 8);
        ip += 2u;
        if (offset == 0u || offset > op) {
            return false;
        }
        uint32_t match_len = (uint32_t)(token & 0x0Fu);
        if (match_len == 15u) {
            uint8_t b;
            do {
                if (ip >= src_len) {
                    return false;
                }
                b = src[ip++];
                match_len += b;
                if (match_len > dst_len) {
                    return false;
                }
            } while (b == 255u);
        }
        match_len += LZ4_MIN_MATCH;
        if (match_len > dst_len - op) {
            return false;
        }
        /* Byte-wise copy handles overlapping matches correctly. */
        for (uint32_t i = 0; i < match_len; i++) {
            dst[op] = dst[op - offset];
            op++;
        }
    }
    return op == dst_len;
}

/* ------------------------------------------------------------------ */
/* Segment encode/decode                                              */
/* ------------------------------------------------------------------ */

bool oxb_block_is_zero(const uint8_t *data, uint32_t len) {
    uint32_t i = 0u;
    while (i + 4u <= len) {
        if (load_u32le(data + i) != 0u) {
            return false;
        }
        i += 4u;
    }
    while (i < len) {
        if (data[i] != 0u) {
            return false;
        }
        i++;
    }
    return true;
}

static uint32_t blocks_present_for(uint32_t raw_len) {
    return (raw_len + OXC_BLOCK_SIZE - 1u) / OXC_BLOCK_SIZE;
}

static uint32_t block_raw_len(uint32_t raw_len, uint32_t block_index) {
    uint32_t off = block_index * OXC_BLOCK_SIZE;
    uint32_t remain = raw_len - off;
    return (remain < OXC_BLOCK_SIZE) ? remain : OXC_BLOCK_SIZE;
}

/*
 * Encode one block's payload (no length prefix) into dst.
 * Sets *is_zero / *is_raw. Returns payload length; for a zero block
 * the length is 0 and nothing is written. Caller guarantees dst_cap
 * >= block len + OXB_LZ4_COMPRESS_BOUND slack handled by checks here:
 * if the payload cannot fit, returns UINT32_MAX.
 */
static uint32_t encode_block_payload(const uint8_t *block, uint32_t len,
                                     bool use_lz4, uint8_t *dst,
                                     uint32_t dst_cap, bool *is_zero,
                                     bool *is_raw,
                                     oxb_lz4_scratch_t *scratch) {
    *is_zero = oxb_block_is_zero(block, len);
    *is_raw = false;
    if (*is_zero) {
        return 0u;
    }
    if (use_lz4 && scratch != NULL && len >= 16u) {
        /* Compress into dst only if there is room for the bound;
         * otherwise fall through to raw (which needs len bytes). */
        if (dst_cap >= OXB_LZ4_COMPRESS_BOUND(len)) {
            uint32_t clen = oxb_lz4_compress_block(scratch, block, len,
                                                   dst, dst_cap);
            /* DESIGN.md rule: >=98% of raw size is stored raw. */
            if (clen != 0u && clen < len && clen * 100u < len * 98u) {
                return clen;
            }
        }
    }
    if (dst_cap < len) {
        return UINT32_MAX;
    }
    oxb_memcpy(dst, block, len);
    *is_raw = true;
    return len;
}

bool oxb_segment_encode_ex(const uint8_t *raw, uint32_t raw_len,
                           uint64_t raw_lba, bool use_lz4,
                           uint8_t *stored, uint32_t stored_cap,
                           oxc_segment_header_t *hdr_out,
                           oxb_lz4_scratch_t *scratch) {
    if (hdr_out != NULL) {
        oxb_memset(hdr_out, 0, sizeof(*hdr_out));
    }
    if (raw == NULL || stored == NULL || hdr_out == NULL ||
        raw_len == 0u || raw_len > OXC_SEGMENT_RAW_MAX) {
        return false;
    }
    uint32_t nblocks = blocks_present_for(raw_len);
    uint64_t zero_mask = 0u;
    uint64_t raw_mask = 0u;
    uint32_t op = 0u;
    bool any_lz4 = false;
    for (uint32_t i = 0; i < nblocks; i++) {
        uint32_t blen = block_raw_len(raw_len, i);
        const uint8_t *block = raw + i * OXC_BLOCK_SIZE;
        bool is_zero = false;
        bool is_raw = false;
        if (oxb_block_is_zero(block, blen)) {
            zero_mask |= (1ULL << i);
            continue;
        }
        if (stored_cap - op < 4u) {
            oxb_memset(hdr_out, 0, sizeof(*hdr_out));
            return false;
        }
        uint32_t plen = encode_block_payload(block, blen, use_lz4,
                                             stored + op + 4u,
                                             stored_cap - op - 4u,
                                             &is_zero, &is_raw, scratch);
        if (plen == UINT32_MAX || plen == 0u) {
            oxb_memset(hdr_out, 0, sizeof(*hdr_out));
            return false;
        }
        store_u32le(stored + op, plen);
        op += 4u + plen;
        if (is_raw) {
            raw_mask |= (1ULL << i);
        } else {
            any_lz4 = true;
        }
    }
    hdr_out->flags = 0u;
    if (zero_mask != 0u) {
        hdr_out->flags |= OXC_FLAG_ZERO_SKIP;
    }
    if (any_lz4) {
        hdr_out->flags |= OXC_FLAG_LZ4;
    }
    hdr_out->raw_lba = raw_lba;
    hdr_out->raw_len = raw_len;
    hdr_out->stored_len = op;
    hdr_out->block_zero_mask = zero_mask;
    hdr_out->block_raw_mask = raw_mask;
    oxb_sha256(raw, raw_len, hdr_out->sha256_raw);
    oxb_sha256(stored, op, hdr_out->sha256_stored);
    oxc_segment_header_finalize(hdr_out);
    return true;
}

uint32_t oxb_segment_encode(const uint8_t *raw, uint32_t raw_len,
                            uint64_t raw_lba, bool use_lz4,
                            uint8_t *stored, uint32_t stored_cap,
                            oxc_segment_header_t *hdr_out,
                            oxb_lz4_scratch_t *scratch) {
    if (!oxb_segment_encode_ex(raw, raw_len, raw_lba, use_lz4, stored,
                               stored_cap, hdr_out, scratch)) {
        return 0u;
    }
    return hdr_out->stored_len;
}

bool oxb_segment_decode(const oxc_segment_header_t *hdr,
                        const uint8_t *stored, uint32_t stored_len,
                        uint8_t *raw_out, uint32_t raw_cap) {
    if (hdr == NULL || raw_out == NULL) {
        return false;
    }
    uint32_t raw_len = hdr->raw_len;
    bool ok = false;
    if (raw_len == 0u || raw_len > OXC_SEGMENT_RAW_MAX ||
        raw_cap < raw_len || stored == NULL ||
        stored_len != hdr->stored_len ||
        stored_len > OXC_SEGMENT_STORED_MAX ||
        !oxc_segment_header_validate(hdr)) {
        goto done;
    }
    if ((hdr->flags & ~(OXC_FLAG_LZ4 | OXC_FLAG_FATX_SPARSE |
                        OXC_FLAG_ZERO_SKIP)) != 0u) {
        goto done;
    }
    {
        uint32_t nblocks = blocks_present_for(raw_len);
        uint64_t valid_mask = (nblocks == 64u) ? UINT64_MAX
                                               : ((1ULL << nblocks) - 1u);
        if ((hdr->block_zero_mask & ~valid_mask) != 0u ||
            (hdr->block_raw_mask & ~valid_mask) != 0u ||
            (hdr->block_zero_mask & hdr->block_raw_mask) != 0u) {
            goto done;
        }
        uint8_t digest[OXB_SHA256_DIGEST_SIZE];
        oxb_sha256(stored, stored_len, digest);
        if (!oxb_sha256_equal(digest, hdr->sha256_stored)) {
            goto done;
        }
        uint32_t ip = 0u;
        for (uint32_t i = 0; i < nblocks; i++) {
            uint32_t blen = block_raw_len(raw_len, i);
            uint8_t *block = raw_out + i * OXC_BLOCK_SIZE;
            if ((hdr->block_zero_mask & (1ULL << i)) != 0u) {
                oxb_memset(block, 0, blen);
                continue;
            }
            if (stored_len - ip < 4u) {
                goto done;
            }
            uint32_t plen = load_u32le(stored + ip);
            ip += 4u;
            if (plen == 0u || plen > stored_len - ip ||
                plen > OXC_BLOCK_SIZE) {
                goto done;
            }
            if ((hdr->block_raw_mask & (1ULL << i)) != 0u) {
                if (plen != blen) {
                    goto done;
                }
                oxb_memcpy(block, stored + ip, plen);
            } else {
                if (!oxb_lz4_decompress_block(stored + ip, plen,
                                              block, blen)) {
                    goto done;
                }
            }
            ip += plen;
        }
        if (ip != stored_len) {
            goto done;
        }
        oxb_sha256(raw_out, raw_len, digest);
        if (!oxb_sha256_equal(digest, hdr->sha256_raw)) {
            goto done;
        }
        ok = true;
    }
done:
    if (!ok && raw_len <= OXC_SEGMENT_RAW_MAX && raw_cap >= raw_len) {
        oxb_memset(raw_out, 0, raw_len);
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* Block hash table + diff                                            */
/* ------------------------------------------------------------------ */

void oxb_segment_block_hashes(const uint8_t *raw, uint32_t raw_len,
                              uint8_t out[OXC_BLOCKS_PER_SEGMENT]
                                         [OXB_SHA256_DIGEST_SIZE]) {
    uint32_t nblocks = (raw_len == 0u) ? 0u : blocks_present_for(raw_len);
    for (uint32_t i = 0; i < OXC_BLOCKS_PER_SEGMENT; i++) {
        if (i < nblocks) {
            oxb_sha256(raw + i * OXC_BLOCK_SIZE,
                       block_raw_len(raw_len, i), out[i]);
        } else {
            oxb_sha256(NULL, 0u, out[i]);
        }
    }
}

uint64_t oxb_sync_changed_blocks(
    const uint8_t old_table[OXC_BLOCKS_PER_SEGMENT][OXB_SHA256_DIGEST_SIZE],
    const uint8_t new_table[OXC_BLOCKS_PER_SEGMENT][OXB_SHA256_DIGEST_SIZE],
    uint32_t blocks_present) {
    uint64_t mask = 0u;
    if (blocks_present > OXC_BLOCKS_PER_SEGMENT) {
        blocks_present = OXC_BLOCKS_PER_SEGMENT;
    }
    for (uint32_t i = 0; i < blocks_present; i++) {
        if (!oxb_sha256_equal(old_table[i], new_table[i])) {
            mask |= (1ULL << i);
        }
    }
    return mask;
}

uint64_t oxb_sync_diff_segments(
    const uint8_t (*old_hashes)[OXB_SHA256_DIGEST_SIZE],
    const uint8_t (*new_hashes)[OXB_SHA256_DIGEST_SIZE],
    uint64_t count, uint64_t base_index,
    oxb_sync_changed_fn on_changed, void *user) {
    uint64_t changed = 0u;
    for (uint64_t i = 0; i < count; i++) {
        if (!oxb_sha256_equal(old_hashes[i], new_hashes[i])) {
            changed++;
            if (on_changed != NULL) {
                on_changed(user, base_index + i);
            }
        }
    }
    return changed;
}

uint64_t oxb_total_segment_count(uint64_t total_raw_len) {
    return (total_raw_len + OXC_SEGMENT_RAW_MAX - 1u) / OXC_SEGMENT_RAW_MAX;
}

uint32_t oxb_total_volume_count(uint64_t total_raw_len) {
    uint64_t segs = oxb_total_segment_count(total_raw_len);
    return (uint32_t)((segs + OXC_VOLUME_MAX_SEGMENTS - 1u) /
                      OXC_VOLUME_MAX_SEGMENTS);
}

uint32_t oxb_volume_segment_count(uint64_t total_raw_len, uint32_t vol_index) {
    uint64_t segs = oxb_total_segment_count(total_raw_len);
    uint64_t base = (uint64_t)vol_index * OXC_VOLUME_MAX_SEGMENTS;
    if (base >= segs) {
        return 0u;
    }
    uint64_t remain = segs - base;
    return (remain > OXC_VOLUME_MAX_SEGMENTS)
               ? OXC_VOLUME_MAX_SEGMENTS
               : (uint32_t)remain;
}

/* ------------------------------------------------------------------ */
/* Single-block transfer record                                       */
/* ------------------------------------------------------------------ */

uint32_t oxb_block_record_encode(const uint8_t *raw, uint32_t raw_len,
                                 uint64_t segment_index, uint32_t block_index,
                                 bool use_lz4,
                                 uint8_t *out, uint32_t out_cap,
                                 oxb_lz4_scratch_t *scratch) {
    if (raw == NULL || out == NULL || raw_len == 0u ||
        raw_len > OXC_BLOCK_SIZE || block_index >= OXC_BLOCKS_PER_SEGMENT ||
        out_cap < OXB_BLOCK_RECORD_HEADER_SIZE) {
        return 0u;
    }
    oxb_block_record_header_t hdr;
    oxb_memset(&hdr, 0, sizeof(hdr));
    hdr.magic = OXB_BLOCK_RECORD_MAGIC;
    hdr.segment_index = segment_index;
    hdr.block_index = block_index;
    hdr.raw_len = raw_len;
    oxb_sha256(raw, raw_len, hdr.sha256_raw);

    bool is_zero = false;
    bool is_raw = false;
    uint32_t plen = encode_block_payload(
        raw, raw_len, use_lz4, out + OXB_BLOCK_RECORD_HEADER_SIZE,
        out_cap - OXB_BLOCK_RECORD_HEADER_SIZE, &is_zero, &is_raw, scratch);
    if (plen == UINT32_MAX) {
        return 0u;
    }
    hdr.flags = is_zero ? OXB_BLOCK_FLAG_ZERO
                        : (is_raw ? OXB_BLOCK_FLAG_RAW : OXB_BLOCK_FLAG_LZ4);
    hdr.stored_len = plen;
    hdr.header_crc32 = 0u;
    hdr.header_crc32 = oxos_crc32(&hdr, sizeof(hdr));
    oxb_memcpy(out, &hdr, sizeof(hdr));
    return OXB_BLOCK_RECORD_HEADER_SIZE + plen;
}

bool oxb_block_record_decode(const uint8_t *record, uint32_t record_len,
                             uint8_t *raw_out, uint32_t raw_cap,
                             oxb_block_record_header_t *hdr_out) {
    bool ok = false;
    oxb_block_record_header_t hdr;
    oxb_memset(&hdr, 0, sizeof(hdr));
    if (record == NULL || raw_out == NULL ||
        record_len < OXB_BLOCK_RECORD_HEADER_SIZE) {
        goto done;
    }
    oxb_memcpy(&hdr, record, sizeof(hdr));
    if (hdr.magic != OXB_BLOCK_RECORD_MAGIC ||
        hdr.raw_len == 0u || hdr.raw_len > OXC_BLOCK_SIZE ||
        hdr.block_index >= OXC_BLOCKS_PER_SEGMENT ||
        raw_cap < hdr.raw_len ||
        record_len != OXB_BLOCK_RECORD_HEADER_SIZE + hdr.stored_len) {
        goto done;
    }
    {
        oxb_block_record_header_t copy = hdr;
        copy.header_crc32 = 0u;
        if (oxos_crc32(&copy, sizeof(copy)) != hdr.header_crc32) {
            goto done;
        }
    }
    {
        const uint8_t *payload = record + OXB_BLOCK_RECORD_HEADER_SIZE;
        if (hdr.flags == OXB_BLOCK_FLAG_ZERO) {
            if (hdr.stored_len != 0u) {
                goto done;
            }
            oxb_memset(raw_out, 0, hdr.raw_len);
        } else if (hdr.flags == OXB_BLOCK_FLAG_RAW) {
            if (hdr.stored_len != hdr.raw_len) {
                goto done;
            }
            oxb_memcpy(raw_out, payload, hdr.raw_len);
        } else if (hdr.flags == OXB_BLOCK_FLAG_LZ4) {
            if (hdr.stored_len == 0u || hdr.stored_len > OXC_BLOCK_SIZE ||
                !oxb_lz4_decompress_block(payload, hdr.stored_len,
                                          raw_out, hdr.raw_len)) {
                goto done;
            }
        } else {
            goto done;
        }
        uint8_t digest[OXB_SHA256_DIGEST_SIZE];
        oxb_sha256(raw_out, hdr.raw_len, digest);
        if (!oxb_sha256_equal(digest, hdr.sha256_raw)) {
            goto done;
        }
        ok = true;
    }
done:
    if (hdr_out != NULL) {
        *hdr_out = hdr;
    }
    if (!ok && hdr.raw_len <= OXC_BLOCK_SIZE && raw_cap >= hdr.raw_len &&
        raw_out != NULL) {
        oxb_memset(raw_out, 0, hdr.raw_len);
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* Volume backup / restore streamers                                  */
/* ------------------------------------------------------------------ */

static void stats_add_segment(oxb_stream_stats_t *st,
                              const oxc_segment_header_t *hdr) {
    if (st == NULL) {
        return;
    }
    st->raw_bytes += hdr->raw_len;
    st->segments += 1u;
    uint32_t nblocks = blocks_present_for(hdr->raw_len);
    for (uint32_t i = 0; i < nblocks; i++) {
        if ((hdr->block_zero_mask & (1ULL << i)) != 0u) {
            st->zero_blocks++;
        } else if ((hdr->block_raw_mask & (1ULL << i)) != 0u) {
            st->raw_blocks++;
        } else {
            st->lz4_blocks++;
        }
    }
}

bool oxb_backup_stream(oxb_read_at_fn read_at, oxb_write_seq_fn write_seq,
                       oxb_volume_begin_fn on_volume_begin, void *user,
                       uint32_t part_id, uint64_t total_raw_len,
                       uint64_t start_lba, bool use_lz4,
                       uint8_t *raw_buf, uint8_t *stored_buf,
                       oxb_lz4_scratch_t *scratch,
                       oxb_stream_stats_t *stats_out) {
    if (stats_out != NULL) {
        oxb_memset(stats_out, 0, sizeof(*stats_out));
    }
    if (read_at == NULL || write_seq == NULL || raw_buf == NULL ||
        stored_buf == NULL || total_raw_len == 0u) {
        return false;
    }
    uint32_t volumes = oxb_total_volume_count(total_raw_len);
    for (uint32_t vol = 0; vol < volumes; vol++) {
        uint32_t seg_count = oxb_volume_segment_count(total_raw_len, vol);
        uint64_t vol_raw_off = (uint64_t)vol * OXC_VOLUME_MAX_SEGMENTS *
                               OXC_SEGMENT_RAW_MAX;
        uint64_t vol_raw_len = total_raw_len - vol_raw_off;
        uint64_t vol_cap = (uint64_t)OXC_VOLUME_MAX_SEGMENTS *
                           OXC_SEGMENT_RAW_MAX;
        if (vol_raw_len > vol_cap) {
            vol_raw_len = vol_cap;
        }
        if (on_volume_begin != NULL &&
            !on_volume_begin(user, vol, seg_count)) {
            return false;
        }
        oxc_volume_header_t vhdr;
        oxb_memset(&vhdr, 0, sizeof(vhdr));
        vhdr.part_id = part_id;
        vhdr.vol_index = vol;
        vhdr.start_lba = start_lba + vol_raw_off / 512u;
        vhdr.total_raw_len = vol_raw_len;
        vhdr.segment_count = seg_count;
        vhdr.flags = OXC_FLAG_ZERO_SKIP | (use_lz4 ? OXC_FLAG_LZ4 : 0u);
        oxc_volume_header_finalize(&vhdr);
        if (!write_seq(user, (const uint8_t *)&vhdr, sizeof(vhdr))) {
            return false;
        }
        if (stats_out != NULL) {
            stats_out->stored_bytes += sizeof(vhdr);
        }
        for (uint32_t s = 0; s < seg_count; s++) {
            uint64_t seg_off = vol_raw_off +
                               (uint64_t)s * OXC_SEGMENT_RAW_MAX;
            uint64_t remain = total_raw_len - seg_off;
            uint32_t raw_len = (remain > OXC_SEGMENT_RAW_MAX)
                                   ? OXC_SEGMENT_RAW_MAX
                                   : (uint32_t)remain;
            if (!read_at(user, seg_off, raw_buf, raw_len)) {
                return false;
            }
            oxc_segment_header_t shdr;
            if (!oxb_segment_encode_ex(raw_buf, raw_len,
                                       start_lba + seg_off / 512u,
                                       use_lz4, stored_buf,
                                       OXC_SEGMENT_STORED_MAX,
                                       &shdr, scratch)) {
                return false;
            }
            if (!write_seq(user, (const uint8_t *)&shdr, sizeof(shdr)) ||
                (shdr.stored_len > 0u &&
                 !write_seq(user, stored_buf, shdr.stored_len))) {
                return false;
            }
            if (stats_out != NULL) {
                stats_out->stored_bytes += sizeof(shdr) + shdr.stored_len;
            }
            stats_add_segment(stats_out, &shdr);
        }
    }
    return true;
}

bool oxb_restore_stream(oxb_read_seq_fn read_seq,
                        oxb_write_at_lba_fn write_at_lba, void *user,
                        uint32_t part_id, uint64_t total_raw_len,
                        uint64_t start_lba,
                        uint8_t *raw_buf, uint8_t *stored_buf,
                        oxb_stream_stats_t *stats_out) {
    if (stats_out != NULL) {
        oxb_memset(stats_out, 0, sizeof(*stats_out));
    }
    if (read_seq == NULL || write_at_lba == NULL || raw_buf == NULL ||
        stored_buf == NULL || total_raw_len == 0u) {
        return false;
    }
    uint32_t volumes = oxb_total_volume_count(total_raw_len);
    for (uint32_t vol = 0; vol < volumes; vol++) {
        uint32_t seg_count = oxb_volume_segment_count(total_raw_len, vol);
        uint64_t vol_raw_off = (uint64_t)vol * OXC_VOLUME_MAX_SEGMENTS *
                               OXC_SEGMENT_RAW_MAX;
        uint64_t vol_raw_len = total_raw_len - vol_raw_off;
        uint64_t vol_cap = (uint64_t)OXC_VOLUME_MAX_SEGMENTS *
                           OXC_SEGMENT_RAW_MAX;
        if (vol_raw_len > vol_cap) {
            vol_raw_len = vol_cap;
        }
        oxc_volume_header_t vhdr;
        if (!read_seq(user, (uint8_t *)&vhdr, sizeof(vhdr)) ||
            !oxc_volume_header_validate(&vhdr) ||
            vhdr.part_id != part_id || vhdr.vol_index != vol ||
            vhdr.segment_count != seg_count ||
            vhdr.total_raw_len != vol_raw_len ||
            vhdr.start_lba != start_lba + vol_raw_off / 512u) {
            return false;
        }
        if (stats_out != NULL) {
            stats_out->stored_bytes += sizeof(vhdr);
        }
        for (uint32_t s = 0; s < seg_count; s++) {
            uint64_t seg_off = vol_raw_off +
                               (uint64_t)s * OXC_SEGMENT_RAW_MAX;
            uint64_t remain = total_raw_len - seg_off;
            uint32_t raw_len = (remain > OXC_SEGMENT_RAW_MAX)
                                   ? OXC_SEGMENT_RAW_MAX
                                   : (uint32_t)remain;
            oxc_segment_header_t shdr;
            if (!read_seq(user, (uint8_t *)&shdr, sizeof(shdr)) ||
                !oxc_segment_header_validate(&shdr) ||
                shdr.raw_len != raw_len ||
                shdr.raw_lba != start_lba + seg_off / 512u ||
                shdr.stored_len > OXC_SEGMENT_STORED_MAX) {
                return false;
            }
            if (shdr.stored_len > 0u &&
                !read_seq(user, stored_buf, shdr.stored_len)) {
                return false;
            }
            /* Verify fully in RAM; only then write to disk. */
            if (!oxb_segment_decode(&shdr, stored_buf, shdr.stored_len,
                                    raw_buf, OXC_SEGMENT_RAW_MAX)) {
                return false;
            }
            if (!write_at_lba(user, shdr.raw_lba, raw_buf, shdr.raw_len)) {
                return false;
            }
            if (stats_out != NULL) {
                stats_out->stored_bytes += sizeof(shdr) + shdr.stored_len;
            }
            stats_add_segment(stats_out, &shdr);
        }
    }
    return true;
}
