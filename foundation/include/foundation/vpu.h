#ifndef FOUNDATION_VPU_H
#define FOUNDATION_VPU_H
#include <foundation/fnd.h>

/* /dev/vpu, spec_Foundation_API.md §9.9 and spec_CGE.md §12.4.
 * Command words are big-endian VPU command words (spec_VPU.md §6). */
#define FND_VPU_GET_STATUS 0x1600u
#define FND_VPU_SET_OUTPUT 0x1601u
#define FND_VPU_RESET 0x1602u
#define FND_VPU_WAIT_IDLE 0x1603u
#define FND_VPU_SET_RESOLUTION 0x1604u
#define FND_VPU_WRITE_PART 0x1605u
#define FND_VPU_SET_DOUBLE_BUFFER 0x1606u
#define FND_VPU_FLIP 0x1607u

#define FND_VPU_STATUS_BUSY 0x01u
#define FND_VPU_STATUS_FIFO_FULL 0x02u
#define FND_VPU_STATUS_DONE 0x04u
#define FND_VPU_STATUS_COMMAND_ERROR 0x08u
#define FND_VPU_STATUS_TARGET_ERROR 0x10u
#define FND_VPU_STATUS_FIFO_OVERFLOW 0x20u
/* DONE and the sticky error bits are write-1-to-clear. */
#define FND_VPU_STATUS_STICKY 0x3Cu

#define FND_VPU_OP_END 0x00000000u
#define FND_VPU_OP_SET_STATE 0x01000000u
#define FND_VPU_OP_SET_MATRIX 0x02000000u
#define FND_VPU_OP_SET_TARGET 0x03000000u
#define FND_VPU_OP_CLEAR 0x04000000u
#define FND_VPU_OP_DRAW_TRIANGLES 0x10000000u
#define FND_VPU_OP_DRAW_INDEXED 0x11000000u
#define FND_VPU_OP_DRAW_FLAT_TRIANGLE 0x12000000u
#define FND_VPU_OP_DRAW_TL_TRIANGLE 0x14000000u
#define FND_VPU_OP_SET_LIGHT 0x15000000u
#define FND_VPU_OP_DRAW_TL_LIT_TRIANGLE 0x16000000u
#define FND_VPU_OP_TEXTURE_UPLOAD 0x17000000u
#define FND_VPU_OP_DRAW_TEXTURED_TRIANGLE 0x18000000u
#define FND_VPU_OP_DRAW_TEXTURED_LIT_TRIANGLE 0x19000000u
#define FND_VPU_OP_MODEL_UPLOAD 0x1A000000u
#define FND_VPU_OP_DRAW_MODEL 0x1B000000u
#define FND_VPU_OP_NOP 0x7F000000u

/* Matrix IDs (spec_VPU.md §6.5). */
#define FND_VPU_MATRIX_MODEL 0u
#define FND_VPU_MATRIX_VIEW 1u
#define FND_VPU_MATRIX_PROJECTION 2u

typedef struct {
    uint32_t status, fifo_level, fifo_capacity;
} fnd_vpu_status;

/* Header helpers use the existing fnd WAL's fnd_call; no new WAL ABI. */
static inline fnd_status fnd_vpu_get_status(fnd_handle h, uint32_t clear, fnd_vpu_status *out) {
    uint32_t args[4] = {clear, 0, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_VPU_GET_STATUS, args, 0, 0, 0, 0, &rep);
    if (st == FND_OK) {
        out->status = rep.a0;
        out->fifo_level = rep.a1;
        out->fifo_capacity = rep.a2;
    }
    return st;
}

