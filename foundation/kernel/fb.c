/* Kernel bitmap/CLUT driver. User buffers always pass through mm_copy_*;
 * no VRAM or MMIO is mapped into the client. Calls run with IRQs disabled. */
#include "internal.h"
#include <foundation/fb.h>
#include <cpt32/bmc.h>

#define REG8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define VRAM 0x10000000u
#define CLUT (VRAM + 0x12C00u)
#define ENABLE 0x80000000u
#define DISPLAY 0x80000001u
#define FORMAT 0x80000004u
#define OVERLAY 0x8000F00Bu

static uint32_t opened, access_flags, position, format;
static uint8_t saved_enable, saved_display, saved_format, saved_overlay;
static uint8_t saved_clut[768];
/* INDEX8 overlaps the console's PCG character and attribute planes. */
static uint8_t saved_text[0x3000];
static const uint32_t bases[4] = {0, 0x100000u, 0x200000u, 0x130000u};

static uint32_t fmt_width(uint32_t f) { return f == FND_FB_INDEX8_640 ? 640u : 320u; }
static uint32_t fmt_height(uint32_t f) { return f == FND_FB_INDEX8_640 ? 480u : 240u; }
static uint32_t fmt_bpp(uint32_t f) { return f == FND_FB_INDEX8_640 ? 1u : f + 1u; }
static uint32_t fmt_size(uint32_t f) { return fmt_width(f) * fmt_height(f) * fmt_bpp(f); }
static uint32_t size_bytes(void) { return fmt_size(format); }

static void read_vram(uint8_t *data, uint32_t address, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) data[i] = REG8(address + i);
}

/* A CPU write to external VRAM waits for the SDRAM write and for the VDP to
 * accept its display copy (doc/vram-sdram.md), so each access is expensive:
 * use word accesses where address and data are aligned. Memory order is kept,
 * which is all the byte-lane protocol needs. */
void fb_vram_write(uint32_t address, const uint8_t *data, uint32_t n) {
    uint32_t i = 0;
    if (!((address | (uintptr_t)data) & 3u))
        for (; i + 4u <= n; i += 4u)
            *(volatile uint32_t *)(uintptr_t)(address + i) = *(const uint32_t *)(const void *)(data + i);
    for (; i < n; ++i) REG8(address + i) = data[i];
}

/* Frame counter, not time (§10.1). */
static volatile uint32_t vsync_frames;

uint32_t fb_vsync_count(void) { return vsync_frames; }

/* IRQ0 stays disabled (a service may bind it, doc/spec_IRQC.md) unless a /dev/fb0 or /dev/input
 * stream is open: only then the kernel counts frames. */
static uint32_t vsync_users;

void fb_vsync_acquire(void) {
    if (!vsync_users++ && !ipc_irq_owned(FND_IRQ_VSYNC))
        FND_REG16(FND_IRQC_ENABLE) |= (uint16_t)(1u << FND_IRQ_VSYNC);
}

void fb_vsync_release(void) {
    if (vsync_users && !--vsync_users && !ipc_irq_owned(FND_IRQ_VSYNC))
        FND_REG16(FND_IRQC_ENABLE) &= (uint16_t)~(1u << FND_IRQ_VSYNC);
}

void fb_vsync_refresh(void) {
    if (vsync_users)
        FND_REG16(FND_IRQC_ENABLE) |= (uint16_t)(1u << FND_IRQ_VSYNC);
}

void fb_vsync_irq(void) {
    ++vsync_frames;
    ipc_pec_poll(); /* wakes FB_WAIT_VSYNC callers within the frame */
}

int32_t fb_open(uint32_t flags) {
    if (!flags || (flags & ~(FND_OPEN_READ | FND_OPEN_WRITE))) return FND_E_BAD_ARG;
    if (opened) return FND_E_BUSY;
    /* BMC's zero means unknown: fail closed instead of touching absent VRAM. */
    if (bmc_vram_bytes() < 0x12F00u) return FND_E_NO_MEDIA;
    read_vram(saved_clut, CLUT, sizeof saved_clut);
    read_vram(saved_text, VRAM, sizeof saved_text);
    saved_enable = REG8(ENABLE);
    saved_display = REG8(DISPLAY);
    saved_format = REG8(FORMAT);
    saved_overlay = REG8(OVERLAY);
    opened = 1;
    fb_vsync_acquire();
    access_flags = flags;
    position = format = 0;
    /* Read-only opens inspect INDEX8/CLUT without changing display state. */
    if (flags & FND_OPEN_WRITE) {
        REG8(FORMAT) = 0;
        REG8(OVERLAY) = 0;
        REG8(DISPLAY) = 0;
        /* Common DISPLAY_ENABLE is active-high; PCG_DISABLE at F000 is
         * active-low, but is not the register used here. */
        REG8(ENABLE) = 1;
    }
    return FND_OK;
}

