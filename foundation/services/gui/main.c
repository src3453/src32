/* The display server "gui" (doc/spec_Foundation_gui.md §5).
 *
 * It registers as "gui". The first window opens /dev/fb0 (INDEX8 640x480, which hides the console) and
 * grabs /dev/input; the last one gives both back. Windows have a server-side INDEX8 buffer; clients
 * send the commands libgui recorded (GUIS_EXEC), which the server runs into the buffer. The screen is
 * composed in a RAM shadow (desktop, then every window bottom to top with its decoration) and the
 * damaged part is sent to the display with FB_BLIT; the cursor is added only on the way out, so
 * moving it never touches the shadow. The server polls the input state every tick while a session is
 * open (the loop's receive timeout is one tick). */
#include <foundation/fb.h>
#include <foundation/fnd.h>
#include <foundation/guisrv.h>
#include <foundation/input.h>
#include <foundation/libgui.h>
#include <foundation/sys.h>

#include "gui_font.h"

#define SW 640
#define SH 480
#define TITLE_H 18
#define MAX_WINDOWS 16u
#define MAX_CLIENTS 8u
#define EVENTS 32u
#define LOOKUP_BADGE 0x80000000u
#define STRIP_BYTES 4000u

struct client {
    uint32_t badge; /* 0: free */
    guis_event queue[EVENTS];
    uint32_t head, count;
    uint32_t wait_token; /* a parked GUIS_NEXT_EVENT, 0 when none */
    uint32_t watch;      /* wants GUIS_EV_WINDOWS */
};

struct window {
    uint32_t id; /* 0: free */
    uint32_t client; /* index in clients[] */
    uint32_t flags;  /* GUIS_WF_* */
    int32_t x, y, w, h; /* client area on the screen */
    uint8_t *pix;
    char title[32];
};

static struct client clients[MAX_CLIENTS];
static struct window wins[MAX_WINDOWS];
static uint8_t zorder[MAX_WINDOWS]; /* indices into wins[], bottom first */
static uint32_t nz, next_id, next_badge;
static uint32_t focus_id;
static uint8_t *shadow;
static fnd_handle fbh, inh;
static int session;
static int32_t mx = SW / 2, my = SH / 2;
static int dragging;
static int32_t drag_dx, drag_dy;
static int outline_on;       /* the drag outline (old-Windows style: the window moves on release) */
static int32_t outline_x, outline_y; /* client position the window would get */
static uint32_t capture_id;
static uint8_t data[FND_IPC_MAX_DATA] __attribute__((aligned(4)));
static uint8_t strip[STRIP_BYTES] __attribute__((aligned(4)));

static const uint8_t palette[10 * 3] = {
    0, 96, 96,       /* desktop */
    0, 0, 0,         /* black */
    255, 255, 255,   /* white */
    192, 192, 192,   /* face */
    128, 128, 128,   /* shadow */
    0, 0, 168,       /* title */
    112, 112, 128,   /* title, inactive */
    208, 224, 255,   /* hot */
    150, 170, 220,   /* press */
    0, 160, 0,       /* accent */
};

static const char cursor_shape[16][13] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ",
    "X.....X     ", "X......X    ", "X.......X   ", "X....XXXXX  ", "X..X..X     ", "X.X X..X    ",
    "XX  X..X    ", "X    X..X   ", "      X..X  ", "      XXXX  ",
};

/* ---- geometry ---- */

typedef struct { int32_t x, y, w, h; } rect;

