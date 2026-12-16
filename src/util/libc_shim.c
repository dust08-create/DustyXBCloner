#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "mem.h"

/*
 * Freestanding libc shims for the Xbox target binary (satisfies third_party/oxos_net
 * without linking any host C library).
 */

void *memcpy(void *dst, const void *src, size_t n) {
    return dxb_memcpy(dst, src, n);
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0u) {
        return dst;
    }
    if (d < s) {
        for (size_t i = 0; i < n; i++) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0u; i--) {
            d[i - 1u] = s[i - 1u];
        }
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    return dxb_memset(dst, c, n);
}

int memcmp(const void *a, const void *b, size_t n) {
    return dxb_memcmp(a, b, n);
}

size_t strlen(const char *s) {
    return dxb_strlen(s);
}

size_t strnlen(const char *s, size_t maxlen) {
    size_t n = 0u;
    if (s == NULL) {
        return 0u;
    }
    while (n < maxlen && s[n] != '\0') {
        n++;
    }
    return n;
}

int strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb || ca == '\0') {
            return (int)ca - (int)cb;
        }
    }
    return 0;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
    dxb_strbuf_t sb;
    dxb_sb_init(&sb, buf, cap);
    va_list ap;
    va_start(ap, fmt);

    for (const char *p = fmt; p != NULL && *p != '\0'; p++) {
        if (*p != '%') {
            dxb_sb_putc(&sb, *p);
            continue;
        }
        p++;
        if (*p == '\0') {
            break;
        }
        /* Skip optional width/precision flags for simple formatting */
        int width = 0;
        while (*p == '0' || *p == '-') {
            p++;
        }
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }
        if (*p == 'u') {
            uint32_t v = va_arg(ap, uint32_t);
            dxb_sb_put_u64(&sb, (uint64_t)v);
        } else if (*p == 'd' || *p == 'i') {
            int32_t v = va_arg(ap, int32_t);
            dxb_sb_put_i32(&sb, v);
        } else if (*p == 'x' || *p == 'X') {
            uint32_t v = va_arg(ap, uint32_t);
            dxb_sb_put_hex(&sb, v, width > 0 ? width : 1);
        } else if (*p == 's') {
            const char *s = va_arg(ap, const char *);
            dxb_sb_puts(&sb, s != NULL ? s : "(null)");
        } else if (*p == '%') {
            dxb_sb_putc(&sb, '%');
        }
    }

    va_end(ap);
    return (int)sb.len;
}
