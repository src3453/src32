#ifndef FOUNDATION_GUISRV_H
#define FOUNDATION_GUISRV_H
#include <foundation/fnd.h>
#include <foundation/sys.h>
#include <foundation/libgui.h>

/* The display server "gui" (doc/spec_Foundation_gui.md §5). A client looks the service up, connects
 * (GUIS_CONNECT answers a channel of its own), creates windows and sends them the commands libgui
 * recorded. The server owns the window buffers, the decorations, the cursor, the z order and
 * the screen (/dev/fb0, INDEX8 640x480). Windows are INDEX8. */
#define GUIS_CONNECT 0x8001u /* on the lookup channel: replies the client channel in a3 (transfer) */
#define GUIS_CREATE 0x8010u  /* a0 x, a1 y (client area on screen), a2 w, a3 = flags << 16 | h, data = title (<= 31 bytes); a0 = id */
#define GUIS_DESTROY 0x8011u /* a0 = id */
#define GUIS_EXEC 0x8012u    /* a0 = id, a1 = x << 16 | y, a2 = w << 16 | h (clip, window coordinates),
                              * a3 = flags | bg << 8; data = guis_exec_header + commands + text */
#define GUIS_MOVE 0x8013u    /* a0 = id, a1 = x, a2 = y (i32, the client area on screen) */
#define GUIS_LIST 0x8030u     /* data = guis_winfo[] of the decorated windows (bottom first); a0 = count */
#define GUIS_WATCH 0x8031u    /* a0 = 1: this client gets GUIS_EV_WINDOWS whenever the window list changes; 0: stop */
#define GUIS_ACTIVATE 0x8032u /* a0 = id of any decorated window: raise it and give it the focus */
#define GUIS_TEXT_METRICS 0x8040u /* a0 = font id (0: Unifont, 1..4: /etc/gui.conf), data = UTF-8; a0 = width, a1 = line height, a2 = ascent (BAD_ARG: no such font) */
#define GUIS_FONT_INFO 0x8041u /* a0 = font id or GUIS_FONT_UI; a0 = id (0: Unifont), a1 line height, a2 ascent, a3 em; data = advance[256] of U+0000..U+00FF */
#define GUIS_FONT_UI 0xFFFFu   /* the font the desktop applications use (`ui_font` in /etc/gui.conf) */
#define GUIS_NEXT_EVENT 0x8020u /* a0 = 0 poll (WOULD_BLOCK when empty) or FND_FOREVER (wait); data = guis_event */

/* Window flags (GUIS_CREATE a3 >> 16). A bare window has no decoration and never takes the focus; it is
 * what a taskbar, a menu or a desktop background is. Layers: BACK windows stay below all others, TOP
 * windows above all others; within a layer the last raised is topmost. */
#define GUIS_WF_BARE 1u
#define GUIS_WF_TOP 2u
#define GUIS_WF_BACK 4u

#define GUIS_EXEC_CLEAR 1u /* fill the clip with bg before running the commands */

/* guis_event.type */
#define GUIS_EV_MOUSE_MOVE 1u /* x, y in the window; a = buttons down */
#define GUIS_EV_MOUSE_DOWN 2u /* x, y; a = button (0 left) */
#define GUIS_EV_MOUSE_UP 3u
#define GUIS_EV_KEY_DOWN 4u   /* a = HID keyboard usage */
#define GUIS_EV_KEY_UP 5u
#define GUIS_EV_CLOSE 6u     /* the close box was clicked; the client decides (usually destroys) */
#define GUIS_EV_FOCUS 7u     /* a = 1 gained, 0 lost */
#define GUIS_EV_WINDOWS 8u   /* the window list changed (see GUIS_WATCH); window = 0 */

#define GUIS_MAX_WINFO 16u
typedef struct guis_winfo {
    uint32_t id;
    uint32_t focused; /* 1 for the window that has the keyboard focus */
    char title[32];
} guis_winfo;

typedef struct guis_event {
    uint32_t type, window;
    int32_t x, y;
    uint32_t a, b;
} guis_event;

typedef struct guis_exec_header {
    uint16_t ncmd, ntext;
} guis_exec_header;

/* The palette the server loads (CLUT 0..10) and a theme that uses it. */
#define GUIS_PAL_DESKTOP 0
#define GUIS_PAL_BLACK 1
#define GUIS_PAL_WHITE 2
#define GUIS_PAL_FACE 3
#define GUIS_PAL_SHADOW 4
#define GUIS_PAL_TITLE 5
#define GUIS_PAL_TITLE_OFF 6
#define GUIS_PAL_HOT 7
#define GUIS_PAL_PRESS 8
#define GUIS_PAL_ACCENT 9
#define GUIS_THEME_DEFAULT {GUIS_PAL_FACE, GUIS_PAL_WHITE, GUIS_PAL_BLACK, GUIS_PAL_SHADOW, GUIS_PAL_HOT, GUIS_PAL_PRESS, GUIS_PAL_TITLE, 0}

