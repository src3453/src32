/* Exclusive stream for the SGC 2D command FIFO. User data always passes through
 * mm_copy_*; no MMIO is mapped into the client. Calls run with IRQs disabled and
 * never wait: the FIFO drains once per VDP frame, so a full FIFO is reported. */
#include "internal.h"
#include <foundation/sgc.h>
#include <cpt32/bmc.h>

#define REG(off) (*(volatile uint32_t *)(uintptr_t)(0x80010000u + (off)))
#define ID 0x00u
#define CONTROL 0x04u
#define STATUS 0x08u
#define SAT_BASE 0x10u
#define SPRITE_COUNT 0x14u
#define OUTPUT_GP 0x18u
#define FIFO_DATA 0x20u
#define FIFO_STATUS 0x24u
#define FIFO_CONTROL 0x28u
#define CONTROL_ENABLE 1u
#define CONTROL_RESET 2u
#define SGC_ID 0x53474331u
#define RESOLUTION 0x1Cu
#define STATUS_MASK 0x1Eu /* sticky bits; BUSY is derived */
#define SURFACE_BASE 0x2Cu
#define DISPLAY_BASE 0x30u
#define SURFACE_FORMAT 0x34u
#define SURFACE_WIDTH 0x38u
#define SURFACE_HEIGHT 0x3Cu
#define SURFACE_STRIDE 0x40u
#define CLIP_MIN 0x44u
#define CLIP_MAX 0x48u
/* Offscreen targets (SGC_SET_TARGET) live in the window pool: past the bitmaps,
 * before the VPU targets (doc/spec_CGE.md 10.1). */
#define TARGET_POOL 0x240000u
#define TARGET_POOL_END 0x400000u
/* Planes (doc/spec_CGE.md 10.1): the reset-time surface, and a second one for
 * double buffering. High's second plane needs more than 8 MiB of VRAM. */
#define FRONT_PLANE 0x658000u
static const uint32_t back_plane[2] = {0x6A3000u, 0x8B0000u};
static const uint32_t plane_bytes[2] = {320u * 240u * 4u, 640u * 480u * 4u};
/* Sprite pool (doc/spec_CGE.md 10.1, 12.3): the SAT, then the patterns. Pattern offsets
 * from user space are relative to PATTERN_BASE. */
#define VRAM_ABS 0x10000000u
#define POOL_BASE 0x22000u
#define POOL_END 0x100000u
#define SAT_MAX 256u
#define PATTERN_BASE (POOL_BASE + SAT_MAX * 16u)
#define PATTERN_BYTES (POOL_END - PATTERN_BASE)

static uint32_t opened, rights, sprites;
static uint32_t saved_control, saved_sat, saved_count, saved_gp;
/* Double buffering: front is the plane on screen (0 = FRONT_PLANE). */
static uint32_t doubled, front;

/* RESET restores gp 1 and clears the command plane, then the stream state is
 * the one fb-less clients expect: enabled, no sprites, empty FIFO. */
static void reset_enabled(void) {
    REG(CONTROL) = CONTROL_RESET;
    REG(CONTROL) = CONTROL_ENABLE;
    sprites = 0;
    doubled = front = 0; /* RESET restores both base registers */
}

static uint32_t plane(uint32_t index) {
    return index ? back_plane[REG(RESOLUTION) & 1u] : FRONT_PLANE;
}

/* Draws into plane draw, shows plane show, and clears both: the device clears
 * both surfaces on a RESOLUTION change, so leave the mode and come back. */
static void select_cleared(uint32_t draw, uint32_t show) {
    uint32_t mode = REG(RESOLUTION) & 1u;
    uint32_t draw_base = plane(draw), show_base = plane(show);
    REG(SURFACE_BASE) = draw_base;
    REG(DISPLAY_BASE) = show_base;
    REG(RESOLUTION) = mode ^ 1u;
    REG(RESOLUTION) = mode;
}

static void single_buffer(void) {
    if (!doubled) return;
    doubled = front = 0;
    select_cleared(0, 0);
}

