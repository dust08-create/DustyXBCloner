#ifndef DUSTYXBCLONER_OXOS_NET_C_LIBRARY_H
#define DUSTYXBCLONER_OXOS_NET_C_LIBRARY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void  *memset(void *dst, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t maxlen);
int    strncasecmp(const char *a, const char *b, size_t n);
int    snprintf(char *buf, size_t cap, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_OXOS_NET_C_LIBRARY_H */
