/* Exclusive stream for the VPU command FIFO (doc/spec_CGE.md 12.4,
 * doc/spec_Foundation_API.md 9.9). The driver admits only commands whose
 * payload contains no system address. The VPU v2 commands that name VRAM
 * (DRAW_V2, SET_TEXTURE) take offsets into the client heap, a VRAM range the
 * driver owns: it checks every range against the heap and rewrites the offsets
 * to VRAM offsets. User data passes through mm_copy_* and no MMIO or VRAM is
 * mapped into the client. Calls run with IRQs disabled and never wait: a full
 * FIFO is reported as WOULD_BLOCK. */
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
#define CAPS 0x20u
#define LIMITS 0x24u
#define FIFO_DATA 0x2Cu
#define CONTROL_SOFT_RESET 4u
#define VPU_ID 0x56505531u
/* DONE and the error flags are W1C; BUSY and FIFO_FULL derive from state. */
#define STATUS_MASK FND_VPU_STATUS_STICKY
#define MAX_COMMAND_WORDS (3u + 1024u * 1024u / 2u)
#define VRAM 0x10000000u
#define NO_ID 0xFFFFFFFFu

/* The client heap (spec_Foundation_API.md 9.9): vertices, indices and textures
 * of VPU v2 commands. The small heap is free in every VDP mode and below every
 * VPU and SGC plane (spec_CGE.md 10.1); with VRAM to spare the heap is all of
 * it above the last plane of the map. */
#define HEAP_SMALL_BASE 0x180000u
#define HEAP_SMALL_END 0x200000u
#define HEAP_LARGE_BASE 0xA00000u
#define HEAP_LARGE_MIN (HEAP_LARGE_BASE + 0x100000u)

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
/* The stride of the last SET_ATTR_LAYOUT the driver queued (0 = none since the
 * last soft reset). It bounds the vertex range of DRAW_V2. */
static uint32_t layout_stride;
/* VPU_SET_RECT: the drawn part of the color and depth planes (rect_w 0 = all
 * of them). Each SET_TARGET the driver queues covers this rectangle. */
static uint32_t rect_x, rect_y, rect_w, rect_h;

static uint32_t heap_base(void) {
    return bmc_vram_bytes() >= HEAP_LARGE_MIN ? HEAP_LARGE_BASE : HEAP_SMALL_BASE;
}

static uint32_t heap_size(void) {
    uint32_t vram = bmc_vram_bytes();
    return vram >= HEAP_LARGE_MIN ? vram - HEAP_LARGE_BASE : HEAP_SMALL_END - HEAP_SMALL_BASE;
}

/* offset..offset+bytes lies in the heap (64-bit arithmetic: no wrap). */
static int in_heap(uint32_t offset, uint64_t bytes) {
    return (uint64_t)offset + bytes <= heap_size();
}

static uint32_t target_end(const struct target *t) {
    return t->z + t->height * t->stride;
}

static uint32_t color_buffer(uint32_t index) {
    return index ? back_color[resolution] : targets[resolution].color;
}

static void queue_target(uint32_t color) {
    const struct target *t = &targets[resolution];
    uint32_t offset = 0, width = t->width, height = t->height;
    if (rect_w) {
        offset = rect_y * t->stride + rect_x * 4u;
        width = rect_w;
        height = rect_h;
    }
    uint32_t words[7] = {
        FND_VPU_OP_SET_TARGET | 6u, color + offset, t->z + offset, width, height, t->stride, t->stride,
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
    rect_w = 0;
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
    rect_w = 0;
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
    layout_stride = 0;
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
    layout_stride = 0;
    doubled = front = 0;
    rect_w = 0;
    opened = 0;
}

/* Opcodes whose payload contains no system address (spec_CGE.md 12.4), and
 * the VPU v2 commands. The length is exact where the command has a fixed shape. */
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
    case 0x21: fixed = 2; break;  /* SET_SHADER */
    case 0x24: fixed = 3; break;  /* SET_SAMPLER */
    case 0x25: fixed = 5; break;  /* DRAW_V2 (heap offsets) */
    case 0x26: fixed = 6; break;  /* SET_TEXTURE (heap offset) */
    case 0x27: fixed = 4; break;  /* SET_BLEND */
    case 0x17:                   /* TEXTURE_UPLOAD: id, width, height, texels */
        if (payload < 3u) return 0;
        *length = payload + 1u;
        return 1;
    case 0x1A: /* MODEL_UPLOAD: id, triangle count, then 28 words per triangle */
        if (payload < 2u) return 0;
        *length = payload + 1u;
        return 1;
    case 0x20: /* SHADER_UPLOAD: id, stage, count, 4 words per instruction */
    case 0x22: /* SET_CONST: stage, first, count, 4 words per constant */
        if (payload < 3u) return 0;
        *length = payload + 1u;
        return 1;
    case 0x23: /* SET_ATTR_LAYOUT: stride, n, 3 words per attribute */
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

/* Bytes of a SET_TEXTURE image chain (spec_VPU.md 11.6), or 0 if the shape is
 * not one the VPU accepts. */
static uint32_t texture_bytes(uint32_t format, uint32_t width, uint32_t height, uint32_t levels) {
    static const uint8_t texel[4] = {2u, 4u, 8u, 16u};
    if (format & ~0x10Fu || (format & 0xFu) > 3u) return 0;
    if (width - 1u >= 1024u || height - 1u >= 1024u) return 0;
    uint32_t largest = width > height ? width : height, max_levels = 1;
    while (largest >>= 1) ++max_levels;
    if (levels - 1u >= max_levels) return 0;
    uint32_t faces = 1;
    if (format & 0x100u) {
        if (width != height) return 0;
        faces = 6;
    }
    uint32_t bytes = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        uint32_t w = width >> l, h = height >> l;
        if (!w) w = 1;
        if (!h) h = 1;
        bytes += (w * h * texel[format & 0xFu] + 3u) & ~3u;
    }
    return bytes * faces; /* at most 6 x 1024 x 1024 x 16 x 4/3: below 2^31 */
}

