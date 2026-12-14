#ifndef KERNEL_STRING_H
#define KERNEL_STRING_H

#include <stddef.h>
#include <stdint.h>

#ifdef __KERNEL__
int strlen(const char *str);
char *strcpy(char *dest, const char *src);
int strncmp(const char *a, const char *b, unsigned int n);
int strcmp(const char *a, const char *b);
char *strncpy(char *dest, const char *src, unsigned int n);
char *strncat(char *dest, const char *src, unsigned int n);
char *strchr(const char *s, int c);
void *memcpy(void *dest, const void *src, size_t n);
void *memmove(void *dest, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
#else
static inline int strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (int)(p - s);
}
static inline int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static inline int strncmp(const char *a, const char *b, unsigned int n) {
    unsigned int i = 0;
    while (i < n && a[i] && a[i] == b[i]) i++;
    if (i == n) return 0;
    return (unsigned char)a[i] - (unsigned char)b[i];
}
static inline char *strcpy(char *d, const char *s) {
    char *r = d;
    while ((*d++ = *s++)) ;
    return r;
}
static inline char *strncpy(char *d, const char *s, unsigned int n) {
    unsigned int i = 0;
    while (i < n && s[i]) { d[i] = s[i]; i++; }
    while (i < n) d[i++] = '\0';
    return d;
}
static inline char *strchr(const char *s, int c) {
    while (*s) { if (*s == (char)c) return (char *)s; s++; }
    return (c == 0) ? (char *)s : (char *)0;
}
static inline char *strncat(char *d, const char *s, unsigned int n) {
    char *r = d;
    while (*d) d++;
    while (n-- && *s) *d++ = *s++;
    *d = '\0';
    return r;
}
static inline void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *dst = (uint8_t *)d;
    const uint8_t *src = (const uint8_t *)s;
    for (size_t i = 0; i < n; i++) dst[i] = src[i];
    return d;
}
static inline void *memmove(void *d, const void *s, size_t n) {
    uint8_t *dst = (uint8_t *)d;
    const uint8_t *src = (const uint8_t *)s;
    if (dst < src) { for (size_t i = 0; i < n; i++) dst[i] = src[i]; }
    else { for (size_t i = n; i > 0; i--) dst[i-1] = src[i-1]; }
    return d;
}
static inline void *memset(void *d, int c, size_t n) {
    uint8_t *dst = (uint8_t *)d;
    for (size_t i = 0; i < n; i++) dst[i] = (uint8_t)c;
    return d;
}
#endif

#endif