static int32_t imin(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t imax(int32_t a, int32_t b) { return a > b ? a : b; }

static rect clip_screen(rect r) {
    int32_t x0 = imax(r.x, 0), y0 = imax(r.y, 0), x1 = imin(r.x + r.w, SW), y1 = imin(r.y + r.h, SH);
    rect o = {x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
    return o;
}

static rect outer(const struct window *w) {
    if (w->flags & GUIS_WF_BARE) {
        rect b = {w->x, w->y, w->w, w->h};
        return b;
    }
    rect r = {w->x - 1, w->y - 1 - TITLE_H, w->w + 2, w->h + 2 + TITLE_H};
    return r;
}

static struct window *find_window(uint32_t id) {
    for (uint32_t i = 0; id && i < MAX_WINDOWS; ++i)
        if (wins[i].id == id) return &wins[i];
    return 0;
}

static rect outline_rect(void) {
    struct window *w = find_window(capture_id);
    rect r = {0, 0, 0, 0};
    if (!w) return r;
    struct window shifted = *w;
    shifted.x = outline_x;
    shifted.y = outline_y;
    return outer(&shifted);
}

static struct window *top_window(void) { return nz ? &wins[zorder[nz - 1]] : 0; }

/* The topmost window that can take the keyboard focus (not a bare one). */
static struct window *top_focusable(void) {
    for (uint32_t i = nz; i-- > 0;)
        if (!(wins[zorder[i]].flags & GUIS_WF_BARE)) return &wins[zorder[i]];
    return 0;
}

static uint32_t layer_of(const struct window *w) {
    return (w->flags & GUIS_WF_BACK) ? 0u : (w->flags & GUIS_WF_TOP) ? 2u : 1u;
}

/* Puts window index `index` (not in zorder) above every window of its layer or a lower one. */
static void insert_z(uint32_t index) {
    uint32_t layer = layer_of(&wins[index]), at = nz;
    while (at > 0 && layer_of(&wins[zorder[at - 1]]) > layer) --at;
    for (uint32_t i = nz; i > at; --i) zorder[i] = zorder[i - 1];
    zorder[at] = (uint8_t)index;
    ++nz;
}

/* Tells the watching clients that the window list changed. */
static void push_event(uint32_t client, uint32_t type, uint32_t window, int32_t x, int32_t y, uint32_t a);
static void notify_windows(void) {
    for (uint32_t i = 0; i < MAX_CLIENTS; ++i)
        if (clients[i].badge && clients[i].watch) push_event(i, GUIS_EV_WINDOWS, 0, 0, 0, 0);
}

/* ---- composition ---- */

static void compose_window(const struct window *w, rect clip) {
    gui_surface s = {shadow, SW, SH, SW};
    gui_rect c = {(int16_t)clip.x, (int16_t)clip.y, (int16_t)clip.w, (int16_t)clip.h};
    rect o = outer(w);
    char text[40];
    uint32_t n = 0;
    while (w->title[n] && n < 31) { text[n] = w->title[n]; ++n; }
    text[n] = 'x';
    uint8_t title_color = w->id == focus_id ? GUIS_PAL_TITLE : GUIS_PAL_TITLE_OFF;
    gui_cmd cmds[6] = {
        {GUI_OP_RECT, GUIS_PAL_FACE, 0, 0, (int16_t)o.x, (int16_t)o.y, (int16_t)o.w, (int16_t)o.h, 0, 0},
        {GUI_OP_FRAME, GUIS_PAL_BLACK, 0, 0, (int16_t)o.x, (int16_t)o.y, (int16_t)o.w, (int16_t)o.h, 0, 0},
        {GUI_OP_RECT, title_color, 0, 0, (int16_t)w->x, (int16_t)(w->y - TITLE_H), (int16_t)w->w, TITLE_H, 0, 0},
        {GUI_OP_TEXT, GUIS_PAL_WHITE, 0, 0, (int16_t)(w->x + 4), (int16_t)(w->y - TITLE_H + 1), (int16_t)(n * 8), 16, 0,
         (uint16_t)n},
        {GUI_OP_RECT, GUIS_PAL_FACE, 0, 0, (int16_t)(w->x + w->w - 17), (int16_t)(w->y - TITLE_H + 1), 16, 16, 0, 0},
        {GUI_OP_TEXT, GUIS_PAL_BLACK, 0, 0, (int16_t)(w->x + w->w - 13), (int16_t)(w->y - TITLE_H + 1), 8, 16, (uint16_t)n, 1},
    };
    if (!(w->flags & GUIS_WF_BARE)) gui_exec(cmds, 6, text, gui_font_8x16, &s, &c);
    rect area = {w->x, w->y, w->w, w->h};
    int32_t x0 = imax(area.x, clip.x), y0 = imax(area.y, clip.y);
    int32_t x1 = imin(area.x + area.w, clip.x + clip.w), y1 = imin(area.y + area.h, clip.y + clip.h);
    for (int32_t y = y0; y < y1; ++y) {
        const uint8_t *src = w->pix + (uint32_t)(y - w->y) * (uint32_t)w->w + (uint32_t)(x0 - w->x);
        uint8_t *dst = shadow + (uint32_t)y * SW + (uint32_t)x0;
        for (int32_t x = 0; x < x1 - x0; ++x) dst[x] = src[x];
    }
}

static void compose(rect r) {
    r = clip_screen(r);
    if (!r.w || !r.h) return;
    for (int32_t y = r.y; y < r.y + r.h; ++y)
        for (int32_t x = r.x; x < r.x + r.w; ++x) shadow[(uint32_t)y * SW + (uint32_t)x] = GUIS_PAL_DESKTOP;
    for (uint32_t i = 0; i < nz; ++i) compose_window(&wins[zorder[i]], r);
}

static void overlay_cursor(uint8_t *buf, int32_t bx, int32_t by, int32_t bw, int32_t bh) {
    for (int32_t cy = 0; cy < 16; ++cy) {
        int32_t y = my + cy - by;
        if (y < 0 || y >= bh) continue;
        for (int32_t cx = 0; cx < 12; ++cx) {
            int32_t x = mx + cx - bx;
            char c = cursor_shape[cy][cx];
            if (x < 0 || x >= bw || (c != 'X' && c != '.')) continue;
            buf[y * bw + x] = c == 'X' ? GUIS_PAL_BLACK : GUIS_PAL_WHITE;
        }
    }
}

/* The drag outline is a 2 pixel black/white dotted frame around the would-be outer rectangle, added
 * on the way out like the cursor. */
static rect outline_rect(void);
static void overlay_outline(uint8_t *buf, int32_t bx, int32_t by, int32_t bw, int32_t bh) {
    if (!outline_on) return;
    rect o = outline_rect();
    for (int32_t j = 0; j < bh; ++j) {
        int32_t y = by + j;
        if (y < o.y || y >= o.y + o.h) continue;
        for (int32_t i = 0; i < bw; ++i) {
            int32_t x = bx + i;
            if (x < o.x || x >= o.x + o.w) continue;
            if (x >= o.x + 2 && x < o.x + o.w - 2 && y >= o.y + 2 && y < o.y + o.h - 2) continue;
            buf[j * bw + i] = ((x + y) & 1) ? GUIS_PAL_WHITE : GUIS_PAL_BLACK;
        }
    }
}

/* Sends the rectangle of the shadow (plus the cursor) to the display. */
static void flush(rect r) {
    r = clip_screen(r);
    if (!r.w || !r.h || !session) return;
    int32_t rows = (int32_t)(STRIP_BYTES / (uint32_t)r.w);
    for (int32_t y = r.y; y < r.y + r.h; y += rows) {
        int32_t n = imin(rows, r.y + r.h - y);
        for (int32_t j = 0; j < n; ++j) {
            const uint8_t *src = shadow + (uint32_t)(y + j) * SW + (uint32_t)r.x;
            for (int32_t x = 0; x < r.w; ++x) strip[j * r.w + x] = src[x];
        }
        overlay_outline(strip, r.x, y, r.w, n);
        overlay_cursor(strip, r.x, y, r.w, n);
        fnd_fb_blit b = {FND_FB_BLIT_DATA, 0, FND_FB_ROP_COPY, 0, 0, r.x, y, r.w, n, 0, 0};
        fnd_fb_blit_op(fbh, &b, strip, 0);
    }
}

static void flush(rect r);
static void flush_outline_edges(rect o) {
    rect top = {o.x, o.y, o.w, 2}, bottom = {o.x, o.y + o.h - 2, o.w, 2};
    rect left = {o.x, o.y + 2, 2, o.h - 4}, right = {o.x + o.w - 2, o.y + 2, 2, o.h - 4};
    flush(top);
    flush(bottom);
    flush(left);
    flush(right);
}

static void redraw(rect r) {
    compose(r);
    flush(r);
}

/* ---- events ---- */

static void reply(uint32_t token, int32_t result, uint32_t a0, const void *buf, uint32_t len) {
    fnd_msg msg = {(uint32_t)result, 0, a0, 0, 0, 0, (uint32_t)(uintptr_t)buf, len};
    fnd_sys_ipc_reply(token, &msg); /* a client that is gone needs no answer */
}

static void push_event(uint32_t client, uint32_t type, uint32_t window, int32_t x, int32_t y, uint32_t a) {
    struct client *c = &clients[client];
    guis_event ev = {type, window, x, y, a, 0};
    if (c->wait_token) {
        uint32_t token = c->wait_token;
        c->wait_token = 0;
        reply(token, FND_OK, 0, &ev, sizeof ev);
        return;
    }
    if (c->count == EVENTS) return; /* the newest event is dropped */
    c->queue[(c->head + c->count++) % EVENTS] = ev;
}

static void send_window_event(const struct window *w, uint32_t type, int32_t x, int32_t y, uint32_t a) {
    if (w) push_event(w->client, type, w->id, x - w->x, y - w->y, a);
}

/* ---- session (fb0 and input are held only while a window exists) ---- */

static fnd_handle open_dev(const char *name, uint32_t flags) {
    int32_t svc = fnd_sys_svc_lookup(name);
    if (svc <= 0) return 0;
    uint32_t args[4] = {flags, 0, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call((fnd_handle)svc, FND_DEV_OPEN, args, 0, 0, 0, 0, &rep);
    fnd_sys_handle_close((fnd_handle)svc);
    return st >= 0 && (rep.flags & FND_MSG_XFER_HANDLE) ? rep.a3 : 0;
}

static fnd_status session_start(void) {
    if (session) return FND_OK;
    if (!shadow && !(shadow = fnd_mem_alloc(SW * SH))) return FND_E_NO_MEMORY;
    fbh = open_dev("dev.fb0", FND_OPEN_READ | FND_OPEN_WRITE);
    if (!fbh) return FND_E_NO_MEDIA;
    inh = open_dev("dev.input", FND_OPEN_READ);
    if (fnd_fb_set_format(fbh, FND_FB_INDEX8_640) != FND_OK ||
        fnd_fb_clut_write(fbh, 0, 10, palette) != FND_OK) {
        fnd_close(fbh);
        if (inh) fnd_close(inh);
        fbh = inh = 0;
        return FND_E_NO_MEDIA;
    }
    if (inh) fnd_input_grab(inh, 1);
    session = 1;
    rect all = {0, 0, SW, SH};
    redraw(all);
    return FND_OK;
}

static void session_end(void) {
    if (!session) return;
    session = 0;
    if (inh) fnd_close(inh); /* closing releases the grab */
    fnd_close(fbh); /* restores the console */
    fbh = inh = 0;
    dragging = 0;
    capture_id = 0;
}

/* ---- windows ---- */

static void set_focus(uint32_t id) {
    if (id == focus_id) return;
    struct window *old = find_window(focus_id), *now = find_window(id);
    focus_id = id;
    notify_windows();
    if (old) {
        push_event(old->client, GUIS_EV_FOCUS, old->id, 0, 0, 0);
        rect o = outer(old);
        redraw(o);
    }
    if (now) push_event(now->client, GUIS_EV_FOCUS, now->id, 0, 0, 1);
}

static void remove_z(uint32_t index) {
    uint32_t at = 0;
    while (at < nz && zorder[at] != index) ++at;
    if (at == nz) return;
    for (; at + 1 < nz; ++at) zorder[at] = zorder[at + 1];
    --nz;
}

static void raise_window(struct window *w) {
    uint32_t index = (uint32_t)(w - wins);
    remove_z(index);
    insert_z(index);
}

static void destroy_window(struct window *w) {
    rect o = outer(w);
    uint32_t index = (uint32_t)(w - wins);
    remove_z(index);
    uint32_t id = w->id;
    fnd_mem_free(w->pix);
    w->id = 0;
    w->pix = 0;
    if (capture_id == id) {
        if (outline_on) { /* the dragged window is gone: show the screen without the outline */
            outline_on = 0;
            rect all = {0, 0, SW, SH};
            if (nz) redraw(all);
        }
        dragging = 0;
        capture_id = 0;
    }
    if (focus_id == id) {
        focus_id = 0;
        struct window *t = top_focusable();
        if (t) set_focus(t->id);
    }
    if (nz == 0) {
        session_end();
        notify_windows();
        return;
    }
    redraw(o);
    notify_windows();
}

static void move_window(struct window *w, int32_t x, int32_t y) {
    rect before = outer(w);
    w->x = x;
    w->y = y;
    rect after = outer(w);
    compose(before);
    compose(after);
    flush(before);
    flush(after);
}

/* The window under (x, y) and which part: 1 client area, 2 title bar, 3 close box. */
static struct window *hit_test(int32_t x, int32_t y, int *part) {
    for (uint32_t i = nz; i-- > 0;) {
        struct window *w = &wins[zorder[i]];
        rect o = outer(w);
        if (x < o.x || y < o.y || x >= o.x + o.w || y >= o.y + o.h) continue;
        if ((w->flags & GUIS_WF_BARE) || y >= w->y) *part = 1;
        else if (x >= w->x + w->w - 17 && x < w->x + w->w - 1 && y >= w->y - TITLE_H + 1 && y < w->y - 1) *part = 3;
        else *part = 2;
        return w;
    }
    return 0;
}

static void bring_to_front(struct window *w) {
    uint32_t index = (uint32_t)(w - wins);
    if (zorder[nz - 1] != index) {
        uint32_t before[MAX_WINDOWS], n = nz;
        for (uint32_t i = 0; i < n; ++i) before[i] = zorder[i];
        raise_window(w);
        uint32_t changed = 0;
        for (uint32_t i = 0; i < n; ++i) changed |= before[i] != zorder[i];
        if (changed) {
            rect o = outer(w);
            redraw(o);
        }
    }
    if (!(w->flags & GUIS_WF_BARE)) set_focus(w->id);
}

/* ---- input ---- */

static uint32_t word(const fnd_input_state *s, uint32_t off) { return fnd_input_word(s, off); }

static void on_move(void) {
    if (dragging) {
        struct window *w = find_window(capture_id);
        if (w && outline_on) {
            rect old = outline_rect();
            outline_x = mx - drag_dx;
            outline_y = my - drag_dy;
            flush_outline_edges(old); /* erases it, except where the new outline lies */
            flush_outline_edges(outline_rect());
        }
        return;
    }
    struct window *w = find_window(capture_id);
    int part;
    if (!w) {
        w = hit_test(mx, my, &part);
        if (w && part != 1) w = 0;
    }
    send_window_event(w, GUIS_EV_MOUSE_MOVE, mx, my, 0);
}

static void on_button_down(void) {
    int part;
    struct window *w = hit_test(mx, my, &part);
    if (!w) return;
    bring_to_front(w);
    if (part == 3) {
        push_event(w->client, GUIS_EV_CLOSE, w->id, 0, 0, 0);
    } else if (part == 2) {
        dragging = 1;
        capture_id = w->id;
        drag_dx = mx - w->x;
        drag_dy = my - w->y;
        outline_x = w->x;
        outline_y = w->y;
        outline_on = 1;
        flush_outline_edges(outline_rect());
    } else {
        capture_id = w->id;
        send_window_event(w, GUIS_EV_MOUSE_DOWN, mx, my, 0);
    }
}

static void on_button_up(void) {
    struct window *w = find_window(capture_id);
    if (w && !dragging) send_window_event(w, GUIS_EV_MOUSE_UP, mx, my, 0);
    if (w && dragging && outline_on) {
        rect o = outline_rect();
        outline_on = 0;
        flush_outline_edges(o); /* the outline is gone from the output; the old contents show */
        move_window(w, outline_x, outline_y);
    }
    outline_on = 0;
    dragging = 0;
    capture_id = 0;
}

static void input_poll(void) {
    fnd_input_state st;
    if (!inh || fnd_input_get_state(inh, &st) != FND_OK) return;
    int32_t x = imax(0, imin(SW - 1, (int32_t)word(&st, FND_INPUT_OFF_MOUSE_X)));
    int32_t y = imax(0, imin(SH - 1, (int32_t)word(&st, FND_INPUT_OFF_MOUSE_Y)));
    uint32_t pressed = word(&st, FND_INPUT_OFF_BUTTONS_PRESSED), released = word(&st, FND_INPUT_OFF_BUTTONS_RELEASED);
    if (x != mx || y != my) {
        rect old = {mx, my, 12, 16};
        mx = x;
        my = y;
        rect now = {mx, my, 12, 16};
        flush(old);
        flush(now);
        on_move();
    }
    if (pressed & 1u) on_button_down();
    if (released & 1u) on_button_up();
    struct window *f = find_window(focus_id);
    if (!f) return;
    for (uint32_t usage = 0; usage < 256u; ++usage) {
        if (fnd_input_key(&st.w[FND_INPUT_OFF_KEY_PRESSED / 4u], usage))
            push_event(f->client, GUIS_EV_KEY_DOWN, f->id, 0, 0, usage);
        if (fnd_input_key(&st.w[FND_INPUT_OFF_KEY_RELEASED / 4u], usage))
            push_event(f->client, GUIS_EV_KEY_UP, f->id, 0, 0, usage);
    }
}

/* ---- requests ---- */

static int32_t op_create(uint32_t client, const fnd_recv *r, uint32_t *id_out) {
    const fnd_msg *m = &r->msg;
    int32_t w = (int32_t)m->a2, h = (int32_t)(m->a3 & 0xFFFFu);
    uint32_t flags = m->a3 >> 16;
    if (flags & ~(GUIS_WF_BARE | GUIS_WF_TOP | GUIS_WF_BACK) || ((flags & GUIS_WF_TOP) && (flags & GUIS_WF_BACK)))
        return FND_E_BAD_ARG;
    if (w < 1 || w > SW || h < 1 || h > SH || r->total > 31u) return FND_E_BAD_ARG;
    struct window *win = 0;
    for (uint32_t i = 0; i < MAX_WINDOWS; ++i)
        if (!wins[i].id) { win = &wins[i]; break; }
    if (!win) return FND_E_LIMIT;
    fnd_status st = session_start();
    if (st != FND_OK) return st;
    uint8_t *pix = fnd_mem_alloc((uint32_t)(w * h));
    if (!pix) {
        if (!nz) session_end();
        return FND_E_NO_MEMORY;
    }
    for (int32_t i = 0; i < w * h; ++i) pix[i] = GUIS_PAL_FACE;
    next_id = next_id >= 0x7FFFFFFFu ? 1u : next_id + 1u;
    win->id = next_id;
    win->client = client;
    win->flags = flags;
    win->x = (int32_t)m->a0;
    win->y = (int32_t)m->a1;
    win->w = w;
    win->h = h;
    win->pix = pix;
    for (uint32_t i = 0; i < r->total; ++i) win->title[i] = (char)data[i];
    win->title[r->total] = 0;
    insert_z((uint32_t)(win - wins));
    rect o = outer(win);
    if (!(flags & GUIS_WF_BARE)) set_focus(win->id);
    redraw(o);
    notify_windows();
    *id_out = win->id;
    return FND_OK;
}

static int32_t op_exec(uint32_t client, const fnd_recv *r) {
    const fnd_msg *m = &r->msg;
    struct window *w = find_window(m->a0);
    if (!w || w->client != client) return FND_E_BAD_HANDLE;
    if (r->total < sizeof(guis_exec_header)) return FND_E_BAD_ARG;
    const guis_exec_header *hd = (const guis_exec_header *)(const void *)data;
    uint32_t ncmd = hd->ncmd, ntext = hd->ntext;
    if (r->total != sizeof *hd + ncmd * sizeof(gui_cmd) + ntext) return FND_E_BAD_ARG;
    const gui_cmd *cmds = (const gui_cmd *)(const void *)(data + sizeof *hd);
    const char *text = (const char *)(data + sizeof *hd + ncmd * sizeof(gui_cmd));
    for (uint32_t i = 0; i < ncmd; ++i)
        if ((uint32_t)cmds[i].text_off + cmds[i].text_len > ntext) return FND_E_BAD_ARG;
    rect clip = {(int16_t)(m->a1 >> 16), (int16_t)(m->a1 & 0xFFFFu), (int16_t)(m->a2 >> 16), (int16_t)(m->a2 & 0xFFFFu)};
    int32_t x0 = imax(clip.x, 0), y0 = imax(clip.y, 0), x1 = imin(clip.x + clip.w, w->w), y1 = imin(clip.y + clip.h, w->h);
    if (x1 <= x0 || y1 <= y0) return FND_OK;
    if (m->a3 & GUIS_EXEC_CLEAR) {
        uint8_t bg = (uint8_t)(m->a3 >> 8);
        for (int32_t y = y0; y < y1; ++y)
            for (int32_t x = x0; x < x1; ++x) w->pix[y * w->w + x] = bg;
    }
    gui_surface s = {w->pix, w->w, w->h, w->w};
    gui_rect c = {(int16_t)x0, (int16_t)y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0)};
    gui_exec(cmds, ncmd, text, gui_font_8x16, &s, &c);
    rect dirty = {w->x + x0, w->y + y0, x1 - x0, y1 - y0};
    redraw(dirty);
    return FND_OK;
}

static void client_gone(uint32_t badge) {
    for (uint32_t i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].badge != badge) continue;
        for (uint32_t k = 0; k < MAX_WINDOWS; ++k)
            if (wins[k].id && wins[k].client == i) destroy_window(&wins[k]);
        clients[i].badge = 0;
        clients[i].wait_token = 0;
        clients[i].watch = 0;
    }
}