static inline fnd_status fnd_vpu_set_output(fnd_handle h, uint32_t gp) {
    uint32_t args[4] = {gp, 0, 0, 0};
    return fnd_call(h, FND_VPU_SET_OUTPUT, args, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_vpu_reset(fnd_handle h) {
    return fnd_call(h, FND_VPU_RESET, 0, 0, 0, 0, 0, 0);
}

/* timeout is in ticks (FND_FOREVER allowed; 0 never waits and gives WOULD_BLOCK). */
static inline fnd_status fnd_vpu_wait_idle(fnd_handle h, uint32_t timeout) {
    uint32_t args[4] = {0, timeout, 0, 0};
    return fnd_call(h, FND_VPU_WAIT_IDLE, args, 0, 0, 0, 0, 0);
}

static inline fnd_status fnd_vpu_set_resolution(fnd_handle h, uint32_t high) {
    uint32_t args[4] = {high, 0, 0, 0};
    return fnd_call(h, FND_VPU_SET_RESOLUTION, args, 0, 0, 0, 0, 0);
}

/* Double buffering (§9.9). While enabled the VPU draws into a hidden color
 * buffer and fnd_vpu_flip shows it. Enabling clears the hidden buffer and the
 * depth buffer. RESET and SET_RESOLUTION turn it off. */
static inline fnd_status fnd_vpu_set_double_buffer(fnd_handle h, uint32_t enable) {
    uint32_t args[4] = {enable, 0, 0, 0};
    return fnd_call(h, FND_VPU_SET_DOUBLE_BUFFER, args, 0, 0, 0, 0, 0);
}

/* Waits until the VPU is idle (timeout as in fnd_vpu_wait_idle), then swaps the
 * shown and the drawn buffer. There is no VBlank latch: call it right after
 * fnd_fb_wait_vsync. The new hidden buffer holds an old frame. */
static inline fnd_status fnd_vpu_flip(fnd_handle h, uint32_t timeout) {
    uint32_t args[4] = {0, timeout, 0, 0};
    return fnd_call(h, FND_VPU_FLIP, args, 0, 0, 0, 0, 0);
}

/* Queues whole commands while the FIFO has room. *done counts words. A short
 * result stops on a command boundary, so the caller resumes at words[*done].
 * Never blocks: WOULD_BLOCK with *done == 0 means the FIFO is full. */
static inline fnd_status fnd_vpu_submit(fnd_handle h, const uint32_t *words, uint32_t count, uint32_t *done) {
    uint32_t sent = 0;
    while (sent < count) {
        /* Each call must start at a command header, so split between commands. */
        uint32_t end = sent;
        while (end < count) {
            uint32_t len = 1u + (words[end] & 0x00FFFFFFu);
            if (len > count - end) return FND_E_BAD_ARG;
            if (len > FND_IPC_MAX_DATA / 4u - (end - sent)) break;
            end += len;
        }
        uint32_t n = end - sent;
        if (!n) return FND_E_BAD_ARG; /* one command larger than an IPC message */
        fnd_msg rep;
        fnd_status st = fnd_call(h, FND_ST_WRITE, 0, words + sent, n * 4u, 0, 0, &rep);
        uint32_t got = rep.a0 / 4u;
        if (got > n) got = n; /* a driver bug must not walk past the buffer */
        sent += got;
        if (st != FND_OK) {
            *done = sent;
            return st;
        }
        if (got < n) break;
    }
    *done = sent;
    return FND_OK;
}

/* Sends one TEXTURE_UPLOAD or MODEL_UPLOAD command of any length (words[0] is
 * its header, count its total words) with VPU_WRITE_PART. Retries while the
 * FIFO is full. A failure leaves the command incomplete: use fnd_vpu_reset. */
static inline fnd_status fnd_vpu_upload(fnd_handle h, const uint32_t *words, uint32_t count) {
    uint32_t sent = 0;
    while (sent < count) {
        uint32_t n = count - sent;
        if (n > FND_IPC_MAX_DATA / 4u) n = FND_IPC_MAX_DATA / 4u;
        fnd_msg rep;
        fnd_status st = fnd_call(h, FND_VPU_WRITE_PART, 0, words + sent, n * 4u, 0, 0, &rep);
        if (st == FND_E_WOULD_BLOCK) continue;
        if (st != FND_OK) return st;
        if (rep.a0 / 4u > n) return FND_E_IO;
        sent += rep.a0 / 4u;
    }
    return FND_OK;
}
#endif
