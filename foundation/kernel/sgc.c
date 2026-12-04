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

/* RESET restores gp 1 and clears the command plane, then the stream state is
 * the one fb-less clients expect: enabled, no sprites, empty FIFO. */
static void reset_enabled(void) {
    REG(CONTROL) = CONTROL_RESET;
    REG(CONTROL) = CONTROL_ENABLE;
    sprites = 0;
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
        REG(RESOLUTION) = m->a0;
        return FND_OK;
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
