/* /dev/input and dev.coninput (doc/spec_CGE.md 12.1). The kernel is the only
 * reader of the PeC event FIFO. It drains the FIFO on every scheduler tick and
 * on every call (the FIFO holds 256 events, a tick is 10 ms), keeps keyboard,
 * mouse and pad state, and feeds two consumers:
 *   - dev.coninput: raw events for the console service (keyboard only, with the
 *     GRAB filter), one stream, only for a process with FND_CAP_SVC;
 *   - dev.input: state and events for one game stream.
 * A SLINK host adds its keyboard, mouse and pads as the same events
 * (input_remote, doc/spec_SLINK.md §7.4), which also works without PeC input
 * (Tang). User buffers pass through mm_copy_*. Calls run with IRQs disabled. */
#include "internal.h"
#include <foundation/input.h>

#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#ifdef FND_PLATFORM_TANG
#define PEC_STATE(a) 0u /* the FPGA PeC has no input registers */
#else
#define PEC_STATE(a) R32(a)
#endif
#define PEC_EVENT_DATA 0x80040030u
#define PEC_EVENT_STATUS 0x80040034u
#define PEC_EVENT_POP 0x80040038u
#define PEC_MOUSE_X 0x80040040u
#define PEC_MOUSE_Y 0x80040044u
#define PEC_PAD(slot) (0x80040080u + (slot) * 0x40u)

#define QN 256u
#define HID_LCTRL 224u
#define HID_RCTRL 228u
#define HID_C 6u
#define DRAIN_LIMIT 600u

typedef struct { uint32_t tick, event; } input_event;

static uint32_t stream_open, grabbed, con_attached;
static uint32_t flag_overflow;

static uint32_t kb_down[8], kb_pressed[8], kb_released[8];
static uint32_t btn_pressed, btn_released, btn_down;
static int32_t mouse_dx, mouse_dy, wheel_v, wheel_h;
static uint32_t pad_pressed[4], pad_released[4];

static input_event sq[QN];
static uint32_t sq_head, sq_count;
static uint32_t cq[QN];
static uint32_t cq_head, cq_count;
static uint32_t con_down[8]; /* keys the console has seen pressed */

static uint32_t bit(const uint32_t *set, uint32_t usage) { return (set[usage >> 5] >> (usage & 31u)) & 1u; }
static void set_bit(uint32_t *set, uint32_t usage, uint32_t on) {
    if (on) set[usage >> 5] |= 1u << (usage & 31u); else set[usage >> 5] &= ~(1u << (usage & 31u));
}

static void con_push(uint32_t event) {
    if (cq_count < QN) { cq[(cq_head + cq_count) % QN] = event; ++cq_count; }
}

static uint32_t key_event(uint32_t usage, uint32_t down) { return (usage << 16) | (down ? 1u : 0u); }

/* The console only sees keys while the stream is not grabbed, with two exceptions that keep it
 * consistent: the release of a key it saw pressed, and Ctrl+C (§12.1.4), for which it first gets
 * the held Ctrl keys so that it can recognise the combination. */
static void console_route(uint32_t usage, uint32_t down, uint32_t event) {
    if (!con_attached) return;
    if (grabbed) {
        if (!down) {
            if (!bit(con_down, usage)) return;
        } else if (usage == HID_C && (bit(kb_down, HID_LCTRL) || bit(kb_down, HID_RCTRL))) {
            for (uint32_t k = HID_LCTRL; k <= HID_RCTRL; k += HID_RCTRL - HID_LCTRL)
                if (bit(kb_down, k) && !bit(con_down, k)) { con_push(key_event(k, 1)); set_bit(con_down, k, 1); }
        } else {
            return;
        }
    } else if (!down && !bit(con_down, usage)) {
        return;
    }
    con_push(event);
    set_bit(con_down, usage, down);
}

static void stream_push(uint32_t event) {
    if (!stream_open) return;
    if (sq_count == QN) { flag_overflow = 1; return; }
    sq[(sq_head + sq_count) % QN] = (input_event){fnd_ticks(), event};
    ++sq_count;
}

/* What the SLINK host holds down or has plugged in, so that all of it can be
 * released when the host goes away. */
