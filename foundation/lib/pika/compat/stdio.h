#ifndef FOUNDATION_PIKA_STDIO_H
#define FOUNDATION_PIKA_STDIO_H
#include <stddef.h>
#include <stdarg.h>

/* PikaPython only needs FILE as an opaque handle; pika_hal.c implements the
 * two FILE users that remain: the shell's printf and PikaStdData_FILEIO. */
typedef struct pika_file FILE;
extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

int printf(const char *format, ...);
int sprintf(char *out, const char *format, ...);
int snprintf(char *out, size_t size, const char *format, ...);
int vsnprintf(char *out, size_t size, const char *format, va_list args);
int putchar(int ch);
int fflush(FILE *stream);

FILE *fopen(const char *path, const char *mode);
int fclose(FILE *stream);
size_t fread(void *ptr, size_t size, size_t count, FILE *stream);
size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream);
int fseek(FILE *stream, long offset, int whence);
long ftell(FILE *stream);

#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#endif
