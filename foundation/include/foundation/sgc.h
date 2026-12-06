#ifndef FOUNDATION_SGC_H
#define FOUNDATION_SGC_H
#include <foundation/fnd.h>

/* /dev/sgc, spec_Foundation_API.md §9.3. FIFO words are big-endian SGC commands. */
#define FND_SGC_GET_STATUS 0x1200u
#define FND_SGC_SET_OUTPUT 0x1201u
#define FND_SGC_RESET 0x1202u
#define FND_SGC_FIFO_CLEAR 0x1203u
#define FND_SGC_SPRITE_INIT 0x1204u
#define FND_SGC_SAT_WRITE 0x1205u
#define FND_SGC_PATTERN_WRITE 0x1206u
#define FND_SGC_SET_RESOLUTION 0x1207u
#define FND_SGC_SET_DOUBLE_BUFFER 0x1208u
#define FND_SGC_FLIP 0x1209u
#define FND_SGC_SET_FORMAT 0x120Au
#define FND_SGC_SET_TARGET 0x120Bu
#define FND_SGC_SET_CLIP 0x120Cu
#define FND_SGC_POOL_WRITE 0x120Du

#define FND_SGC_STATUS_BUSY 0x01u
#define FND_SGC_STATUS_INVALID_CONFIG 0x02u
#define FND_SGC_STATUS_INVALID_SPRITE 0x04u
#define FND_SGC_STATUS_FIFO_FULL 0x08u
#define FND_SGC_STATUS_FIFO_ERROR 0x10u

#define FND_SGC_FIFO_WORDS 256u
#define FND_SGC_OP_SET_COLOR 0x01000000u
#define FND_SGC_OP_LINE 0x10000000u
#define FND_SGC_OP_RECT 0x11000000u
#define FND_SGC_OP_TRIANGLE 0x12000000u
#define FND_SGC_OP_GLYPH 0x13000000u
#define FND_SGC_OP_SCREEN_FILL 0x14000000u
#define FND_SGC_OP_ELLIPSE 0x15000000u
#define FND_SGC_OP_FILL_ELLIPSE 0x16000000u
#define FND_SGC_OP_BLIT 0x17000000u /* header | levels << 16, then src, h << 16 | w, src stride, x, y (spec_SGC.md) */
#define FND_SGC_OP_NOP 0xFF000000u

typedef struct {
    uint32_t id, control, status, fifo_used, fifo_free, output_gp;
} fnd_sgc_status;

/* Header helpers use the existing fnd WAL's fnd_call; no new WAL ABI. */
static inline fnd_status fnd_sgc_get_status(fnd_handle h, uint32_t clear, fnd_sgc_status *out) {
    uint32_t args[4] = {clear, 0, 0, 0};
    fnd_sgc_status got;
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_SGC_GET_STATUS, args, 0, 0, &got, sizeof got, &rep);
    if (st == FND_OK) {
        if (rep.len != sizeof got) return FND_E_IO;
        *out = got;
    }
    return st;
}

