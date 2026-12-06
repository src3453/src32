/* The display server "gui" (doc/spec_Foundation_gui.md §5).
 *
 * It registers as "gui". The first window opens /dev/fb0 (INDEX8 640x480, which hides the console) and
 * /dev/sgc (INDEX8 surfaces) and grabs /dev/input; the last one gives all of them back. Every window owns an
 * INDEX8 surface in the SGC window pool (VRAM): its decoration and its client area. Clients send the
 * commands libgui recorded (GUIS_EXEC); the server turns them into SGC commands that draw into the window's
 * surface, so the CPU never touches a pixel. The screen is composed straight from the surfaces: the desktop
 * color, then every window bottom to top, each as one DMAC copy (FB_BLIT POOL) of its visible part. The
 * cursor and the drag outline are drawn over the composed region. The server polls the input state every
 * tick while a session is open (the loop's receive timeout is one tick). */
#include <foundation/fb.h>
#include <foundation/fnd.h>
#include <foundation/guisrv.h>
#include <foundation/input.h>
#include <foundation/libgui.h>
#include <foundation/sgc.h>
#include <foundation/sys.h>
#include "font.h"

#define SW 640
#define SH 480
#define TITLE_H 18
#define MAX_WINDOWS 16u
#define MAX_CLIENTS 8u
#define EVENTS 32u
#define LOOKUP_BADGE 0x80000000u
#define STRIP_BYTES 4000u
#define NO_KEY 0xFFu /* a color index nothing uses: transparent in overlays */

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
    uint32_t vofs;      /* VRAM offset of the surface in the SGC window pool */
    int32_t bw, bh;     /* surface size: the outer rectangle (decoration included) */
    int32_t ox, oy;     /* the client area's origin in the surface */
    char title[32];
};

static struct client clients[MAX_CLIENTS];
static struct window wins[MAX_WINDOWS];
static uint8_t zorder[MAX_WINDOWS]; /* indices into wins[], bottom first */
static uint32_t nz, next_id, next_badge;
static uint32_t focus_id;
static fnd_handle fbh, inh, sgch;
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

/* ---- SGC drawing into window surfaces ---- */

static uint32_t sg_words[FND_SGC_FIFO_WORDS];
static uint32_t sg_n, sg_color;
#define SG_NO_COLOR 0xFFFFFFFFu

/* fnd_sgc_submit stops short when the FIFO holds the start of a command, so go on until every word is in. */
static void sg_flush(void) {
    uint32_t total = 0, stalls = 0;
    while (total < sg_n) {
        uint32_t done = 0;
        fnd_status st = fnd_sgc_submit(sgch, sg_words + total, sg_n - total, &done);
        if (!done) {
            /* The FIFO drains once per VDP frame; a full one must be waited out, not dropped (windows lost
             * widgets). Any other error, or a FIFO that never drains, gives the words up. */
            if (st != FND_E_WOULD_BLOCK || ++stalls > 200u) break;
            fnd_sys_sleep(1);
            continue;
        }
        stalls = 0;
        total += done;
    }
    sg_n = 0;
}

/* Makes room for a whole command (at most 6 words with its SET_COLOR) so none is cut between submissions. */
static void sg_reserve(uint32_t words) {
    if (sg_n + words > FND_SGC_FIFO_WORDS) sg_flush();
}

static void sg_put(uint32_t word) { sg_words[sg_n++] = word; }

static void sg_set_color(uint32_t color) {
    if (color == sg_color) return;
    sg_put(FND_SGC_OP_SET_COLOR | (color & 0xFFu));
    sg_color = color;
}

/* A filled rectangle in surface coordinates; the SGC clips it. */
static void sg_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    sg_reserve(6);
    sg_set_color(color);
    sg_put(FND_SGC_OP_RECT);
    sg_put((uint32_t)x & 0xFFFFu);
    sg_put((uint32_t)y & 0xFFFFu);
    sg_put((uint32_t)(x + w) & 0xFFFFu);
    sg_put((uint32_t)(y + h) & 0xFFFFu);
}

