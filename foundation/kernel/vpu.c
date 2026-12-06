/* Exclusive stream for the VPU command FIFO (doc/spec_CGE.md 12.4,
 * doc/spec_Foundation_API.md 9.9). The driver admits only commands whose
 * payload contains no system address; user data passes through mm_copy_* and
 * no MMIO is mapped into the client. Calls run with IRQs disabled and never
 * wait: a full FIFO is reported as WOULD_BLOCK. */
#include "internal.h"
#include <foundation/vpu.h>
#include <cpt32/bmc.h>

#define REG(off) (*(volatile uint32_t *)(uintptr_t)(0x80030000u + (off)))
#define ID 0x00u
#define STATUS 0x04u
#define CONTROL 0x08u
#define FIFO_LEVEL 0x0Cu
#define FIFO_CAPACITY 0x10u
#define OUTPUT_GP 0x14u
#define RESOLUTION 0x18u
#define DISPLAY_BASE 0x1Cu
#define FIFO_DATA 0x2Cu
#define CONTROL_SOFT_RESET 4u
#define VPU_ID 0x56505531u
/* DONE and the error flags are W1C; BUSY and FIFO_FULL derive from state. */
#define STATUS_MASK FND_VPU_STATUS_STICKY
#define MAX_COMMAND_WORDS (3u + 1024u * 1024u / 2u)

/* VRAM targets (doc/spec_CGE.md 10.1): the VPU's reset defaults, above every
 * bitmap, font and sprite region. Low and High share their bases. */
struct target {
    uint32_t color, z, width, height, stride;
};

static const struct target targets[2] = {
    {0x400000u, 0x52C000u, 320u, 240u, 320u * 4u},
    {0x400000u, 0x52C000u, 640u, 480u, 640u * 4u},
};

/* Second color buffer for double buffering. Low fits inside the High color
 * reservation; High needs VRAM above the 8 MiB minimum. */
static const uint32_t back_color[2] = {0x44B000u, 0x784000u};

static uint32_t opened, rights, saved_output;
/* Double buffering: front is the buffer on screen (0 = targets[].color). */
static uint32_t doubled, front, resolution;
/* Words still owed to a command started by VPU_WRITE_PART. While nonzero, no
 * other command word may reach the FIFO. */
static uint32_t pending;

static uint32_t target_end(const struct target *t) {
    return t->z + t->height * t->stride;
}

static uint32_t color_buffer(uint32_t index) {
    return index ? back_color[resolution] : targets[resolution].color;
}

static void queue_target(uint32_t color) {
    const struct target *t = &targets[resolution];
    uint32_t words[7] = {
        FND_VPU_OP_SET_TARGET | 6u, color, t->z, t->width, t->height, t->stride, t->stride,
    };
    for (uint32_t i = 0; i < 7u; ++i) REG(FIFO_DATA) = words[i];
}

/* The driver owns the target registers: the client cannot send SET_TARGET.
 * Draws and shows the first color buffer, which ends double buffering. */
static int32_t configure_targets(uint32_t mode) {
    const struct target *t = &targets[mode & 1u];
    uint32_t end = target_end(t);
    if (bmc_vram_bytes() < end) return FND_E_NO_MEDIA;
    if (REG(FIFO_CAPACITY) - REG(FIFO_LEVEL) < 7u) return FND_E_WOULD_BLOCK;
    resolution = mode & 1u;
    doubled = front = 0;
    REG(RESOLUTION) = resolution;
    REG(DISPLAY_BASE) = t->color;
    queue_target(t->color);
    return FND_OK;
}

static int32_t set_double_buffer(uint32_t enable) {
    const struct target *t = &targets[resolution];
    if (pending) return FND_E_BUSY;
    if (REG(STATUS) & FND_VPU_STATUS_BUSY) return FND_E_BUSY;
    if (!enable) return configure_targets(resolution);
    if (bmc_vram_bytes() < back_color[resolution] + t->height * t->stride) return FND_E_NO_MEDIA;
    /* A device without DISPLAY_BASE reads back 0. */
    if (REG(DISPLAY_BASE) == 0u) return FND_E_UNSUPPORTED;
    if (REG(FIFO_CAPACITY) - REG(FIFO_LEVEL) < 11u) return FND_E_BUSY;
    doubled = 1;
    front = 0;
    REG(DISPLAY_BASE) = color_buffer(0);
    queue_target(color_buffer(1));
    /* The hidden buffer may hold another process's frame: clear it. */
    REG(FIFO_DATA) = FND_VPU_OP_CLEAR | 3u;
    REG(FIFO_DATA) = 3u;           /* color and depth */
    REG(FIFO_DATA) = 0u;           /* transparent */
    REG(FIFO_DATA) = 0x3F800000u;  /* 1.0 */
    return FND_OK;
}