static int32_t set_double_buffer(uint32_t enable) {
    uint32_t mode = REG(RESOLUTION) & 1u;
    if (REG(STATUS) & FND_SGC_STATUS_BUSY) return FND_E_BUSY;
    if (!enable) {
        single_buffer();
        return FND_OK;
    }
    if (bmc_vram_bytes() < back_plane[mode] + plane_bytes[mode]) return FND_E_NO_MEDIA;
    /* A device without DISPLAY_BASE reads back 0. */
    if (REG(DISPLAY_BASE) == 0u) return FND_E_UNSUPPORTED;
    doubled = 1;
    front = 0;
    select_cleared(1, 0);
    return FND_OK;
}

static int32_t flip(void) {
    if (!doubled) return FND_E_BAD_ARG;
    if (REG(STATUS) & FND_SGC_STATUS_BUSY) return FND_E_WOULD_BLOCK;
    front ^= 1u;
    REG(DISPLAY_BASE) = plane(front);
    REG(SURFACE_BASE) = plane(front ^ 1u);
    return FND_OK;
}

/* The device clears both surfaces when the format changes; the offscreen
 * target is dropped with it. */
static int32_t set_format(uint32_t index8) {
    if (REG(STATUS) & FND_SGC_STATUS_BUSY) return FND_E_BUSY;
    single_buffer();
    REG(SURFACE_BASE) = FRONT_PLANE;
    REG(SURFACE_WIDTH) = REG(SURFACE_HEIGHT) = REG(SURFACE_STRIDE) = 0;
    REG(CLIP_MIN) = 0;
    REG(CLIP_MAX) = 0xFFFFFFFFu;
    REG(SURFACE_FORMAT) = index8;
    return FND_OK;
}

/* Draws into an INDEX8 offscreen surface at VRAM offset a0 (4-byte aligned, in
 * the window pool) of a1 = width | height << 16 and stride a2 (0 = width).
 * a0 = 0xFFFFFFFF goes back to the default plane. */
static int32_t set_target(const fnd_msg *m) {
    if (REG(STATUS) & FND_SGC_STATUS_BUSY) return FND_E_BUSY;
    if (m->a0 == 0xFFFFFFFFu) {
        REG(SURFACE_BASE) = doubled ? plane(front ^ 1u) : FRONT_PLANE;
        REG(SURFACE_WIDTH) = REG(SURFACE_HEIGHT) = REG(SURFACE_STRIDE) = 0;
        REG(CLIP_MIN) = 0;
        REG(CLIP_MAX) = 0xFFFFFFFFu;
        return FND_OK;
    }
    if (!(REG(SURFACE_FORMAT) & 1u)) return FND_E_BAD_ARG;
    uint32_t w = m->a1 & 0xFFFFu, h = m->a1 >> 16, stride = m->a2 ? m->a2 : w;
    if (!w || !h || stride < w || (m->a0 & 3u)) return FND_E_BAD_ARG;
    if (m->a0 < TARGET_POOL || m->a0 > TARGET_POOL_END) return FND_E_BAD_ARG;
    if (bmc_vram_bytes() < TARGET_POOL_END) return FND_E_NO_MEDIA;
    if (stride * h > TARGET_POOL_END - m->a0) return FND_E_BAD_ARG;
    REG(SURFACE_BASE) = m->a0;
    REG(SURFACE_WIDTH) = w;
    REG(SURFACE_HEIGHT) = h;
    REG(SURFACE_STRIDE) = stride;
    return FND_OK;
}

int32_t sgc_open(uint32_t flags) {
    if (!flags || (flags & ~(FND_OPEN_READ | FND_OPEN_WRITE))) return FND_E_BAD_ARG;
    if (opened) return FND_E_BUSY;
    if (REG(ID) != SGC_ID) return FND_E_NO_MEDIA;
    opened = 1;
    rights = flags;
    if (flags & FND_OPEN_WRITE) {
        saved_control = REG(CONTROL);
        saved_sat = REG(SAT_BASE);
        saved_count = REG(SPRITE_COUNT);
        saved_gp = REG(OUTPUT_GP);
        reset_enabled();
    }
    return FND_OK;
}