static uint32_t utf8_next(const char **ps) {
    const uint8_t *s = (const uint8_t *)*ps;
    uint32_t cp = s[0];
    int32_t n = 0;
    if (cp < 0x80) n = 1;
    else if ((cp & 0xE0) == 0xC0) { cp &= 0x1F; n = 2; }
    else if ((cp & 0xF0) == 0xE0) { cp &= 0x0F; n = 3; }
    else if ((cp & 0xF8) == 0xF0) { cp &= 0x07; n = 4; }
    else { *ps += 1; return 0xFFFD; }
    for (int32_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *ps += i; return 0xFFFD; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *ps += n;
    return cp;
}

/* ---- TrueType text: SGC BLIT of cached glyph alphas (font.h) ---- */

#define RAMP_LEVELS 8u
#define RAMP_FIRST 16u
#define RAMP_MAX 30u
static int fonts_loaded;
/* Reads /etc/gui.conf once, at the first need (the file system is up by then). The glyph atlas it sizes is
 * kept out of the window pool allocator. */
static void ensure_fonts(void) {
    if (fonts_loaded) return;
    fonts_loaded = 1;
    font_init();
}
static struct { uint8_t fg, bg; } ramps[RAMP_MAX];
static uint32_t ramp_n, ramp_next;

/* The CLUT index where a RAMP_LEVELS-step ramp from bg to fg starts. A color outside the GUIS_PAL_* palette
 * (no known RGB) gets no ramp: *levels is 1 and the glyph is a plain mask of fg. Ramps are made when first
 * needed; with more than RAMP_MAX color pairs the oldest ramp is rewritten. */
static uint32_t ramp_get(uint32_t fg, uint32_t bg, uint32_t *levels) {
    if (fg >= sizeof palette / 3u || bg >= sizeof palette / 3u || !fbh) {
        *levels = 1;
        return fg;
    }
    *levels = RAMP_LEVELS;
    for (uint32_t i = 0; i < ramp_n; ++i)
        if (ramps[i].fg == fg && ramps[i].bg == bg) return RAMP_FIRST + i * RAMP_LEVELS;
    uint32_t slot = ramp_n < RAMP_MAX ? ramp_n++ : ramp_next++ % RAMP_MAX;
    ramps[slot].fg = (uint8_t)fg;
    ramps[slot].bg = (uint8_t)bg;
    uint8_t rgb[RAMP_LEVELS * 3];
    for (uint32_t k = 0; k < RAMP_LEVELS; ++k)
        for (uint32_t c = 0; c < 3u; ++c) {
            uint32_t a = palette[bg * 3u + c], b = palette[fg * 3u + c];
            rgb[k * 3u + c] = (uint8_t)((a * (RAMP_LEVELS - 1u - k) + b * (k + 1u)) / RAMP_LEVELS);
        }
    sg_flush();
    fnd_fb_clut_write(fbh, RAMP_FIRST + slot * RAMP_LEVELS, RAMP_LEVELS, rgb);
    return RAMP_FIRST + slot * RAMP_LEVELS;
}

/* Text at (x, y) (the top of the line) in TrueType font `font`; bg is the color the text lies on. */
static void sg_text_ttf(uint32_t font, const char *s, uint32_t len, int32_t x, int32_t y, uint32_t color,
                        uint32_t bg, rect clip) {
    const char *end = s + len;
    uint32_t levels, base = ramp_get(color, bg, &levels);
    while (s < end) {
        uint32_t cp = utf8_next(&s);
        font_glyph g;
        if (cp > 0xFFFFu) cp = 0xFFFD;
        if (cp <= 0x20u) {
            x += font_advance(font, cp);
            continue;
        }
        if (!font_glyph_get(font, cp, &g)) return;
        if (g.w && x + g.xoff < clip.x + clip.w && x + g.xoff + g.w > clip.x) {
            sg_reserve(7);
            sg_set_color(base);
            sg_put(FND_SGC_OP_BLIT | (levels << 16));
            sg_put(g.src);
            sg_put((uint32_t)g.h << 16 | g.w);
            sg_put(g.stride);
            sg_put((uint32_t)(x + g.xoff) & 0xFFFFu);
            sg_put((uint32_t)(y + g.yoff) & 0xFFFFu);
        }
        x += g.adv;
    }
}

/* Text at (x, y) with the SGC's Unifont: 8 pixels per cell, two cells for code points from U+0800 on (as
 * libgui's gui_text_width counts them). Glyphs outside [clip.x, clip.x + clip.w) are not sent. */
static void sg_text(const char *s, uint32_t len, int32_t x, int32_t y, uint32_t color, rect clip) {
    const char *end = s + len;
    while (s < end) {
        uint32_t cp = utf8_next(&s);
        int32_t cells = cp < 0x800 ? 1 : 2;
        if (cp > 0xFFFFu) cp = 0xFFFD;
        if (cp > 0x20 && x < clip.x + clip.w && x + cells * 8 > clip.x) {
            sg_reserve(5);
            sg_set_color(color);
            sg_put(FND_SGC_OP_GLYPH);
            sg_put(cp);
            sg_put((uint32_t)x & 0xFFFFu);
            sg_put((uint32_t)y & 0xFFFFu);
        }
        x += cells * 8;
    }
}

/* Points the SGC at the window's surface with a clip in surface coordinates. */
static void sg_target(const struct window *w, rect clip) {
    sg_flush();
    fnd_sgc_set_target(sgch, w->vofs, (uint32_t)w->bw, (uint32_t)w->bh, 0);
    fnd_sgc_set_clip(sgch, (uint32_t)clip.x, (uint32_t)clip.y, (uint32_t)(clip.x + clip.w), (uint32_t)(clip.y + clip.h));
    sg_color = SG_NO_COLOR;
}

static rect surface_rect(const struct window *w) {
    rect r = {0, 0, w->bw, w->bh};
    return r;
}

static uint32_t title_color(const struct window *w) {
    return w->id == focus_id ? GUIS_PAL_TITLE : GUIS_PAL_TITLE_OFF;
}

/* The title bar (background, title, close box) in surface coordinates; the clip is the title bar. */
static void draw_title(const struct window *w) {
    if (w->flags & GUIS_WF_BARE) return;
    rect bar = {1, 1, w->w, TITLE_H};
    uint32_t n = 0;
    while (w->title[n] && n < 31u) ++n;
    sg_target(w, bar);
    sg_rect(bar.x, bar.y, bar.w, bar.h, title_color(w));
    uint32_t font = font_ui();
    int32_t ascent = 0, line = font ? font_metrics(font, &ascent) : 0;
    int32_t ty = line && line < TITLE_H ? bar.y + (TITLE_H - line) / 2 : bar.y + 1;
    if (line) sg_text_ttf(font, w->title, n, bar.x + 4, ty, GUIS_PAL_WHITE, title_color(w), bar);
    else sg_text(w->title, n, bar.x + 4, bar.y + 1, GUIS_PAL_WHITE, bar);
    sg_rect(bar.x + w->w - 16, bar.y + 1, 16, 16, GUIS_PAL_FACE);
    if (line) sg_text_ttf(font, "x", 1, bar.x + w->w - 12, ty, GUIS_PAL_BLACK, GUIS_PAL_FACE, bar);
    else sg_text("x", 1, bar.x + w->w - 12, bar.y + 1, GUIS_PAL_BLACK, bar);
    sg_flush();
}

/* The whole surface: face color, frame, title bar. The client area starts as the face color. */
static void draw_decoration(const struct window *w) {
    rect all = surface_rect(w);
    sg_target(w, all);
    sg_rect(0, 0, w->bw, w->bh, GUIS_PAL_FACE);
    if (!(w->flags & GUIS_WF_BARE)) {
        sg_rect(0, 0, w->bw, 1, GUIS_PAL_BLACK);
        sg_rect(0, w->bh - 1, w->bw, 1, GUIS_PAL_BLACK);
        sg_rect(0, 0, 1, w->bh, GUIS_PAL_BLACK);
        sg_rect(w->bw - 1, 0, 1, w->bh, GUIS_PAL_BLACK);
    }
    sg_flush();
    draw_title(w);
}

/* ---- the window pool in VRAM ---- */

/* First fit over the surfaces in use; returns 0 when nothing fits. */
static uint32_t pool_alloc(uint32_t bytes) {
    bytes = (bytes + 3u) & ~3u;
    uint32_t start = FND_SGC_TARGET_POOL;
    for (;;) {
        uint32_t moved = 0;
        for (uint32_t i = 0; i < MAX_WINDOWS; ++i) {
            if (!wins[i].id) continue;
            uint32_t a = wins[i].vofs, b = a + (((uint32_t)(wins[i].bw * wins[i].bh) + 3u) & ~3u);
            if (start < b && a < start + bytes) { start = b; moved = 1; }
        }
        if (!moved) break;
    }
    return start + bytes <= FND_SGC_TARGET_POOL_END - font_atlas_bytes() ? start : 0;
}

/* ---- composition ---- */

static void blit_fill(rect r, uint32_t color) {
    fnd_fb_blit b = {FND_FB_BLIT_FILL, 0, FND_FB_ROP_COPY, color, 0, r.x, r.y, r.w, r.h, 0, 0};
    fnd_fb_blit_op(fbh, &b, 0, 0);
}

static int covers(rect o, rect r) {
    return o.x <= r.x && o.y <= r.y && o.x + o.w >= r.x + r.w && o.y + o.h >= r.y + r.h;
}

/* Puts the screen rectangle r together from the window surfaces. A window that covers all of r hides
 * everything below it, so composition starts there and the screen never shows the desktop color
 * through it. */
static void compose(rect r) {
    r = clip_screen(r);
    if (!r.w || !r.h || !session) return;
    uint32_t first = 0;
    int hidden = 0;
    for (uint32_t i = nz; i-- > 0;) {
        if (covers(outer(&wins[zorder[i]]), r)) { first = i; hidden = 1; break; }
    }
    if (!hidden) blit_fill(r, GUIS_PAL_DESKTOP);
    for (uint32_t i = first; i < nz; ++i) {
        const struct window *w = &wins[zorder[i]];
        rect o = outer(w);
        int32_t x0 = imax(o.x, r.x), y0 = imax(o.y, r.y);
        int32_t x1 = imin(o.x + o.w, r.x + r.w), y1 = imin(o.y + o.h, r.y + r.h);
        if (x1 <= x0 || y1 <= y0) continue;
        fnd_fb_blit b = {FND_FB_BLIT_POOL, 0, FND_FB_ROP_COPY, w->vofs + (uint32_t)(y0 - o.y) * (uint32_t)w->bw + (uint32_t)(x0 - o.x), 0,
                         x0, y0, x1 - x0, y1 - y0, w->bw, 0};
        fnd_fb_blit_op(fbh, &b, 0, 0);
    }
}

/* Overlays (cursor, drag outline) are drawn with DATA blits of the part inside r; NO_KEY pixels are skipped. */
static void overlay_data(rect part, const uint8_t *pixels) {
    fnd_fb_blit b = {FND_FB_BLIT_DATA, FND_FB_BLIT_KEY, FND_FB_ROP_COPY, 0, NO_KEY, part.x, part.y, part.w, part.h, 0, 0};
    fnd_fb_blit_op(fbh, &b, pixels, 0);
}

static rect intersect(rect a, rect b) {
    int32_t x0 = imax(a.x, b.x), y0 = imax(a.y, b.y), x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
    rect o = {x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
    return o;
}

/* The drag outline is a 2 pixel black/white dotted frame around the would-be outer rectangle. */
static rect outline_rect(void);
static void overlay_outline(rect r) {
    if (!outline_on) return;
    rect o = outline_rect();
    rect edges[4] = {{o.x, o.y, o.w, 2}, {o.x, o.y + o.h - 2, o.w, 2}, {o.x, o.y + 2, 2, o.h - 4}, {o.x + o.w - 2, o.y + 2, 2, o.h - 4}};
    for (uint32_t e = 0; e < 4; ++e) {
        rect part = intersect(clip_screen(edges[e]), r);
        if (!part.w || !part.h || (uint32_t)(part.w * part.h) > STRIP_BYTES) continue;
        for (int32_t j = 0; j < part.h; ++j)
            for (int32_t i = 0; i < part.w; ++i)
                strip[j * part.w + i] = ((part.x + i + part.y + j) & 1) ? GUIS_PAL_WHITE : GUIS_PAL_BLACK;
        overlay_data(part, strip);
    }
}

static void overlay_cursor(rect r) {
    rect part = intersect(clip_screen((rect){mx, my, 12, 16}), r);
    if (!part.w || !part.h) return;
    for (int32_t j = 0; j < part.h; ++j)
        for (int32_t i = 0; i < part.w; ++i) {
            char c = cursor_shape[part.y + j - my][part.x + i - mx];
            strip[j * part.w + i] = c == 'X' ? GUIS_PAL_BLACK : c == '.' ? GUIS_PAL_WHITE : NO_KEY;
        }
    overlay_data(part, strip);
}

static void overlays(rect r) {
    r = clip_screen(r);
    if (!r.w || !r.h || !session) return;
    overlay_outline(r);
    overlay_cursor(r);
}

static void redraw(rect r) {
    compose(r);
    overlays(r);
}

static void redraw_outline_edges(rect o) {
    rect top = {o.x, o.y, o.w, 2}, bottom = {o.x, o.y + o.h - 2, o.w, 2};
    rect left = {o.x, o.y + 2, 2, o.h - 4}, right = {o.x + o.w - 2, o.y + 2, 2, o.h - 4};
    redraw(top);
    redraw(bottom);
    redraw(left);
    redraw(right);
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

static void ensure_fonts(void);
static fnd_status session_start(void) {
    if (session) return FND_OK;
    fbh = open_dev("dev.fb0", FND_OPEN_READ | FND_OPEN_WRITE);
    if (!fbh) return FND_E_NO_MEDIA;
    sgch = open_dev("dev.sgc", FND_OPEN_READ | FND_OPEN_WRITE);
    inh = open_dev("dev.input", FND_OPEN_READ);
    if (!sgch || fnd_sgc_set_format(sgch, 1) != FND_OK || fnd_fb_set_format(fbh, FND_FB_INDEX8_640) != FND_OK ||
        fnd_fb_clut_write(fbh, 0, 10, palette) != FND_OK) {
        fnd_close(fbh);
        if (sgch) fnd_close(sgch);
        if (inh) fnd_close(inh);
        fbh = inh = sgch = 0;
        return FND_E_NO_MEDIA;
    }
    sg_n = 0;
    ensure_fonts();
    ramp_n = 0;
    font_session_begin(sgch);
    if (inh) fnd_input_grab(inh, 1);
    session = 1;
    rect all = {0, 0, SW, SH};
    redraw(all);
    return FND_OK;
}

static void session_end(void) {
    if (!session) return;
    session = 0;
    font_session_end();
    if (inh) fnd_close(inh); /* closing releases the grab */
    fnd_close(fbh); /* restores the console */
    fnd_close(sgch); /* resets the SGC */
    fbh = inh = sgch = 0;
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
        draw_title(old);
        rect bar = {old->x - 1, old->y - 1 - TITLE_H, old->w + 2, TITLE_H + 2};
        redraw(bar);
    }
    if (now) {
        push_event(now->client, GUIS_EV_FOCUS, now->id, 0, 0, 1);
        draw_title(now);
        rect bar = {now->x - 1, now->y - 1 - TITLE_H, now->w + 2, TITLE_H + 2};
        redraw(bar);
    }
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
    w->id = 0;
    w->vofs = 0;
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
    redraw(before);
    redraw(after);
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
            redraw_outline_edges(old); /* erases it, except where the new outline lies */
            redraw_outline_edges(outline_rect());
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
        redraw_outline_edges(outline_rect());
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
        redraw_outline_edges(o); /* the outline is gone from the output; the old contents show */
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
        redraw(old);
        overlays(now);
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
    int bare = (flags & GUIS_WF_BARE) != 0;
    int32_t bw = bare ? w : w + 2, bh = bare ? h : h + 2 + TITLE_H;
    uint32_t vofs = pool_alloc((uint32_t)(bw * bh));
    if (!vofs) {
        if (!nz) session_end();
        return FND_E_NO_MEMORY;
    }
    next_id = next_id >= 0x7FFFFFFFu ? 1u : next_id + 1u;
    win->id = next_id;
    win->client = client;
    win->flags = flags;
    win->x = (int32_t)m->a0;
    win->y = (int32_t)m->a1;
    win->w = w;
    win->h = h;
    win->vofs = vofs;
    win->bw = bw;
    win->bh = bh;
    win->ox = bare ? 0 : 1;
    win->oy = bare ? 0 : 1 + TITLE_H;
    for (uint32_t i = 0; i < r->total; ++i) win->title[i] = (char)data[i];
    win->title[r->total] = 0;
    insert_z((uint32_t)(win - wins));
    rect o = outer(win);
    draw_decoration(win);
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
    rect sclip = {x0 + w->ox, y0 + w->oy, x1 - x0, y1 - y0}; /* in surface coordinates */
    sg_target(w, sclip);
    if (m->a3 & GUIS_EXEC_CLEAR) sg_rect(sclip.x, sclip.y, sclip.w, sclip.h, (uint32_t)(m->a3 >> 8) & 0xFFu);
    for (uint32_t i = 0; i < ncmd; ++i) {
        const gui_cmd *c = &cmds[i];
        int32_t cx = c->x + w->ox, cy = c->y + w->oy;
        if (c->op == GUI_OP_RECT) {
            sg_rect(cx, cy, c->w, c->h, c->color);
        } else if (c->op == GUI_OP_FRAME && c->w > 0 && c->h > 0) {
            sg_rect(cx, cy, c->w, 1, c->color);
            sg_rect(cx, cy + c->h - 1, c->w, 1, c->color);
            sg_rect(cx, cy, 1, c->h, c->color);
            sg_rect(cx + c->w - 1, cy, 1, c->h, c->color);
        } else if (c->op == GUI_OP_TEXT && c->reserved0 && font_metrics(c->reserved0, 0)) {
            uint32_t bg = (m->a3 & GUIS_EXEC_CLEAR) ? (uint32_t)(m->a3 >> 8) & 0xFFu : GUIS_PAL_FACE;
            for (uint32_t k = i; k-- > 0;) /* the topmost earlier rectangle that holds the text's origin */
                if (cmds[k].op == GUI_OP_RECT && c->x >= cmds[k].x && c->y >= cmds[k].y &&
                    c->x < cmds[k].x + cmds[k].w && c->y < cmds[k].y + cmds[k].h) {
                    bg = cmds[k].color;
                    break;
                }
            sg_text_ttf(c->reserved0, text + c->text_off, c->text_len, cx, cy, c->color, bg, sclip);
        } else if (c->op == GUI_OP_TEXT) {
            sg_text(text + c->text_off, c->text_len, cx, cy, c->color, sclip);
        }
    }
    sg_flush();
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
    case GUIS_TEXT_METRICS: {
        /* a0 = font (0: the Unifont), data = UTF-8 text. Reply a0 = width, a1 = line height, a2 = ascent. */
        ensure_fonts();
        uint32_t font = m->a0, width = 0;
        int32_t ascent = 14, line = 16;
        if (font) {
            line = font_metrics(font, &ascent);
            if (!line) { *result = FND_E_BAD_ARG; return 0; }
        }
        data[r->total < sizeof data ? r->total : sizeof data - 1u] = 0;
        for (const char *p = (const char *)data; *p;) {
            uint32_t cp = utf8_next(&p);
            width += font ? (uint32_t)font_advance(font, cp > 0xFFFFu ? 0xFFFDu : cp) : (cp < 0x800 ? 8u : 16u);
        }
        fnd_msg msg = {FND_OK, 0, width, (uint32_t)line, (uint32_t)ascent, 0, 0, 0};
        fnd_sys_ipc_reply(r->token, &msg);
        return 1;
    }
    case GUIS_FONT_INFO: {
        /* a0 = font id, or GUIS_FONT_UI for the desktop's font. Reply a0 = the id (0: the Unifont), a1 = line
         * height, a2 = ascent, a3 = the advance of the code points above U+00FF, data = the advance of U+0000..U+00FF. */
        ensure_fonts();
        uint32_t font = m->a0 == GUIS_FONT_UI ? font_ui() : m->a0;
        int32_t ascent = 14, line = 16, wide = 16;
        if (font) {
            line = font_metrics(font, &ascent);
            if (!line) { *result = FND_E_BAD_ARG; return 0; }
            wide = font_px(font);
        }
        uint8_t adv[256];
        for (uint32_t cp = 0; cp < 256u; ++cp) {
            int32_t a = font ? (cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u) ? 0 : font_advance(font, cp)) : 8;
            adv[cp] = (uint8_t)(a > 255 ? 255 : a < 0 ? 0 : a);
        }
        fnd_msg msg = {FND_OK, 0, font, (uint32_t)line, (uint32_t)ascent, (uint32_t)wide, (uint32_t)(uintptr_t)adv, sizeof adv};
        fnd_sys_ipc_reply(r->token, &msg);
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
