/* A small SHA-1 with the API of libsha1 (Gladman's), the one xorg-server's os/xsha1.c
 * expects. Byte-wise loads and stores, so it does not depend on the host byte order. */
#ifndef LIBSHA1_H
#define LIBSHA1_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[5];
    uint64_t bytes;
    unsigned char buf[64];
} sha1_ctx;

void sha1_begin(sha1_ctx *ctx);
void sha1_hash(const void *data, unsigned long len, sha1_ctx *ctx);
void sha1_end(unsigned char hval[20], sha1_ctx *ctx);
#endif