static inline fnd_status guis_connect(fnd_handle *out) {
    int32_t svc = fnd_sys_svc_lookup("gui");
    if (svc <= 0) return svc < 0 ? svc : FND_E_NOT_FOUND;
    fnd_msg rep;
    fnd_status st = fnd_call((fnd_handle)svc, GUIS_CONNECT, 0, 0, 0, 0, 0, &rep);
    fnd_sys_handle_close((fnd_handle)svc);
    if (st == FND_OK) *out = rep.a3;
    return st;
}

static inline fnd_status guis_create_ex(fnd_handle h, int32_t x, int32_t y, int32_t w, int32_t hgt, uint32_t flags,
                                        const char *title, uint32_t *id) {
    uint32_t args[4] = {(uint32_t)x, (uint32_t)y, (uint32_t)w, (flags << 16) | (uint32_t)hgt}, n = 0;
    while (title[n]) ++n;
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_CREATE, args, title, n, 0, 0, &rep);
    if (st == FND_OK) *id = rep.a0;
    return st;
}

static inline fnd_status guis_create(fnd_handle h, int32_t x, int32_t y, int32_t w, int32_t hgt, const char *title,
                                     uint32_t *id) {
    return guis_create_ex(h, x, y, w, hgt, 0, title, id);
}

/* Fills list (up to max entries) and returns the number of windows, or a negative status. */
static inline int32_t guis_list(fnd_handle h, guis_winfo *list, uint32_t max) {
    uint32_t args[4] = {0, 0, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_LIST, args, 0, 0, list, max * (uint32_t)sizeof *list, &rep);
    return st == FND_OK ? (int32_t)(rep.len / sizeof *list) : st;
}

static inline fnd_status guis_watch(fnd_handle h, uint32_t on) {
    uint32_t args[4] = {on, 0, 0, 0};
    return fnd_call(h, GUIS_WATCH, args, 0, 0, 0, 0, 0);
}

static inline fnd_status guis_activate(fnd_handle h, uint32_t id) {
    uint32_t args[4] = {id, 0, 0, 0};
    return fnd_call(h, GUIS_ACTIVATE, args, 0, 0, 0, 0, 0);
}

static inline fnd_status guis_destroy(fnd_handle h, uint32_t id) {
    uint32_t args[4] = {id, 0, 0, 0};
    return fnd_call(h, GUIS_DESTROY, args, 0, 0, 0, 0, 0);
}

static inline fnd_status guis_move(fnd_handle h, uint32_t id, int32_t x, int32_t y) {
    uint32_t args[4] = {id, (uint32_t)x, (uint32_t)y, 0};
    return fnd_call(h, GUIS_MOVE, args, 0, 0, 0, 0, 0);
}

/* Width, line height and ascent in pixels of UTF-8 text in a font (0: the Unifont, 1..4: /etc/gui.conf; BAD_ARG
 * for a font that is not loaded). Any of the outputs may be 0. Text drawn in a font sets gui_cmd.reserved0 to
 * its id (the commands libgui records leave it 0). */
static inline fnd_status guis_text_metrics(fnd_handle h, uint32_t font, const char *text, uint32_t *width,
                                           uint32_t *line, uint32_t *ascent) {
    uint32_t args[4] = {font, 0, 0, 0}, n = 0;
    while (text[n]) ++n;
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_TEXT_METRICS, args, text, n, 0, 0, &rep);
    if (st == FND_OK) {
        if (width) *width = rep.a0;
        if (line) *line = rep.a1;
        if (ascent) *ascent = rep.a2;
    }
    return st;
}

/* Makes the widgets of c lay out and draw in a font of the server: id is a font number of /etc/gui.conf or
 * GUIS_FONT_UI. Without a TrueType font the server answers the Unifont and c stays as it is. Call it after
 * gui_init (and before the first frame). */
static inline fnd_status guis_use_font(fnd_handle h, gui_ctx *c, uint32_t id) {
    uint32_t args[4] = {id, 0, 0, 0};
    uint8_t adv[256];
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_FONT_INFO, args, 0, 0, adv, sizeof adv, &rep);
    if (st != FND_OK) return st;
    if (rep.len != sizeof adv) return FND_E_IO;
    if (rep.a0) gui_set_font(c, (int32_t)rep.a0, (int32_t)rep.a1, (int32_t)rep.a2, (int32_t)rep.a3, adv);
    return FND_OK;
}

