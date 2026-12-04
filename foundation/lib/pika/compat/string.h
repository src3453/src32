#ifndef FOUNDATION_PIKA_STRING_H
#define FOUNDATION_PIKA_STRING_H
/* Keep the toolchain freestanding declarations, then add the string
 * routines PikaPython uses (implemented in pika_libc.c). */
#include_next <string.h>
int strcmp(const char *left, const char *right);
int strncmp(const char *left, const char *right, size_t count);
char *strcpy(char *out, const char *in);
char *strncpy(char *out, const char *in, size_t count);
char *strcat(char *out, const char *in);
char *strchr(const char *text, int ch);
char *strrchr(const char *text, int ch);
char *strstr(const char *text, const char *needle);
void *memchr(const void *data, int ch, size_t count);
char *strdup(const char *text);
#endif