static uint32_t host_keys[8], host_buttons, host_mouse, host_x, host_y;
static struct { uint32_t status, buttons; uint16_t axis[6]; } host_pad[4];

static void handle(uint32_t event) {
    uint32_t type = event >> 28, dev = (event >> 24) & 15u, code = (event >> 16) & 255u, value = event & 0xFFFFu;
    int32_t sval = (int32_t)(int16_t)value;
    switch (type) {
    case 0: { /* KEY */
        uint32_t down = value != 0, was = bit(kb_down, code);
        if (down && !was) set_bit(kb_pressed, code, 1);
        if (!down && was) set_bit(kb_released, code, 1);
        console_route(code, down, event);
        set_bit(kb_down, code, down);
        break;
    }
    case 1: /* MOUSE_BUTTON */
        if (code < 5u) {
            uint32_t b = 1u << code;
            if (value) { if (!(btn_down & b)) btn_pressed |= b; btn_down |= b; }
            else { if (btn_down & b) btn_released |= b; btn_down &= ~b; }
        }
        break;
    case 2: if (code == 0) mouse_dx += sval; else if (code == 1) mouse_dy += sval; break;
    case 3: if (code == 0) wheel_v += sval; else if (code == 1) wheel_h += sval; break;
    case 4: /* PAD_BUTTON */
        if (dev >= 2u && dev <= 5u && code < 32u) {
            uint32_t slot = dev - 2u, b = 1u << code;
            if (value) pad_pressed[slot] |= b; else pad_released[slot] |= b;
        }
        break;
    default: break;
    }
    stream_push(event);
}

static void host_event(uint32_t event) {
    uint32_t type = event >> 28, dev = (event >> 24) & 15u, code = (event >> 16) & 255u, value = event & 0xFFFFu;
    if (type > 5u) return;
    if (type == 0) {
        set_bit(host_keys, code, value != 0);
    } else if (type <= 3u) {
        host_mouse = 1;
        if (type == 1 && code < 5u) {
            if (value) host_buttons |= 1u << code; else host_buttons &= ~(1u << code);
        }
    } else {
        if (dev < 2u || dev > 5u || !(host_pad[dev - 2u].status & 1u)) return;
        if (type == 4 && code < 14u) {
            if (value) host_pad[dev - 2u].buttons |= 1u << code; else host_pad[dev - 2u].buttons &= ~(1u << code);
        } else if (type == 5 && code < 6u) {
            host_pad[dev - 2u].axis[code] = (uint16_t)value;
        }
    }
    handle(event);
}

static void host_pad_set(uint32_t slot, uint32_t status) {
    if (!(status & 1u)) {
        for (uint32_t b = 0; b < 14u; ++b)
            if (host_pad[slot].buttons & (1u << b)) host_event(4u << 28 | (slot + 2u) << 24 | b << 16);
        host_pad[slot].buttons = 0;
        status = 0;
    }
    if (!(status & 1u) || !(host_pad[slot].status & 1u))
        for (uint32_t a = 0; a < 6u; ++a) host_pad[slot].axis[a] = 0;
    host_pad[slot].status = status & 7u;
}

static void host_reset(void) {
    for (uint32_t usage = 0; usage < 256u; ++usage)
        if (bit(host_keys, usage)) host_event(key_event(usage, 0));
    for (uint32_t b = 0; b < 5u; ++b)
        if (host_buttons & (1u << b)) host_event(1u << 28 | 1u << 24 | b << 16);
    for (uint32_t s = 0; s < 4u; ++s) host_pad_set(s, 0);
    host_mouse = 0;
}

/* One PERIPH message (not TIME). */
void input_remote(const uint8_t *p, uint32_t len) {
    if (!len) return;
    if (p[0] == 0 && len > 1u && (len - 1u) % 4u == 0 && len <= 1u + 4u * QN) {
        input_poll();
        for (uint32_t i = 1; i < len; i += 4u)
            host_event((uint32_t)p[i] << 24 | (uint32_t)p[i + 1u] << 16 | (uint32_t)p[i + 2u] << 8 | p[i + 3u]);
    } else if (p[0] == 1 && len == 5u) {
        host_mouse = 1;
        host_x = (uint32_t)p[1] << 8 | p[2];
        host_y = (uint32_t)p[3] << 8 | p[4];
        if (host_x > 639u) host_x = 639u;
        if (host_y > 479u) host_y = 479u;
    } else if (p[0] == 2 && len == 3u && p[1] < 4u) {
        host_pad_set(p[1], p[2]);
    } else if (p[0] == 3 && len == 1u) {
        host_reset();
    }
}