static int32_t flip(void) {
    if (!doubled) return FND_E_BAD_ARG;
    if (pending) return FND_E_BUSY;
    if (REG(STATUS) & FND_VPU_STATUS_BUSY) return FND_E_WOULD_BLOCK;
    front ^= 1u;
    REG(DISPLAY_BASE) = color_buffer(front);
    queue_target(color_buffer(front ^ 1u)); /* the FIFO is empty here */
    return FND_OK;
}

int32_t vpu_open(uint32_t flags) {
    if (!flags || (flags & ~(FND_OPEN_READ | FND_OPEN_WRITE))) return FND_E_BAD_ARG;
    if (opened) return FND_E_BUSY;
    if (REG(ID) != VPU_ID) return FND_E_NO_MEDIA;
    /* Check the Low target before touching any register. */
    if ((flags & FND_OPEN_WRITE) && bmc_vram_bytes() < target_end(&targets[0])) return FND_E_NO_MEDIA;
    opened = 1;
    pending = 0;
    doubled = front = 0;
    resolution = 0;
    rights = flags;
    saved_output = REG(OUTPUT_GP);
    if (flags & FND_OPEN_WRITE) {
        REG(CONTROL) = CONTROL_SOFT_RESET;
        int32_t status = configure_targets(0);
        if (status != FND_OK) {
            opened = 0;
            return status;
        }
    }
    return FND_OK;
}

void vpu_close(void) {
    if (rights & FND_OPEN_WRITE) {
        REG(CONTROL) = CONTROL_SOFT_RESET;
        REG(OUTPUT_GP) = saved_output;
    }
    pending = 0;
    doubled = front = 0;
    opened = 0;
}

/* Opcodes whose payload contains no system address (spec_CGE.md 12.4). The
 * length is exact where the command has a fixed shape. */
static int command_length(uint32_t header, uint32_t *length) {
    uint32_t op = header >> 24, payload = header & 0x00FFFFFFu;
    uint32_t fixed;
    switch (op) {
    case 0x00: fixed = 0; break;  /* END */
    case 0x01: fixed = 2; break;  /* SET_STATE */
    case 0x02: fixed = 17; break; /* SET_MATRIX */
    case 0x04: fixed = 3; break;  /* CLEAR */
    case 0x12: fixed = 11; break; /* DRAW_FLAT_TRIANGLE */
    case 0x14: fixed = 12; break; /* DRAW_TL_TRIANGLE */
    case 0x15: fixed = 17; break; /* SET_LIGHT */
    case 0x16: fixed = 21; break; /* DRAW_TL_LIT_TRIANGLE */
    case 0x18: fixed = 20; break; /* DRAW_TEXTURED_TRIANGLE */
    case 0x19: fixed = 29; break; /* DRAW_TEXTURED_LIT_TRIANGLE */
    case 0x1B: fixed = 2; break;  /* DRAW_MODEL */
    case 0x17:                   /* TEXTURE_UPLOAD: id, width, height, texels */
        if (payload < 3u) return 0;
        *length = payload + 1u;
        return 1;
    case 0x1A: /* MODEL_UPLOAD: id, triangle count, then 28 words per triangle */
        if (payload < 2u) return 0;
        *length = payload + 1u;
        return 1;
    case 0x7F: /* NOP: any payload */
        *length = payload + 1u;
        return 1;
    default:
        return 0;
    }
    if (payload != fixed) return 0;
    *length = fixed + 1u;
    return 1;
}