void fb_close(void) {
    if (access_flags & FND_OPEN_WRITE) {
        fb_vram_write(VRAM, saved_text, sizeof saved_text);
        fb_vram_write(CLUT, saved_clut, sizeof saved_clut);
        REG8(FORMAT) = saved_format;
        REG8(OVERLAY) = saved_overlay;
        REG8(DISPLAY) = saved_display;
        REG8(ENABLE) = saved_enable;
    }
    opened = 0;
    fb_vsync_release();
}


/* ---- FB_BLIT (spec_Foundation_gui.md §4) ---- */

#define DMA(offset) FND_REG32(0x80050000u + (offset))
#define BLIT_CH 1u /* the kernel's channel (ch0 is disk I/O) */

static uint8_t blit_fill_byte;

static uint8_t rop8(uint32_t rop, uint8_t s, uint8_t d) {
    return rop == FND_FB_ROP_AND ? (uint8_t)(s & d) : rop == FND_FB_ROP_OR ? (uint8_t)(s | d)
         : rop == FND_FB_ROP_XOR ? (uint8_t)(s ^ d) : s;
}

/* Runs one BitBlt on the kernel's DMAC channel and polls for it. Returns 1 when done, 0 when the
 * DMAC is absent, lacks BitBlt or is busy (nothing was written, the CPU may do it), -1 on a DMAC error
 * (the destination may be partly written, which a retry with ROP or a key would not repair). */
static int blit_dma(const fnd_fb_blit *b, uint32_t src, int32_t sstride, int fixed, uint32_t dst,
                    int32_t dstride) {
    uint32_t ch = 0x100u + BLIT_CH * 0x20u, ex = 0x200u + BLIT_CH * 0x20u;
    if (DMA(0) != 0x444D4101u || !(DMA(0x18) & 1u) || !(DMA(4) & 1u) || (DMA(ch + 0x10) & 1u)) return 0;
    DMA(8) = DMA(8) | (1u << BLIT_CH);
    DMA(0xC) = DMA(0xC) & ~(1u << BLIT_CH); /* polling, no IRQ */
    DMA(0x10) = 1u << BLIT_CH;
    DMA(ch + 0x10) = 6u; /* clear DONE/ERROR */
    DMA(ch + 0x18) = 0u;
    DMA(ch + 0x0) = src;
    DMA(ch + 0x4) = dst;
    DMA(ch + 0x8) = (uint32_t)b->w;
    DMA(ex + 0x0) = (uint32_t)b->h;
    DMA(ex + 0x4) = (uint32_t)sstride;
    DMA(ex + 0x8) = (uint32_t)dstride;
    DMA(ex + 0xC) = b->key;
    DMA(ch + 0xC) = 0x100u | 0x40u | (fixed ? 4u : 0u) | ((b->flags & FND_FB_BLIT_KEY) ? 0x80u : 0u) |
                    (b->rop << 10);
    uint32_t status;
    do { status = DMA(ch + 0x10); } while (status & 1u);
    DMA(ch + 0x10) = 6u;
    return (status & 2u) && !(status & 4u) ? 1 : -1;
}

/* One byte per pixel, rows packed in `pix` for DATA, VRAM for COPY. */
static void blit_cpu(const fnd_fb_blit *b, const uint8_t *pix, uint32_t dst, uint32_t dstride,
                     uint32_t src, uint32_t sstride) {
    int32_t rows = b->h, cols = b->w;
    /* Copy within one bitmap goes bottom-up/right-to-left when the destination is after the source. */
    int back = b->kind == FND_FB_BLIT_COPY && (b->dy > b->sy || (b->dy == b->sy && b->dx > b->sx));
    for (int32_t r = 0; r < rows; ++r) {
        int32_t y = back ? rows - 1 - r : r;
        for (int32_t c = 0; c < cols; ++c) {
            int32_t x = back ? cols - 1 - c : c;
            uint8_t s = b->kind == FND_FB_BLIT_FILL ? (uint8_t)b->color
                      : b->kind == FND_FB_BLIT_DATA ? pix[y * cols + x]
                      : REG8(src + (uint32_t)y * sstride + (uint32_t)x);
            if ((b->flags & FND_FB_BLIT_KEY) && s == (uint8_t)b->key) continue;
            uint32_t a = dst + (uint32_t)y * dstride + (uint32_t)x;
            REG8(a) = b->rop == FND_FB_ROP_COPY ? s : rop8(b->rop, s, REG8(a));
        }
    }
}