static inline fnd_status fnd_sgc_set_output(fnd_handle h, uint32_t gp) {
    uint32_t args[4] = {gp, 0, 0, 0};
    return fnd_call(h, FND_SGC_SET_OUTPUT, args, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_sgc_reset(fnd_handle h) {
    return fnd_call(h, FND_SGC_RESET, 0, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_sgc_fifo_clear(fnd_handle h) {
    return fnd_call(h, FND_SGC_FIFO_CLEAR, 0, 0, 0, 0, 0, 0);
}

/* Queues as many whole words as the FIFO has room for; *done counts words.
 * Never blocks: FND_E_WOULD_BLOCK with *done == 0 means the FIFO is full. */
static inline fnd_status fnd_sgc_submit(fnd_handle h, const uint32_t *words, uint32_t count, uint32_t *done) {
    uint32_t total = 0;
    fnd_status st = FND_OK;
    while (total < count) {
        uint32_t chunk = count - total < FND_SGC_FIFO_WORDS ? count - total : FND_SGC_FIFO_WORDS;
        fnd_msg rep;
        st = fnd_call(h, FND_ST_WRITE, 0, words + total, chunk * 4u, 0, 0, &rep);
        if (st != FND_OK) break;
        total += rep.a0 / 4u;
        if (rep.a0 < chunk * 4u) break;
    }
    *done = total;
    return st == FND_E_WOULD_BLOCK && total ? FND_OK : st;
}

/* Sprites (spec_CGE.md 12.3). The pool is a 256-entry SAT followed by the pattern area;
 * SAT pattern offsets and SGC_PATTERN_WRITE offsets are relative to the pattern area. */
#define FND_SGC_SAT_ENTRY 16u
static inline fnd_status fnd_sgc_sprite_init(fnd_handle h, uint32_t count, uint32_t *pattern_bytes) {
    uint32_t args[4] = {count, 0, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_SGC_SPRITE_INIT, args, 0, 0, 0, 0, &rep);
    if (st == FND_OK && pattern_bytes) *pattern_bytes = rep.a0;
    return st;
}
/* entries: 16 bytes each. At most FND_IPC_MAX_DATA / 16 entries per call. */
static inline fnd_status fnd_sgc_sat_write(fnd_handle h, uint32_t first, const void *entries, uint32_t count) {
    uint32_t args[4] = {first, count, 0, 0};
    return fnd_call(h, FND_SGC_SAT_WRITE, args, entries, count * FND_SGC_SAT_ENTRY, 0, 0, 0);
}
static inline fnd_status fnd_sgc_pattern_write(fnd_handle h, uint32_t offset, const void *data, uint32_t bytes) {
    uint32_t args[4] = {offset, 0, 0, 0};
    return fnd_call(h, FND_SGC_PATTERN_WRITE, args, data, bytes, 0, 0, 0);
}
static inline fnd_status fnd_sgc_set_resolution(fnd_handle h, uint32_t high) {
    uint32_t args[4] = {high, 0, 0, 0};
    return fnd_call(h, FND_SGC_SET_RESOLUTION, args, 0, 0, 0, 0, 0);
}
/* Double buffering (§9.3). While enabled the FIFO draws into a hidden plane and
 * fnd_sgc_flip shows it. Both calls that change the mode clear both planes.
 * FND_E_BUSY while commands are queued. RESET and SET_RESOLUTION turn it off. */
static inline fnd_status fnd_sgc_set_double_buffer(fnd_handle h, uint32_t enable) {
    uint32_t args[4] = {enable, 0, 0, 0};
    return fnd_call(h, FND_SGC_SET_DOUBLE_BUFFER, args, 0, 0, 0, 0, 0);
}
/* Waits until the FIFO is drained (timeout in ticks; FND_FOREVER allowed, 0 never
 * waits and gives WOULD_BLOCK), then swaps the shown and the drawn plane. With
 * libsgc call cpt_sgc_flush_wait first. The new hidden plane holds an old frame. */
static inline fnd_status fnd_sgc_flip(fnd_handle h, uint32_t timeout) {
    uint32_t args[4] = {0, timeout, 0, 0};
    return fnd_call(h, FND_SGC_FLIP, args, 0, 0, 0, 0, 0);
}
/* INDEX8 surfaces (spec_SGC.md). format 1 makes the surfaces 8-bit CLUT indices
 * (SET_COLOR takes 0..255, index 0 is transparent); 0 is RGBA8888. Both clear the
 * surfaces and drop any target. BUSY while commands are queued. */
static inline fnd_status fnd_sgc_set_format(fnd_handle h, uint32_t index8) {
    uint32_t args[4] = {index8, 0, 0, 0};
    return fnd_call(h, FND_SGC_SET_FORMAT, args, 0, 0, 0, 0, 0);
}
/* Points the FIFO at an INDEX8 surface in the window pool (VRAM offsets
 * 0x240000..0x3FFFFF, 4-byte aligned). Pass offset 0xFFFFFFFF to return to the
 * default plane. stride 0 means width. BUSY while commands are queued. */
#define FND_SGC_TARGET_POOL 0x240000u
#define FND_SGC_TARGET_POOL_END 0x400000u
static inline fnd_status fnd_sgc_set_target(fnd_handle h, uint32_t offset, uint32_t w, uint32_t h_px, uint32_t stride) {
    uint32_t args[4] = {offset, w | (h_px << 16), stride, 0};
    return fnd_call(h, FND_SGC_SET_TARGET, args, 0, 0, 0, 0, 0);
}
/* Clip rectangle in target pixels: [x0, x1) x [y0, y1). Default is the whole surface. */
static inline fnd_status fnd_sgc_set_clip(fnd_handle h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    uint32_t args[4] = {x0 | (y0 << 16), x1 | (y1 << 16), 0, 0};
    return fnd_call(h, FND_SGC_SET_CLIP, args, 0, 0, 0, 0, 0);
}
/* Writes bytes into the window pool (offset in VRAM, FND_SGC_TARGET_POOL..POOL_END). The data of
 * one call is at most FND_IPC_MAX_DATA bytes. The pool holds window surfaces and, for the guisrv, the
 * glyph atlas that BLIT reads (8-bit alpha). */
static inline fnd_status fnd_sgc_pool_write(fnd_handle h, uint32_t offset, const void *data, uint32_t bytes) {
    uint32_t args[4] = {offset, 0, 0, 0};
    return fnd_call(h, FND_SGC_POOL_WRITE, args, data, bytes, 0, 0, 0);
}
#endif
