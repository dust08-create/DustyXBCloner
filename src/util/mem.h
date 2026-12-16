#ifndef DUSTYXBCLONER_UTIL_MEM_H
#define DUSTYXBCLONER_UTIL_MEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *dxb_memset(void *dst, int val, size_t len);
void *dxb_memcpy(void *dst, const void *src, size_t len);
int   dxb_memcmp(const void *a, const void *b, size_t len);
size_t dxb_strlen(const char *s);
int   dxb_strcmp(const char *a, const char *b);
int   dxb_strncmp(const char *a, const char *b, size_t n);

/* Minimal safe string builder (no heap, always NUL-terminates) */
typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    truncated;
} dxb_strbuf_t;

void dxb_sb_init(dxb_strbuf_t *sb, char *buf, size_t cap);
void dxb_sb_puts(dxb_strbuf_t *sb, const char *s);
void dxb_sb_putn(dxb_strbuf_t *sb, const char *s, size_t n);
void dxb_sb_putc(dxb_strbuf_t *sb, char c);
void dxb_sb_put_u64(dxb_strbuf_t *sb, uint64_t v);
void dxb_sb_put_i32(dxb_strbuf_t *sb, int32_t v);
void dxb_sb_put_hex(dxb_strbuf_t *sb, uint32_t v, int width);
void dxb_sb_put_json_escaped(dxb_strbuf_t *sb, const char *s);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_UTIL_MEM_H */