static int32_t client_of(uint32_t badge) {
    for (uint32_t i = 0; badge && i < MAX_CLIENTS; ++i)
        if (clients[i].badge == badge) return (int32_t)i;
    return -1;
}

static int32_t op_connect(fnd_handle port, const fnd_recv *r) {
    for (uint32_t i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].badge) continue;
        next_badge = next_badge >= 0x7FFFFFFFu ? 1u : next_badge + 1u;
        int32_t ch = fnd_sys_chan_create(port, next_badge);
        if (ch < 0) return ch;
        clients[i].badge = next_badge;
        clients[i].head = clients[i].count = clients[i].wait_token = clients[i].watch = 0;
        fnd_msg msg = {FND_OK, FND_MSG_XFER_HANDLE, i, 0, 0, (uint32_t)ch, 0, 0};
        if (fnd_sys_ipc_reply(r->token, &msg) != FND_OK) {
            fnd_sys_handle_close((uint32_t)ch);
            clients[i].badge = 0;
        }
        return FND_OK;
    }
    return FND_E_LIMIT;
}

/* Returns 1 if the request was answered (or is parked), else *result is replied by the caller. */
static int handle(fnd_handle port, const fnd_recv *r, int32_t *result) {
    const fnd_msg *m = &r->msg;
    *result = FND_OK;
    if (r->badge & LOOKUP_BADGE) {
        if (m->op != GUIS_CONNECT) {
            *result = FND_E_UNSUPPORTED;
            return 0;
        }
        *result = op_connect(port, r);
        return *result == FND_OK;
    }
    int32_t c = client_of(r->badge);
    if (c < 0) {
        *result = FND_E_BAD_HANDLE;
        return 0;
    }
    switch (m->op) {
    case GUIS_CREATE: {
        uint32_t id = 0;
        *result = op_create((uint32_t)c, r, &id);
        if (*result == FND_OK) {
            reply(r->token, FND_OK, id, 0, 0);
            return 1;
        }
        return 0;
    }
    case GUIS_DESTROY: {
        struct window *w = find_window(m->a0);
        if (!w || w->client != (uint32_t)c) *result = FND_E_BAD_HANDLE;
        else destroy_window(w);
        return 0;
    }
    case GUIS_EXEC:
        *result = op_exec((uint32_t)c, r);
        return 0;
    case GUIS_MOVE: {
        struct window *w = find_window(m->a0);
        if (!w || w->client != (uint32_t)c) *result = FND_E_BAD_HANDLE;
        else move_window(w, (int32_t)m->a1, (int32_t)m->a2);
        return 0;
    }
    case GUIS_LIST: {
        guis_winfo list[GUIS_MAX_WINFO];
        uint32_t n = 0;
        for (uint32_t i = 0; i < nz && n < GUIS_MAX_WINFO; ++i) {
            const struct window *w = &wins[zorder[i]];
            if (w->flags & GUIS_WF_BARE) continue;
            list[n].id = w->id;
            list[n].focused = w->id == focus_id;
            for (uint32_t k = 0; k < 32u; ++k) list[n].title[k] = w->title[k];
            ++n;
        }
        reply(r->token, FND_OK, n, list, n * (uint32_t)sizeof list[0]);
        return 1;
    }
    case GUIS_WATCH:
        clients[c].watch = m->a0 ? 1u : 0u;
        return 0;
    case GUIS_ACTIVATE: {
        struct window *w = find_window(m->a0);
        if (!w || (w->flags & GUIS_WF_BARE)) *result = FND_E_BAD_HANDLE;
        else bring_to_front(w);
        return 0;
    }
    case GUIS_NEXT_EVENT: {
        struct client *cl = &clients[c];
        if (cl->count) {
            guis_event ev = cl->queue[cl->head];
            cl->head = (cl->head + 1u) % EVENTS;
            --cl->count;
            reply(r->token, FND_OK, 0, &ev, sizeof ev);
            return 1;
        }
        if (m->a0 != FND_FOREVER || cl->wait_token) {
            *result = FND_E_WOULD_BLOCK;
            return 0;
        }
        cl->wait_token = r->token;
        return 1;
    }
    default:
        *result = FND_E_UNSUPPORTED;
        return 0;
    }
}

int main(void) {
    fnd_init();
    int32_t port = fnd_sys_port_create();
    if (port < 0 || fnd_sys_svc_register("gui", port) != FND_OK) fnd_exit(FND_E_BAD_HANDLE);
    for (;;) {
        fnd_recv r = {{0}, (uint32_t)(uintptr_t)data, sizeof data, 0, 0, 0, 0, session ? 1u : FND_FOREVER, 0};
        int32_t status = fnd_sys_ipc_recv((uint32_t)port, &r);
        if (status == FND_OK && r.token == 0) {
            if (r.msg.op == FND_NOTIFY_CLIENT_GONE) client_gone(r.badge);
        } else if (status == FND_OK) {
            int32_t result;
            r.msg.buf = 0; /* the data is in data[] */
            if (!handle((fnd_handle)port, &r, &result)) reply(r.token, result, 0, 0, 0);
        }
        if (session) input_poll();
    }
}
