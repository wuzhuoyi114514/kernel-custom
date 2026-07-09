#ifndef KERNEL_STRING_H
#define KERNEL_STRING_H

#include <stddef.h>

int strlen(const char *str);
char *strcpy(char *dest, const char *src);
int strncmp(const char *a, const char *b, unsigned int n);
int strcmp(const char *a, const char *b);
char *strncpy(char *dest, const char *src, unsigned int n);
char *strncat(char *dest, const char *src, unsigned int n);
char *strchr(const char *s, int c);
void *memcpy(void *dest, const void *src, size_t n);

#endif
