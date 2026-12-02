#ifndef FOUNDATION_INPUT_H
#define FOUNDATION_INPUT_H
#include <foundation/fnd.h>

/* /dev/input (spec_CGE.md 12.1, to move to spec_Foundation_API.md). The PeC
 * event FIFO is read by the kernel only; this stream returns the state and the
 * events. All values are big-endian u32. */
#define FND_INPUT_GET_STATE 0x1500u
#define FND_INPUT_GRAB 0x1501u
#define FND_INPUT_GET_INFO 0x1502u

/* fnd_input_state: byte offsets. */
#define FND_INPUT_STATE_SIZE 352u
#define FND_INPUT_OFF_FLAGS 0x04u
#define FND_INPUT_OFF_VSYNC 0x08u
#define FND_INPUT_OFF_KEY_DOWN 0x10u
#define FND_INPUT_OFF_KEY_PRESSED 0x30u
#define FND_INPUT_OFF_KEY_RELEASED 0x50u
#define FND_INPUT_OFF_MOUSE_X 0x70u
#define FND_INPUT_OFF_MOUSE_Y 0x74u
#define FND_INPUT_OFF_MOUSE_DX 0x78u
#define FND_INPUT_OFF_MOUSE_DY 0x7Cu
#define FND_INPUT_OFF_WHEEL_V 0x80u
#define FND_INPUT_OFF_WHEEL_H 0x84u
#define FND_INPUT_OFF_BUTTONS_DOWN 0x88u
#define FND_INPUT_OFF_BUTTONS_PRESSED 0x8Cu
#define FND_INPUT_OFF_BUTTONS_RELEASED 0x90u
#define FND_INPUT_OFF_PAD 0xA0u
#define FND_INPUT_PAD_STRIDE 0x30u
/* Offsets inside one pad block. */
#define FND_INPUT_PAD_STATUS 0x00u
#define FND_INPUT_PAD_DOWN 0x04u
#define FND_INPUT_PAD_PRESSED 0x08u
#define FND_INPUT_PAD_RELEASED 0x0Cu
#define FND_INPUT_PAD_LEFT_X 0x10u
#define FND_INPUT_PAD_LEFT_Y 0x14u
#define FND_INPUT_PAD_RIGHT_X 0x18u
#define FND_INPUT_PAD_RIGHT_Y 0x1Cu
#define FND_INPUT_PAD_TRIGGERS 0x20u
#define FND_INPUT_PAD_CAPS 0x24u
/* Flags. */
#define FND_INPUT_F_OVERFLOW 1u
#define FND_INPUT_F_GRABBED 2u

typedef struct { uint32_t w[FND_INPUT_STATE_SIZE / 4u]; } fnd_input_state;

static inline uint32_t fnd_input_word(const fnd_input_state *s, uint32_t offset) { return s->w[offset / 4u]; }
/* HID keyboard usage (page 7) tests. */
static inline int fnd_input_key(const uint32_t *set8, uint32_t usage) { return (set8[usage / 32u] >> (usage % 32u)) & 1u; }

static inline fnd_status fnd_input_get_state(fnd_handle h, fnd_input_state *state) {
    fnd_input_state got;
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_INPUT_GET_STATE, 0, 0, 0, &got, sizeof got, &rep);
    if (st != FND_OK) return st;
    if (rep.len != sizeof got) return FND_E_IO;
    *state = got;
    return FND_OK;
}

static inline fnd_status fnd_input_grab(fnd_handle h, int on) {
    uint32_t args[4] = {on ? 1u : 0u, 0, 0, 0};
    return fnd_call(h, FND_INPUT_GRAB, args, 0, 0, 0, 0, 0);
}

/* pad_mask: bit n = pad slot n connected. mouse: nonzero when a mouse is present. */
static inline fnd_status fnd_input_get_info(fnd_handle h, uint32_t *pad_mask, uint32_t *mouse) {
    fnd_msg rep;
    fnd_status st = fnd_call(h, FND_INPUT_GET_INFO, 0, 0, 0, 0, 0, &rep);
    if (st == FND_OK) { *pad_mask = rep.a0; *mouse = rep.a1; }
    return st;
}
#endif