static int32_t fb_blit(struct fnd_proc *proc, const fnd_msg *m, fnd_msg *r, uint8_t *data) {
    if (!(access_flags & FND_OPEN_WRITE)) return FND_E_ACCESS;
    if (m->len < sizeof(fnd_fb_blit) || m->len > FND_IPC_MAX_DATA) return FND_E_BAD_ARG;
    if (format != FND_FB_INDEX8 && format != FND_FB_INDEX8_640) return FND_E_UNSUPPORTED;
    mm_copy_from_user(data, proc, m->buf, m->len);
    fnd_fb_blit b;
    for (uint32_t i = 0; i < sizeof b; ++i) ((uint8_t *)&b)[i] = data[i];
    const uint32_t W = fmt_width(format), H = fmt_height(format);
    if (b.kind > FND_FB_BLIT_POOL || b.rop > FND_FB_ROP_XOR || (b.flags & ~3u)) return FND_E_BAD_ARG;
    if (b.w <= 0 || b.h <= 0 || b.dx < 0 || b.dy < 0 || (uint32_t)b.dx + (uint32_t)b.w > W ||
        (uint32_t)b.dy + (uint32_t)b.h > H)
        return FND_E_BAD_ARG;
    if (b.kind == FND_FB_BLIT_COPY &&
        (b.sx < 0 || b.sy < 0 || (uint32_t)b.sx + (uint32_t)b.w > W || (uint32_t)b.sy + (uint32_t)b.h > H))
        return FND_E_BAD_ARG;
    uint32_t pool_src = 0, pool_stride = 0;
    if (b.kind == FND_FB_BLIT_POOL) {
        /* color = VRAM offset of the source's first pixel, sx = its row stride; the rows lie in the window pool. */
        pool_src = b.color;
        pool_stride = (uint32_t)b.sx;
        if (b.sx < b.w || pool_src < FND_SGC_TARGET_POOL || pool_src > FND_SGC_TARGET_POOL_END ||
            (uint32_t)(b.h - 1) * pool_stride + (uint32_t)b.w > FND_SGC_TARGET_POOL_END - pool_src)
            return FND_E_BAD_ARG;
        if (bmc_vram_bytes() < FND_SGC_TARGET_POOL_END) return FND_E_NO_MEDIA;
    }
    uint32_t pixels = b.kind == FND_FB_BLIT_DATA ? (uint32_t)b.w * (uint32_t)b.h : 0;
    if (m->len != sizeof b + pixels) return FND_E_BAD_ARG;
    const uint8_t *pix = data + sizeof b;
    uint32_t base = VRAM + bases[format];
    uint32_t dst = base + (uint32_t)b.dy * W + (uint32_t)b.dx;
    uint32_t src = base + (uint32_t)b.sy * W + (uint32_t)b.sx;
    uint32_t sstride = W;
    if (b.kind == FND_FB_BLIT_POOL) {
        src = VRAM + pool_src;
        sstride = pool_stride;
    }
    if (!(b.flags & FND_FB_BLIT_NO_DMA)) {
        int ok = 0;
        if (b.kind == FND_FB_BLIT_FILL) {
            blit_fill_byte = (uint8_t)b.color;
            ok = blit_dma(&b, (uint32_t)(uintptr_t)&blit_fill_byte, 0, 1, dst, (int32_t)W);
        } else if (b.kind == FND_FB_BLIT_DATA) {
            ok = blit_dma(&b, (uint32_t)(uintptr_t)pix, b.w, 0, dst, (int32_t)W);
        } else if (b.kind == FND_FB_BLIT_POOL) {
            ok = blit_dma(&b, src, (int32_t)sstride, 0, dst, (int32_t)W);
        } else {
            int32_t lo_x = b.sx > b.dx ? b.sx : b.dx, hi_x = (b.sx < b.dx ? b.sx : b.dx) + b.w;
            if (b.dy == b.sy && lo_x < hi_x) {
                ok = 0; /* a row overlapping itself needs memmove order: CPU */
            } else if (b.dy > b.sy) { /* destination below: copy bottom-up */
                uint32_t off = (uint32_t)(b.h - 1) * W;
                ok = blit_dma(&b, src + off, -(int32_t)W, 0, dst + off, -(int32_t)W);
            } else {
                ok = blit_dma(&b, src, (int32_t)W, 0, dst, (int32_t)W);
            }
        }
        if (ok > 0) {
            r->a0 = 1;
            return FND_OK;
        }
        if (ok < 0) return FND_E_IO;
    }
    blit_cpu(&b, pix, dst, W, src, sstride);
    r->a0 = 0;
    return FND_OK;
}

/* r.buf is validated writable memory, cap is its capacity. The dispatcher
 * sets reply status and copies the reply struct after this returns. */