/* SET_ATTR_LAYOUT as the VPU checks it (spec_VPU.md 11.5), so the stride the
 * driver keeps is the stride the VPU uses. Returns the stride, or 0. */
static uint32_t layout_check(const uint32_t *p, uint32_t payload) {
    uint32_t stride = p[0], n = p[1];
    if (stride < 4u || stride > 256u || (stride & 3u) || n > 16u || payload != 2u + n * 3u) return 0;
    uint32_t slots = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t slot = p[2 + i * 3], format = p[3 + i * 3], offset = p[4 + i * 3];
        uint32_t kind = format & 0xFu, components = format >> 4 & 0xFu, size;
        if (kind == 0) size = 4;
        else if (kind == 1) size = 1;
        else if (kind <= 3) size = 2;
        else return 0;
        if ((format & ~0xFFu) || slot >= 16u || (slots >> slot & 1u) || components - 1u >= 4u ||
            offset % size || offset > stride || components * size > stride - offset)
            return 0;
        slots |= 1u << slot;
    }
    return stride;
}

/* Checks a VPU v2 command that names VRAM and rewrites its heap offsets to VRAM
 * offsets in place. Other commands pass unchanged. */
static int relocate(uint32_t *w, uint32_t *stride) {
    uint32_t op = w[0] >> 24, payload = w[0] & 0x00FFFFFFu;
    uint32_t base = heap_base();
    if (op == 0x23u) {
        *stride = layout_check(w + 1, payload);
        return *stride != 0;
    }
    if (op == 0x26u) { /* SET_TEXTURE: id, base, format, width, height, levels */
        uint32_t bytes = texture_bytes(w[3], w[4], w[5], w[6]);
        if (w[1] == NO_ID || (w[2] & 3u) || !bytes || !in_heap(w[2], bytes)) return 0;
        w[2] += base;
        return 1;
    }
    if (op == 0x25u) { /* DRAW_V2: vertex base, count, index base, count, topology */
        uint32_t vbase = w[1], vcount = w[2], ibase = w[3], icount = w[4], topology = w[5];
        if (!*stride || (vbase & 3u) || vcount - 1u >= 65536u || !in_heap(vbase, (uint64_t)vcount * *stride))
            return 0;
        w[1] += base;
        if (ibase != NO_ID) {
            uint32_t size = topology & 0x100u ? 4u : 2u;
            if (ibase % size || icount > (1u << 20) || !in_heap(ibase, (uint64_t)icount * size)) return 0;
            w[3] += base;
        }
        return 1;
    }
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
        layout_stride = 0;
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
            uint32_t stride = layout_stride;
            if (!relocate(words + i, &stride)) {
                status = FND_E_BAD_ARG;
                break;
            }
            if (length > room) { /* stop on a command boundary so a retry resumes cleanly */
                if (!written) status = FND_E_WOULD_BLOCK;
                break;
            }
            for (uint32_t n = 0; n < length; ++n) REG(FIFO_DATA) = words[i + n];
            layout_stride = stride;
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
            if ((op != 0x17u && op != 0x1Au && op != 0x20u && op != 0x22u) || !command_length(words[0], &left) ||
                left > MAX_COMMAND_WORDS)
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
    case FND_VPU_SET_RECT: {
        const struct target *t = &targets[resolution];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (pending) return FND_E_BUSY;
        uint32_t whole = !m->a2 && !m->a3;
        if (!whole && (!m->a2 || !m->a3 || m->a0 >= t->width || m->a1 >= t->height ||
                       m->a2 > t->width - m->a0 || m->a3 > t->height - m->a1))
            return FND_E_BAD_ARG;
        if (REG(FIFO_CAPACITY) - REG(FIFO_LEVEL) < 7u) return FND_E_WOULD_BLOCK;
        rect_x = whole ? 0u : m->a0;
        rect_y = whole ? 0u : m->a1;
        rect_w = whole ? 0u : m->a2;
        rect_h = whole ? 0u : m->a3;
        queue_target(color_buffer(doubled ? front ^ 1u : 0u));
        return FND_OK;
    }
    case FND_VPU_GET_INFO:
        r->a0 = heap_size();
        r->a1 = REG(CAPS);
        r->a2 = REG(LIMITS);
        return FND_OK;
    case FND_VPU_HEAP_WRITE: {
        /* Immediate CPU writes: not ordered with the FIFO (wait for idle first
         * if a queued command still reads the range). */
        uint32_t words[FND_IPC_MAX_DATA / 4u];
        if (!(rights & FND_OPEN_WRITE)) return FND_E_ACCESS;
        if (!m->len || ((m->len | m->a0) & 3u) || !in_heap(m->a0, m->len)) return FND_E_BAD_ARG;
        mm_copy_from_user(words, proc, m->buf, m->len);
        fb_vram_write(VRAM + heap_base() + m->a0, (const uint8_t *)words, m->len);
        r->a0 = m->len;
        return FND_OK;
    }
    default:
        return FND_E_UNSUPPORTED;
    }
}