/* timeout: 0 polls (FND_E_WOULD_BLOCK when empty), FND_FOREVER waits. */
static inline fnd_status guis_next_event(fnd_handle h, uint32_t timeout, guis_event *ev) {
    uint32_t args[4] = {timeout, 0, 0, 0};
    guis_event got;
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_NEXT_EVENT, args, 0, 0, &got, sizeof got, &rep);
    if (st == FND_OK) {
        if (rep.len != sizeof got) return FND_E_IO;
        *ev = got;
    }
    return st;
}

/* Folds a mouse event for the window into the libgui input; call guis_input_frame_done after the frame
 * that consumed it (pressed/released last for one frame). */
static inline void guis_input_apply(gui_input *in, const guis_event *ev) {
    if (ev->type != GUIS_EV_MOUSE_MOVE && ev->type != GUIS_EV_MOUSE_DOWN && ev->type != GUIS_EV_MOUSE_UP) return;
    in->mx = (int16_t)ev->x;
    in->my = (int16_t)ev->y;
    if (ev->type == GUIS_EV_MOUSE_DOWN) in->down |= GUI_BUTTON_LEFT, in->pressed |= GUI_BUTTON_LEFT;
    if (ev->type == GUIS_EV_MOUSE_UP) in->down &= (uint8_t)~GUI_BUTTON_LEFT, in->released |= GUI_BUTTON_LEFT;
}

static inline void guis_input_frame_done(gui_input *in) { in->pressed = in->released = 0; }

/* Sends the commands of the last gui_end that touch `clip` (window coordinates) to the window, in
 * messages of at most 4096 bytes; the first clears the clip with the theme background. A command that
 * is partly outside the clip is sent whole (the server clips). noinline: the message buffer is 4 KiB. */
__attribute__((noinline)) static fnd_status guis_present(fnd_handle h, uint32_t id, const gui_ctx *c,
                                                         const gui_rect *clip) {
    uint8_t msg[FND_IPC_MAX_DATA];
    const uint32_t header = sizeof(guis_exec_header);
    uint32_t i = 0, first = 1;
    do {
        uint32_t nc = 0, nt = 0;
        uint8_t *cmds = msg + header;
        char *text = 0;
        /* Count how many commands fit: each command is 16 bytes plus its text. */
        uint32_t used = header, j = i;
        for (; j < c->ncmd; ++j) {
            const gui_cmd *m = &c->cmds[j];
            gui_rect r = {m->x, m->y, m->w, m->h};
            if (r.x >= clip->x + clip->w || r.y >= clip->y + clip->h || r.x + r.w <= clip->x || r.y + r.h <= clip->y)
                continue;
            if (used + sizeof(gui_cmd) + m->text_len > sizeof msg) break;
            used += (uint32_t)sizeof(gui_cmd) + m->text_len;
            ++nc;
            nt += m->text_len;
        }
        text = (char *)(cmds + nc * sizeof(gui_cmd));
        uint32_t ci = 0, ti = 0;
        for (uint32_t k = i; k < j; ++k) {
            const gui_cmd *m = &c->cmds[k];
            gui_rect r = {m->x, m->y, m->w, m->h};
            if (r.x >= clip->x + clip->w || r.y >= clip->y + clip->h || r.x + r.w <= clip->x || r.y + r.h <= clip->y)
                continue;
            gui_cmd out = *m;
            out.text_off = (uint16_t)ti;
            const uint8_t *src = (const uint8_t *)&out;
            for (uint32_t b = 0; b < sizeof out; ++b) cmds[ci * sizeof out + b] = src[b];
            for (uint32_t b = 0; b < m->text_len; ++b) text[ti + b] = c->text[m->text_off + b];
            ti += m->text_len;
            ++ci;
        }
        guis_exec_header hd = {(uint16_t)nc, (uint16_t)nt};
        for (uint32_t b = 0; b < header; ++b) msg[b] = ((uint8_t *)&hd)[b]; /* native layout on both sides */
        uint32_t args[4] = {id, ((uint32_t)(uint16_t)clip->x << 16) | (uint16_t)clip->y,
                            ((uint32_t)(uint16_t)clip->w << 16) | (uint16_t)clip->h,
                            (first ? GUIS_EXEC_CLEAR : 0u) | ((uint32_t)c->theme.bg << 8)};
        fnd_status st = fnd_call(h, GUIS_EXEC, args, msg, header + nc * (uint32_t)sizeof(gui_cmd) + nt, 0, 0, 0);
        if (st != FND_OK) return st;
        first = 0;
        i = j;
    } while (i < c->ncmd);
    return FND_OK;
}
#endif