void sgc_close(void) {
    if (rights & FND_OPEN_WRITE) {
        /* RESET drops the FIFO and every drawn pixel; then put back the registers. */
        REG(CONTROL) = CONTROL_RESET;
        REG(SAT_BASE) = saved_sat;
        REG(SPRITE_COUNT) = saved_count;
        REG(OUTPUT_GP) = saved_gp;
        REG(CONTROL) = saved_control & CONTROL_ENABLE;
    }
    opened = 0;
    sprites = 0;
    doubled = front = 0;
}

int32_t sgc_call(struct fnd_proc *proc, const fnd_msg *m, fnd_msg *r, uint32_t cap) {
    switch (m->op) {
    case FND_SGC_GET_STATUS: {
        if (m->a0 && !(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 & ~STATUS_MASK) return FND_E_BAD_ARG;
        if (cap < sizeof(fnd_sgc_status)) return FND_E_LIMIT;
        uint32_t fifo = REG(FIFO_STATUS);
        fnd_sgc_status st = {REG(ID), REG(CONTROL), REG(STATUS), fifo >> 16, fifo & 0xFFFFu, REG(OUTPUT_GP)};
        if (m->a0) REG(STATUS) = m->a0; /* write-1-to-clear, after the snapshot */
        mm_copy_to_user(proc, r->buf, &st, sizeof st);
        r->len = sizeof st;
        return FND_OK;
    }
    case FND_SGC_SET_OUTPUT:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 7u) return FND_E_BAD_ARG;
        REG(OUTPUT_GP) = m->a0;
        return FND_OK;
    case FND_SGC_RESET:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        reset_enabled();
        return FND_OK;
    case FND_SGC_FIFO_CLEAR:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        REG(FIFO_CONTROL) = 1u;
        return FND_OK;
    case FND_SGC_SPRITE_INIT: {
        uint8_t zero[256];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 < 1u || m->a0 > SAT_MAX) return FND_E_BAD_ARG;
        if (bmc_vram_bytes() < POOL_END) return FND_E_NO_MEDIA;
        for (uint32_t i = 0; i < sizeof zero; i += 4u) *(uint32_t *)(void *)(zero + i) = 0;
        for (uint32_t off = 0; off < m->a0 * 16u; off += sizeof zero) {
            uint32_t n = m->a0 * 16u - off;
            fb_vram_write(VRAM_ABS + POOL_BASE + off, zero, n < sizeof zero ? n : sizeof zero);
        }
        sprites = m->a0;
        REG(SAT_BASE) = POOL_BASE;
        REG(SPRITE_COUNT) = sprites;
        r->a0 = PATTERN_BYTES;
        return FND_OK;
    }
    case FND_SGC_SAT_WRITE: {
        uint8_t data[FND_IPC_MAX_DATA];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (!sprites) return FND_E_BAD_ARG;
        if (!m->len || (m->len & 15u)) return FND_E_BAD_ARG;
        uint32_t count = m->len / 16u;
        if (m->a0 >= sprites || count > sprites - m->a0) return FND_E_BAD_ARG;
        mm_copy_from_user(data, proc, m->buf, m->len);
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t *e = data + i * 16u;
            uint32_t off = ((uint32_t)e[6] << 24) | ((uint32_t)e[7] << 16) | ((uint32_t)e[8] << 8) | e[9];
            if (e[0xE] & 1u) { /* enabled: the whole pattern must lie inside the pool */
                uint32_t bytes = ((uint32_t)e[4] * e[5] + 1u) / 2u;
                if (!e[4] || e[4] > 64u || !e[5] || e[5] > 64u || off > PATTERN_BYTES || bytes > PATTERN_BYTES - off)
                    return FND_E_BAD_ARG;
            }
            off += PATTERN_BASE;
            e[6] = (uint8_t)(off >> 24);
            e[7] = (uint8_t)(off >> 16);
            e[8] = (uint8_t)(off >> 8);
            e[9] = (uint8_t)off;
            e[0xF] = 0;
        }
        fb_vram_write(VRAM_ABS + POOL_BASE + m->a0 * 16u, data, m->len);
        return FND_OK;
    }
    case FND_SGC_PATTERN_WRITE: {
        uint8_t data[FND_IPC_MAX_DATA];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (!sprites) return FND_E_BAD_ARG;
        if (!m->len) return FND_E_BAD_ARG;
        if (m->a0 > PATTERN_BYTES || m->len > PATTERN_BYTES - m->a0) return FND_E_BAD_ARG;
        mm_copy_from_user(data, proc, m->buf, m->len);
        fb_vram_write(VRAM_ABS + PATTERN_BASE + m->a0, data, m->len);
        return FND_OK;
    }
    case FND_SGC_SET_RESOLUTION:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        single_buffer(); /* the second plane's address depends on the mode */
        REG(RESOLUTION) = m->a0;
        return FND_OK;
    case FND_SGC_SET_DOUBLE_BUFFER:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        return set_double_buffer(m->a0);
    case FND_SGC_SET_FORMAT:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        return set_format(m->a0);
    case FND_SGC_SET_TARGET:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        return set_target(m);
    case FND_SGC_SET_CLIP:
        /* a0 = x | y << 16 (top left), a1 = right | bottom << 16 (exclusive). */
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (REG(STATUS) & FND_SGC_STATUS_BUSY) return FND_E_BUSY;
        REG(CLIP_MIN) = m->a0;
        REG(CLIP_MAX) = m->a1;
        return FND_OK;
    case FND_SGC_POOL_WRITE: {
        uint8_t data[FND_IPC_MAX_DATA];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (!m->len || m->len > sizeof data) return FND_E_BAD_ARG;
        if (m->a0 < FND_SGC_TARGET_POOL || m->a0 > FND_SGC_TARGET_POOL_END ||
            m->len > FND_SGC_TARGET_POOL_END - m->a0)
            return FND_E_BAD_ARG;
        if (bmc_vram_bytes() < FND_SGC_TARGET_POOL_END) return FND_E_NO_MEDIA;
        mm_copy_from_user(data, proc, m->buf, m->len);
        fb_vram_write(VRAM_ABS + m->a0, data, m->len);
        return FND_OK;
    }
    case FND_SGC_FLIP:
        /* Parked and retried by the IPC layer while the FIFO is not drained. */
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        return flip();
    case FND_ST_STAT: {
        if (cap < sizeof(fnd_stat_t)) return FND_E_LIMIT;
        fnd_stat_t st = {FND_TYPE_DEVICE, 0x36u, 0, 0, 0, 0};
        if (!(rights & FND_OPEN_WRITE)) st.flags |= FND_STAT_READ_ONLY;
        mm_copy_to_user(proc, r->buf, &st, sizeof st);
        r->len = sizeof st;
        return FND_OK;
    }
    case FND_ST_SYNC:
        return FND_OK; /* commands run on the next VDP frame; there is no fence */
    case FND_ST_WRITE: {
        uint32_t words[FND_IPC_MAX_DATA / 4u];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->len & 3u) return FND_E_BAD_ARG;
        uint32_t n = m->len / 4u;
        if (!n) {
            r->a0 = 0;
            return FND_OK;
        }
        uint32_t room = REG(FIFO_STATUS) & 0xFFFFu;
        if (!room) return FND_E_WOULD_BLOCK;
        if (n > room) n = room; /* whole words only, so no partial lane latch is left */
        mm_copy_from_user(words, proc, m->buf, n * 4u);
        for (uint32_t i = 0; i < n; ++i) REG(FIFO_DATA) = words[i];
        r->a0 = n * 4u;
        return FND_OK;
    }
    default:
        return FND_E_UNSUPPORTED;
    }
}