void input_remote_reset(void) { host_reset(); }

/* The state words of one pad: status, buttons, sticks, triggers, caps. */
static void pad_state(uint32_t s, uint32_t *status, uint32_t *buttons, uint32_t *axes, uint32_t *caps) {
    if (host_pad[s].status & 1u) {
        *status = host_pad[s].status;
        *buttons = host_pad[s].buttons;
        for (uint32_t a = 0; a < 4u; ++a) axes[a] = (uint32_t)(int32_t)(int16_t)host_pad[s].axis[a];
        axes[4] = host_pad[s].axis[4] | (uint32_t)host_pad[s].axis[5] << 16;
        *caps = 7u;
        return;
    }
    uint32_t base = PEC_PAD(s);
    (void)base;
    *status = PEC_STATE(base);
    *buttons = PEC_STATE(base + 0x04u);
    for (uint32_t a = 0; a < 5u; ++a) axes[a] = PEC_STATE(base + 0x08u + 4u * a);
    *caps = PEC_STATE(base + 0x20u);
}

void input_poll(void) {
#ifdef FND_PLATFORM_TANG
    return; /* the FPGA PeC has no event FIFO */
#else
    if (!stream_open && !con_attached) return;
    for (uint32_t n = 0; n < DRAIN_LIMIT; ++n) {
        uint32_t status = R32(PEC_EVENT_STATUS);
        if (status & 2u) { R32(PEC_EVENT_STATUS) = 2u; flag_overflow = 1; }
        if (!(status & 1u)) return;
        uint32_t event = R32(PEC_EVENT_DATA);
        R32(PEC_EVENT_POP) = 1u;
        handle(event);
    }
#endif
}

int32_t input_open(uint32_t kind, struct fnd_proc *proc, uint32_t flags) {
    if (flags != FND_OPEN_READ) return FND_E_BAD_ARG; /* read only; WRITE is BAD_ARG */
    if (kind == KDEV_CONINPUT) {
        if (!(proc->caps & FND_CAP_SVC)) return FND_E_ACCESS;
        if (con_attached) return FND_E_BUSY;
        con_attached = 1;
        cq_head = cq_count = 0;
        for (uint32_t i = 0; i < 8u; ++i) con_down[i] = 0;
        return FND_OK;
    }
    if (stream_open) return FND_E_BUSY;
    input_poll();
    stream_open = 1;
    fb_vsync_acquire();
    sq_head = sq_count = 0;
    grabbed = 0;
    flag_overflow = 0;
    for (uint32_t i = 0; i < 8u; ++i) kb_pressed[i] = kb_released[i] = 0;
    btn_pressed = btn_released = 0;
    mouse_dx = mouse_dy = wheel_v = wheel_h = 0;
    for (uint32_t i = 0; i < 4u; ++i) pad_pressed[i] = pad_released[i] = 0;
    return FND_OK;
}

void input_close(uint32_t kind) {
    if (kind == KDEV_CONINPUT) {
        con_attached = 0;
        cq_head = cq_count = 0;
        return;
    }
    if (stream_open) fb_vsync_release();
    stream_open = 0;
    grabbed = 0;
    sq_head = sq_count = 0;
}

