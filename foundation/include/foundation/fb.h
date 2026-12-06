#ifndef FOUNDATION_FB_H
#define FOUNDATION_FB_H
#include <foundation/fnd.h>
#include <foundation/sgc.h>

/* /dev/fb0, spec_Foundation_API.md §9.1. Pixel bytes are in VDP order. */
#define FND_FB_GET_INFO 0x1100u
#define FND_FB_SET_FORMAT 0x1101u
#define FND_FB_CLUT_READ 0x1102u
#define FND_FB_CLUT_WRITE 0x1103u
#define FND_FB_WAIT_VSYNC 0x1104u
#define FND_FB_BLIT 0x1105u
#define FND_FB_INDEX8 0u
#define FND_FB_RGB555 1u
#define FND_FB_RGB888 2u
#define FND_FB_INDEX8_640 3u /* INDEX8, 640x480 (VDP BITMAP_COLOR_MODE 3) */

/* FB_BLIT: rectangle operations on an 8-bit format (INDEX8 or INDEX8_640). */
#define FND_FB_BLIT_FILL 0u /* fill the destination with `color` */
#define FND_FB_BLIT_COPY 1u /* copy a rectangle of the same bitmap (overlap is safe) */
#define FND_FB_BLIT_DATA 2u /* the w*h pixels follow the descriptor, rows packed */
/* POOL: copy w*h pixels from an INDEX8 surface in the SGC window pool (<foundation/sgc.h>): `color` is the
 * VRAM offset of the source's first pixel, `sx` its row stride (at least w). rop and KEY work as for COPY. */
#define FND_FB_BLIT_POOL 3u
#define FND_FB_BLIT_KEY 1u      /* flags: skip source pixels equal to `key` */
#define FND_FB_BLIT_NO_DMA 2u   /* flags: force the CPU path (for testing) */
#define FND_FB_ROP_COPY 0u
#define FND_FB_ROP_AND 1u
#define FND_FB_ROP_OR 2u
#define FND_FB_ROP_XOR 3u
typedef struct {
    uint32_t kind, flags, rop, color, key;
    int32_t dx, dy, w, h, sx, sy; /* sx, sy only for COPY */
} fnd_fb_blit;

typedef struct {
    uint32_t width, height, stride, size, format, clut_entries;
} fnd_fb_info;

/* Header helpers use the existing fnd WAL's fnd_call; no new WAL ABI. */
static inline fnd_status fnd_fb_get_info(fnd_handle h, fnd_fb_info *info) {
    fnd_fb_info got;
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_FB_GET_INFO, 0, 0, 0, &got, sizeof got, &rep);
    if (st == FND_OK) {
        if (rep.len != sizeof got) return FND_E_IO;
        *info = got;
    }
    return st;
}

static inline fnd_status fnd_fb_set_format(fnd_handle h, uint32_t format) {
    uint32_t args[4] = {format, 0, 0, 0};
    return fnd_call(h, FND_FB_SET_FORMAT, args, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_fb_seek(fnd_handle h, uint32_t offset) {
    uint32_t args[4] = {FND_SEEK_SET, 0, offset, 0};
    return fnd_call(h, FND_ST_SEEK, args, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_fb_clut_read(fnd_handle h, uint32_t first, uint32_t count, void *rgb) {
    if (first > 256u || count > 256u - first) return FND_E_BAD_ARG;
    uint32_t args[4] = {first, count, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_FB_CLUT_READ, args, 0, 0, rgb, count * 3u, &rep);
    return st == FND_OK && rep.len != count * 3u ? FND_E_IO : st;
}

static inline fnd_status fnd_fb_clut_write(fnd_handle h, uint32_t first, uint32_t count, const void *rgb) {
    if (first > 256u || count > 256u - first) return FND_E_BAD_ARG;
    uint32_t args[4] = {first, count, 0, 0};
    return fnd_call(h, FND_FB_CLUT_WRITE, args, rgb, count * 3u, 0, 0, 0);
}

/* FB_BLIT. pixels is the w*h bytes for FND_FB_BLIT_DATA, else 0. The descriptor
 * and pixels share one message (at most 4096 bytes). *dma (optional) is 1 when the
 * DMAC did the work and 0 when the CPU did. */
/* noinline: the 4 KiB message buffer must not be duplicated into every caller's frame. */
__attribute__((noinline)) static fnd_status fnd_fb_blit_op(fnd_handle h, const fnd_fb_blit *b, const void *pixels, uint32_t *dma) {
    uint8_t msg[4096];
    uint32_t n = 0, extra = pixels ? (uint32_t)(b->w * b->h) : 0;
    if (b->w < 0 || b->h < 0 || extra > sizeof msg - sizeof *b) return FND_E_LIMIT;
    const uint8_t *d = (const uint8_t *)b;
    for (; n < sizeof *b; ++n) msg[n] = d[n];
    for (uint32_t i = 0; i < extra; ++i) msg[n + i] = ((const uint8_t *)pixels)[i];
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_FB_BLIT, 0, msg, n + extra, 0, 0, &rep);
    if (st == FND_OK && dma) *dma = rep.a0;
    return st;
}

/* FB_WAIT_VSYNC (spec_CGE.md 12.2): returns when the frame counter differs from `last`.
 * timeout is in ticks (FND_FOREVER allowed; 0 never waits and gives FND_E_WOULD_BLOCK). */
static inline fnd_status fnd_fb_wait_vsync(fnd_handle h, uint32_t last, uint32_t timeout, uint32_t *now) {
    uint32_t args[4] = {last, timeout, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_FB_WAIT_VSYNC, args, 0, 0, 0, 0, &rep);
    if (st == FND_OK && now) *now = rep.a0;
    return st;
}
#endif
