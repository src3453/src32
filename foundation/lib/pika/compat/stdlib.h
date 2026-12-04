#ifndef FOUNDATION_PIKA_STDLIB_H
#define FOUNDATION_PIKA_STDLIB_H
#include <stddef.h>

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
void abort(void);
void exit(int code);
long strtol(const char *text, char **end, int base);
long long strtoll(const char *text, char **end, int base);
double strtod(const char *text, char **end);
int atoi(const char *text);
void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));

#endif