int32_t vpu_call(struct fnd_proc *proc, const fnd_msg *m, fnd_msg *r, uint32_t cap) {
    (void)cap;
    switch (m->op) {
    case FND_VPU_GET_STATUS: {
        if (m->a0 & ~STATUS_MASK) return FND_E_BAD_ARG;
        if (m->a0 && !(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        uint32_t status = REG(STATUS);
        uint32_t level = REG(FIFO_LEVEL);
        uint32_t capacity = REG(FIFO_CAPACITY);
        if (m->a0) REG(STATUS) = m->a0; /* write-1-to-clear, after the snapshot */
        r->a0 = status;
        r->a1 = level;
        r->a2 = capacity;
        return FND_OK;
    }
    case FND_VPU_SET_OUTPUT:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 7u) return FND_E_BAD_ARG;
        REG(OUTPUT_GP) = m->a0;
        return FND_OK;
    case FND_VPU_RESET: {
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        REG(CONTROL) = CONTROL_SOFT_RESET;
        pending = 0;
        return configure_targets(0);
    }
    case FND_VPU_WAIT_IDLE:
        /* The dispatcher parks a WOULD_BLOCK result with a nonzero timeout and retries it each tick. */
        if (REG(STATUS) & FND_VPU_STATUS_BUSY) return FND_E_WOULD_BLOCK;
        return FND_OK;
    case FND_VPU_SET_RESOLUTION: {
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        if (pending) return FND_E_BUSY;
        if (bmc_vram_bytes() < target_end(&targets[m->a0])) return FND_E_NO_MEDIA;
        /* Changing RESOLUTION clears the color and depth planes (spec_VPU §8). */
        return configure_targets(m->a0);
    }
    case FND_VPU_SET_DOUBLE_BUFFER:
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        return set_double_buffer(m->a0);
    case FND_VPU_FLIP:
        /* Parked and retried like WAIT_IDLE while the VPU is busy. */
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
        return FND_OK; /* commands run in FIFO order; there is no completion fence */
    case FND_ST_WRITE: {
        uint32_t words[FND_IPC_MAX_DATA / 4u];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (m->len & 3u) return FND_E_BAD_ARG;
        if (pending) return FND_E_BUSY;
        uint32_t total = m->len / 4u;
        if (!total) {
            r->a0 = 0;
            return FND_OK;
        }
        mm_copy_from_user(words, proc, m->buf, m->len);
        uint32_t room = REG(FIFO_CAPACITY) - REG(FIFO_LEVEL);
        uint32_t i = 0, written = 0;
        int32_t status = FND_OK;
        while (i < total) {
            uint32_t length, header = words[i];
            if (!command_length(header, &length)) {
                status = FND_E_BAD_ARG;
                break;
            }
            if (length > MAX_COMMAND_WORDS) {
                status = FND_E_BAD_ARG;
                break;
            }
            if (length > total - i) { /* truncated command */
                status = FND_E_BAD_ARG;
                break;
            }
            if (length > room) { /* stop on a command boundary so a retry resumes cleanly */
                if (!written) status = FND_E_WOULD_BLOCK;
                break;
            }
            for (uint32_t n = 0; n < length; ++n) REG(FIFO_DATA) = words[i + n];
            i += length;
            written += length;
            room -= length;
        }
        r->a0 = written * 4u;
        return status;
    }
    case FND_VPU_WRITE_PART: {
        /* One address-free upload command across several calls (§9.9). */
        uint32_t words[FND_IPC_MAX_DATA / 4u];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (!m->len || (m->len & 3u)) return FND_E_BAD_ARG;
        uint32_t total = m->len / 4u;
        mm_copy_from_user(words, proc, m->buf, m->len);
        uint32_t left = pending;
        if (!left) {
            uint32_t op = words[0] >> 24;
            if ((op != 0x17u && op != 0x1Au) || !command_length(words[0], &left) || left > MAX_COMMAND_WORDS)
                return FND_E_BAD_ARG;
        }
        if (total > left) return FND_E_BAD_ARG;
        uint32_t room = REG(FIFO_CAPACITY) - REG(FIFO_LEVEL);
        if (!room) return FND_E_WOULD_BLOCK;
        uint32_t n = total < room ? total : room;
        for (uint32_t i = 0; i < n; ++i) REG(FIFO_DATA) = words[i];
        pending = left - n;
        r->a0 = n * 4u;
        r->a1 = pending;
        return FND_OK;
    }
    default:
        return FND_E_UNSUPPORTED;
    }
}
