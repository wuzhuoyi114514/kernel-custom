#include <stdint.h>
#include <stddef.h>
#include "string.h"

int strlen(const char *str) {
    int len = 0;
    while (str[len] != '\0') len++;
    return len;
}

char* strcpy(char *dest, const char *src) {
    char *d = dest;
    while ((*d++ = *src++));
    return dest;
}

int strncmp(const char *a, const char *b, unsigned int n) {
    while (n && *a && (*a == *b)) {
        a++;
        b++;
        n--;
    }
    if (n == 0) return 0;
    return *(unsigned char*)a - *(unsigned char*)b;
}

int strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return *(unsigned char*)a - *(unsigned char*)b;
}

char *strncpy(char *dest, const char *src, unsigned int n) {
    char *d = dest;
    while (n && *src) {
        *d++ = *src++;
        n--;
    }
    while (n) {
        *d++ = '\0';
        n--;
    }
    return dest;
}

char *strncat(char *dest, const char *src, unsigned int n) {
    char *d = dest + strlen(dest);
    while (n && *src) {
        *d++ = *src++;
        n--;
    }
    *d = '\0';
    return dest;
}

char *strchr(const char *s, int c) {
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    return NULL;
}
