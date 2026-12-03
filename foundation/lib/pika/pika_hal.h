#ifndef FOUNDATION_LIB_PIKA_HAL_H
#define FOUNDATION_LIB_PIKA_HAL_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The Foundation implementation of PikaPlatform.c's port hooks. The forked
 * pika_platform.c forwards here; pika_libc.c supplies the libc names. */
void *pika_fnd_malloc(size_t size);
void *pika_fnd_realloc(void *pointer, size_t size);
void pika_fnd_free(void *pointer);
void pika_fnd_clear(void);
void pika_fnd_reboot(void);
void pika_fnd_sleep_ms(uint32_t ms);
void pika_fnd_sleep_us(uint32_t us);
int64_t pika_fnd_get_tick(void);
int pika_fnd_fflush(void *stream);
int pika_fnd_putchar(char ch);
void pika_fnd_vprintf(char *format, va_list args);
char *pika_fnd_strdup(const char *text);
int pika_fnd_vsnprintf(char *buffer, size_t size, const char *format, va_list args);
char pika_fnd_getchar(void);
int pika_fnd_getchar_nonblocking(char *ch);
int pika_fnd_repl_recv(uint8_t *buffer, size_t size, uint32_t timeout);
FILE *pika_fnd_fopen(const char *path, const char *mode);
int pika_fnd_fclose(FILE *stream);
size_t pika_fnd_fwrite(const void *pointer, size_t size, size_t count, FILE *stream);
size_t pika_fnd_fread(void *pointer, size_t size, size_t count, FILE *stream);
int pika_fnd_fseek(FILE *stream, long offset, int whence);
long pika_fnd_ftell(FILE *stream);
#endif