static void get_state(struct fnd_proc *proc, fnd_msg *r) {
    uint32_t w[FND_INPUT_STATE_SIZE / 4u] = {0};
    w[0] = FND_INPUT_STATE_SIZE;
    w[1] = (flag_overflow ? FND_INPUT_F_OVERFLOW : 0u) | (grabbed ? FND_INPUT_F_GRABBED : 0u);
    w[2] = fb_vsync_count();
    for (uint32_t i = 0; i < 8u; ++i) {
        w[4u + i] = kb_down[i];
        w[12u + i] = kb_pressed[i];
        w[20u + i] = kb_released[i];
        kb_pressed[i] = kb_released[i] = 0;
    }
    w[28] = host_mouse ? host_x : PEC_STATE(PEC_MOUSE_X);
    w[29] = host_mouse ? host_y : PEC_STATE(PEC_MOUSE_Y);
    w[30] = (uint32_t)mouse_dx;
    w[31] = (uint32_t)mouse_dy;
    w[32] = (uint32_t)wheel_v;
    w[33] = (uint32_t)wheel_h;
    w[34] = btn_down;
    w[35] = btn_pressed;
    w[36] = btn_released;
    for (uint32_t s = 0; s < 4u; ++s) {
        uint32_t *p = &w[40u + s * 12u];
        pad_state(s, &p[0], &p[1], &p[4], &p[9]);
        p[2] = pad_pressed[s];
        p[3] = pad_released[s];
        pad_pressed[s] = pad_released[s] = 0;
    }
    btn_pressed = btn_released = 0;
    mouse_dx = mouse_dy = wheel_v = wheel_h = 0;
    flag_overflow = 0;
    mm_copy_to_user(proc, r->buf, w, sizeof w);
    r->len = sizeof w;
}

int32_t input_call(struct fnd_proc *proc, uint32_t kind, const fnd_msg *m, fnd_msg *r, uint32_t cap) {
    input_poll();
    if (kind == KDEV_CONINPUT) {
        if (m->op != FND_ST_READ) return m->op == FND_ST_SYNC ? FND_OK : FND_E_UNSUPPORTED;
        uint32_t n = m->a0 < cap ? m->a0 : cap;
        if (n > FND_IPC_MAX_DATA) n = FND_IPC_MAX_DATA;
        n &= ~3u;
        if (!n) return FND_E_BAD_ARG;
        if (!cq_count) return FND_E_WOULD_BLOCK;
        uint32_t out[FND_IPC_MAX_DATA / 4u], k = 0;
        while (k < n / 4u && cq_count) {
            out[k++] = cq[cq_head];
            cq_head = (cq_head + 1u) % QN;
            --cq_count;
        }
        mm_copy_to_user(proc, r->buf, out, k * 4u);
        r->len = k * 4u;
        return FND_OK;
    }
    switch (m->op) {
    case FND_INPUT_GET_STATE:
        if (cap < FND_INPUT_STATE_SIZE) return FND_E_LIMIT; /* nothing is consumed */
        get_state(proc, r);
        return FND_OK;
    case FND_INPUT_GRAB:
        if (m->a0 > 1u) return FND_E_BAD_ARG;
        grabbed = m->a0;
        return FND_OK;
    case FND_INPUT_GET_INFO: {
        uint32_t pads = 0;
        for (uint32_t s = 0; s < 4u; ++s) pads |= ((host_pad[s].status | PEC_STATE(PEC_PAD(s))) & 1u) << s;
        r->a0 = pads;
        r->a1 = 1u; /* PeC has no mouse-presence bit: the host mouse is assumed */
        return FND_OK;
    }
    case FND_ST_READ: {
        uint32_t n = m->a0 < cap ? m->a0 : cap;
        if (n > FND_IPC_MAX_DATA) n = FND_IPC_MAX_DATA;
        if (!n || (n & 7u) || (m->a0 & 7u)) return FND_E_BAD_ARG;
        if (!sq_count) return FND_E_WOULD_BLOCK;
        input_event out[FND_IPC_MAX_DATA / 8u];
        uint32_t k = 0;
        while (k < n / 8u && sq_count) {
            out[k++] = sq[sq_head];
            sq_head = (sq_head + 1u) % QN;
            --sq_count;
        }
        mm_copy_to_user(proc, r->buf, out, k * 8u);
        r->len = k * 8u;
        return FND_OK;
    }
    case FND_ST_STAT: {
        if (cap < sizeof(fnd_stat_t)) return FND_E_LIMIT;
        fnd_stat_t st = {0};
        st.type = FND_TYPE_DEVICE;
        st.mode = 0x0024u;
        st.flags = FND_STAT_READ_ONLY;
        mm_copy_to_user(proc, r->buf, &st, sizeof st);
        r->len = sizeof st;
        return FND_OK;
    }
    case FND_ST_SYNC:
        return FND_OK;
    default:
        return FND_E_UNSUPPORTED; /* SEEK, WRITE, TRUNCATE */
    }
}
