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
#define GUIS_CREATE 0x8010u  /* a0 x, a1 y (client area on screen), a2 w, a3 h, data = title (<= 31 bytes); a0 = id */
#define GUIS_DESTROY 0x8011u /* a0 = id */
#define GUIS_EXEC 0x8012u    /* a0 = id, a1 = x << 16 | y, a2 = w << 16 | h (clip, window coordinates),
                              * a3 = flags | bg << 8; data = guis_exec_header + commands + text */
#define GUIS_MOVE 0x8013u    /* a0 = id, a1 = x, a2 = y (i32, the client area on screen) */
#define GUIS_NEXT_EVENT 0x8020u /* a0 = 0 poll (WOULD_BLOCK when empty) or FND_FOREVER (wait); data = guis_event */

#define GUIS_EXEC_CLEAR 1u /* fill the clip with bg before running the commands */

/* guis_event.type */
#define GUIS_EV_MOUSE_MOVE 1u /* x, y in the window; a = buttons down */
#define GUIS_EV_MOUSE_DOWN 2u /* x, y; a = button (0 left) */
#define GUIS_EV_MOUSE_UP 3u
#define GUIS_EV_KEY_DOWN 4u   /* a = HID keyboard usage */
#define GUIS_EV_KEY_UP 5u
#define GUIS_EV_CLOSE 6u     /* the close box was clicked; the client decides (usually destroys) */
#define GUIS_EV_FOCUS 7u     /* a = 1 gained, 0 lost */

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

static inline fnd_status guis_create(fnd_handle h, int32_t x, int32_t y, int32_t w, int32_t hgt, const char *title,
                                     uint32_t *id) {
    uint32_t args[4] = {(uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)hgt}, n = 0;
    while (title[n]) ++n;
    fnd_msg rep;
    fnd_status st = fnd_call(h, GUIS_CREATE, args, title, n, 0, 0, &rep);
    if (st == FND_OK) *id = rep.a0;
    return st;
}

static inline fnd_status guis_destroy(fnd_handle h, uint32_t id) {
    uint32_t args[4] = {id, 0, 0, 0};
    return fnd_call(h, GUIS_DESTROY, args, 0, 0, 0, 0, 0);
}

static inline fnd_status guis_move(fnd_handle h, uint32_t id, int32_t x, int32_t y) {
    uint32_t args[4] = {id, (uint32_t)x, (uint32_t)y, 0};
    return fnd_call(h, GUIS_MOVE, args, 0, 0, 0, 0, 0);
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
