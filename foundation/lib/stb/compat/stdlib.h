#ifndef FOUNDATION_STB_STDLIB_H
#define FOUNDATION_STB_STDLIB_H
#include <stddef.h>

/* The freestanding subset the stb sources use (libc.c). */
void *malloc(size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
int abs(int value);
long strtol(const char *text, char **end, int base);
void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));
/* The backend lowers dynamic alloca (stb_vorbis uses it without a work buffer). */
#define alloca __builtin_alloca
#endif