int32_t fb_call(struct fnd_proc *proc, const fnd_msg *m, fnd_msg *r, uint32_t cap) {
    uint8_t data[FND_IPC_MAX_DATA] __attribute__((aligned(4)));
    uint32_t n, address;
    switch (m->op) {
    case FND_FB_GET_INFO: {
        fnd_fb_info info = {fmt_width(format), fmt_height(format), fmt_width(format) * fmt_bpp(format),
                            size_bytes(), format, 256};
        if (cap < sizeof info) return FND_E_LIMIT;
        mm_copy_to_user(proc, r->buf, &info, sizeof info);
        r->len = sizeof info;
        return FND_OK;
    }
    case FND_FB_WAIT_VSYNC:
        /* The dispatcher parks a WOULD_BLOCK result with a nonzero timeout and retries it each frame. */
        if (m->a0 == vsync_frames) return FND_E_WOULD_BLOCK;
        r->a0 = vsync_frames;
        return FND_OK;
    case FND_FB_BLIT:
        return fb_blit(proc, m, r, data);
    case FND_FB_SET_FORMAT:
        if (!(access_flags & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > FND_FB_INDEX8_640) return FND_E_BAD_ARG;
#ifdef FND_PLATFORM_TANG
        /* The Tang bitmap VDP is INDEX8 only: a nonzero BITMAP_FORMAT sets an error and stays 0. */
        if (m->a0 != FND_FB_INDEX8) return FND_E_NO_MEDIA;
#endif
        if (bmc_vram_bytes() < bases[m->a0] + fmt_size(m->a0)) return FND_E_NO_MEDIA;
        format = m->a0;
        position = 0;
        REG8(FORMAT) = (uint8_t)format;
        return FND_OK;
    case FND_ST_SEEK: {
        int64_t offset = (int64_t)(int32_t)m->a1 * 4294967296LL + m->a2;
        if (m->a0 > FND_SEEK_END) return FND_E_BAD_ARG;
        int64_t base = m->a0 == FND_SEEK_CUR ? position : m->a0 == FND_SEEK_END ? size_bytes() : 0;
        /* Check before addition to avoid signed overflow. */
        if (offset < -base || offset > (int64_t)size_bytes() - base) return FND_E_BAD_ARG;
        position = (uint32_t)(base + offset);
        r->a1 = position;
        return FND_OK;
    }
    case FND_ST_STAT: {
        fnd_stat_t stat = {0};
        if (cap < sizeof stat) return FND_E_LIMIT;
        stat.type = FND_TYPE_DEVICE;
        stat.mode = 0x0036u;
        stat.flags = FND_STAT_SEEKABLE;
        if (!(access_flags & FND_OPEN_WRITE)) stat.flags |= FND_STAT_READ_ONLY;
        stat.size_lo = size_bytes();
        mm_copy_to_user(proc, r->buf, &stat, sizeof stat);
        r->len = sizeof stat;
        return FND_OK;
    }
    case FND_ST_SYNC:
        return FND_OK; /* writes are immediate, not a VSync fence */
    case FND_ST_TRUNCATE:
        return access_flags & FND_OPEN_WRITE ? FND_E_UNSUPPORTED : FND_E_ACCESS;
    case FND_ST_READ:
    case FND_ST_WRITE:
        if (!(access_flags & (m->op == FND_ST_READ ? FND_OPEN_READ : FND_OPEN_WRITE))) return FND_E_ACCESS;
        address = VRAM + bases[format] + position;
        if (m->op == FND_ST_WRITE) {
            if (m->len > size_bytes() - position) return FND_E_NO_SPACE;
            mm_copy_from_user(data, proc, m->buf, m->len);
            fb_vram_write(address, data, m->len);
            position += m->len;
            r->a0 = m->len;
        } else {
            n = m->a0 < cap ? m->a0 : cap;
            if (n > FND_IPC_MAX_DATA) n = FND_IPC_MAX_DATA;
            if (n > size_bytes() - position) n = size_bytes() - position;
            read_vram(data, address, n);
            mm_copy_to_user(proc, r->buf, data, n);
            position += n;
            r->len = n;
        }
        return FND_OK;
    case FND_FB_CLUT_READ:
    case FND_FB_CLUT_WRITE:
        if (!(access_flags & (m->op == FND_FB_CLUT_READ ? FND_OPEN_READ : FND_OPEN_WRITE))) return FND_E_ACCESS;
        if (m->a0 > 256u || m->a1 > 256u - m->a0) return FND_E_BAD_ARG;
        n = m->a1 * 3u;
        address = CLUT + m->a0 * 3u;
        if (m->op == FND_FB_CLUT_WRITE) {
            if (m->len != n) return FND_E_BAD_ARG;
            mm_copy_from_user(data, proc, m->buf, n);
            fb_vram_write(address, data, n);
            r->a0 = n;
        } else {
            if (cap < n) return FND_E_LIMIT;
            read_vram(data, address, n);
            mm_copy_to_user(proc, r->buf, data, n);
            r->len = n;
        }
        return FND_OK;
    default:
        return FND_E_UNSUPPORTED;
    }
}
