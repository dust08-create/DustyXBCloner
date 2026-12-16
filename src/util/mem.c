#include "mem.h"

void *dxb_memset(void *dst, int val, size_t len) {
    uint8_t *p = (uint8_t *)dst;
    uint8_t b = (uint8_t)val;
    for (size_t i = 0; i < len; i++) {
        p[i] = b;
    }
    return dst;
}

void *dxb_memcpy(void *dst, const void *src, size_t len) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < len; i++) {
        d[i] = s[i];
    }
    return dst;
}

int dxb_memcmp(const void *a, const void *b, size_t len) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < len; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

size_t dxb_strlen(const char *s) {
    size_t n = 0;
    if (s == NULL) {
        return 0;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int dxb_strcmp(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int dxb_strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
    }
    return 0;
}

void dxb_sb_init(dxb_strbuf_t *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    sb->truncated = 0;
    if (cap > 0) {
        buf[0] = '\0';
    }
}

void dxb_sb_putc(dxb_strbuf_t *sb, char c) {
    if (sb->cap == 0) {
        sb->truncated = 1;
        return;
    }
    if (sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    } else {
        sb->truncated = 1;
    }
}

void dxb_sb_putn(dxb_strbuf_t *sb, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        dxb_sb_putc(sb, s[i]);
    }
}

void dxb_sb_puts(dxb_strbuf_t *sb, const char *s) {
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        dxb_sb_putc(sb, *s++);
    }
}

static uint64_t u64_divmod10(uint64_t n, uint32_t *rem_out) {
    uint64_t q = 0u;
    uint32_t r = 0u;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | (uint32_t)((n >> i) & 1u);
        if (r >= 10u) {
            r -= 10u;
            q |= (1ULL << i);
        }
    }
    if (rem_out != NULL) {
        *rem_out = r;
    }
    return q;
}

void dxb_sb_put_u64(dxb_strbuf_t *sb, uint64_t v) {
    char tmp[24];
    int pos = 0;
    if (v == 0) {
        dxb_sb_putc(sb, '0');
        return;
    }
    while (v > 0 && pos < (int)sizeof(tmp)) {
        uint32_t rem = 0u;
        v = u64_divmod10(v, &rem);
        tmp[pos++] = (char)('0' + rem);
    }
    while (pos > 0) {
        dxb_sb_putc(sb, tmp[--pos]);
    }
}

void dxb_sb_put_i32(dxb_strbuf_t *sb, int32_t v) {
    if (v < 0) {
        dxb_sb_putc(sb, '-');
        uint64_t mag = (uint64_t)(-(int64_t)v);
        dxb_sb_put_u64(sb, mag);
    } else {
        dxb_sb_put_u64(sb, (uint64_t)v);
    }
}

void dxb_sb_put_hex(dxb_strbuf_t *sb, uint32_t v, int width) {
    static const char hex[] = "0123456789ABCDEF";
    char tmp[8];
    if (width < 1) {
        width = 1;
    }
    if (width > 8) {
        width = 8;
    }
    for (int i = width - 1; i >= 0; i--) {
        tmp[i] = hex[v & 0xFu];
        v >>= 4;
    }
    dxb_sb_putn(sb, tmp, (size_t)width);
}

void dxb_sb_put_json_escaped(dxb_strbuf_t *sb, const char *s) {
    if (s == NULL) {
        return;
    }
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            dxb_sb_putc(sb, '\\');
            dxb_sb_putc(sb, (char)c);
        } else if (c == '\n') {
            dxb_sb_puts(sb, "\\n");
        } else if (c == '\r') {
            dxb_sb_puts(sb, "\\r");
        } else if (c == '\t') {
            dxb_sb_puts(sb, "\\t");
        } else if (c >= 0x20u && c <= 0x7Eu) {
            dxb_sb_putc(sb, (char)c);
        } else {
            dxb_sb_puts(sb, "\\u00");
            dxb_sb_put_hex(sb, (uint32_t)c, 2);
        }
    }
}
