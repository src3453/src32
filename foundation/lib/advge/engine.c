/* The advge engine (doc/spec_Foundation_advge.md §6-§8): a full-screen session of the script core.
 *
 * Two planes, one CLUT:
 *  - the scene on /dev/fb0 (INDEX8 640x480): the background and the sprites. Images are uploaded once into
 *    the SGC window pool (VRAM) and composed by FB_BLIT POOL (the DMAC; sprites with the color key 0).
 *  - the UI on the SGC drawing plane (INDEX8 640x480, index 0 transparent, over the bitmap): libgui records
 *    the message window, choices and menus; the damaged rectangles are cleared and redrawn by SGC RECT and
 *    GLYPH commands (Unifont with the Japanese glyphs of the ROM).
 * Music is a child process, `/bin/sgubplay.wax -b FILE`: it keeps its own frame clock, so loading images
 * and fades do not disturb it, and it holds /dev/sgu, which silences both SGUs when it ends.
 * No static state (a WAL cannot have any): everything lives in struct game on the heap. */
#include <foundation/fnd.h>
#include <foundation/sys.h>
#include <foundation/fb.h>
#include <foundation/sgc.h>
#include <foundation/input.h>
#include <foundation/libgui.h>
#include <foundation/libadvge.h>

#define SW 640
#define SH 480
#define POOL_SLOTS 24
#define MAX_SPRITES 8
#define MAX_LINES 20
#define LINE_BYTES 160
#define MAX_ITEMS 8
#define ITEM_BYTES 96
#define SAVE_SLOTS 6
#define SAVE_BYTES 49152
#define SNIPPET 64
#define TEXT_SPEED 2   /* characters per frame */
#define FADE_STEPS 12
#define PLAYER "/bin/sgubplay.wax"
#define SGUB_MAGIC 0x53475542u /* "SGUB" */

/* The ADV message window, its name box and text; the NVL page. */
#define WIN_X 20
#define WIN_Y 340
#define WIN_W 600
#define WIN_H 124
#define TEXT_X 36
#define TEXT_Y 352
#define LINE_H 22
#define ADV_LINES 5
#define NVL_X 20
#define NVL_Y 20
#define NVL_W 600
#define NVL_H 440
#define NVL_TEXT_X 40
#define NVL_TEXT_Y 34
#define NVL_LINES 19

/* HID usages */
#define K_ENTER 0x28u
#define K_ESC 0x29u
#define K_SPACE 0x2Cu
#define K_DOWN 0x51u
#define K_UP 0x52u
#define K_KP_ENTER 0x58u
#define K_LCTRL 0xE0u
#define K_RCTRL 0xE4u

#define IMG_MAGIC 0x41494D31u /* "AIM1" */
#define GAME_SAVE_MAGIC 0x41445647u /* "ADVG" */

/* run results */
#define R_OK 0
#define R_TITLE 1  /* back to the title menu */
#define R_QUIT 2   /* leave the game */
#define R_LOADED 3 /* a save was loaded: run the VM again */

typedef struct pool_slot {
    int32_t image;
    uint32_t ofs, size, used;
} pool_slot;

typedef struct sprite {
    int32_t tag, image, pos;
    int32_t x, y;
} sprite;

typedef struct line {
    int32_t x, y, color, chars;
    char text[LINE_BYTES];
} line;

typedef struct list {
    int32_t n, sel, kind; /* kind 0: choices, 1: a framed menu with a title */
    char title[ITEM_BYTES];
    char item[MAX_ITEMS > ADV_MAX_CHOICES ? MAX_ITEMS : ADV_MAX_CHOICES][ITEM_BYTES];
} list;

typedef struct act {
    int32_t advance, up, down, menu, skip, click, moved;
} act;

typedef struct game {
    adv_script sc;
    adv_vm vm;
    gui_ctx ui;
    gui_input gin;
    char dir[160];
    fnd_handle fb, sgc, in;
    uint32_t vsync, frame;
    fnd_input_state st;
    int32_t mx, my, mouse_seen, cursor_x, cursor_y, cursor_on;
    /* images */
    int16_t iw[ADV_MAX_IMAGES], ih[ADV_MAX_IMAGES];
    uint8_t iflags[ADV_MAX_IMAGES], iknown[ADV_MAX_IMAGES];
    pool_slot pool[POOL_SLOTS];
    int32_t npool;
    uint32_t clock;
    /* the scene */
    int32_t bg, nspr;
    sprite spr[MAX_SPRITES];
    /* the UI */
    int32_t window_on, mode, nline, reveal_from, reveal, reveal_total, blink;
    line lines[MAX_LINES];
    char name[ITEM_BYTES];
    int32_t name_color;
    list choices, menu;
    int32_t show_choices, show_menu;
    char notice[ITEM_BYTES];
    /* SGC commands */
    uint32_t sg[FND_SGC_FIFO_WORDS];
    uint32_t sgn, sgcolor;
    uint8_t clut[768];
    char snippet[SNIPPET];
    int32_t pc;
    int32_t music;       /* the script's current track (a string offset), -1 none */
    fnd_handle player;   /* the sgubplay process of the track, 0 none */
    adv_error *err;
    fnd_status fail; /* the first device or file error */
    uint8_t io[SAVE_BYTES];
} game;

/* ---- small helpers ---- */

static uint32_t slen(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void zero(void *p, uint32_t n) { __builtin_memset(p, 0, n); }

/* Copies s into out (cap bytes with the 0), never cutting a UTF-8 sequence. */
static uint32_t scopy(char *out, uint32_t cap, const char *s) {
    uint32_t n = slen(s);
    if (n > cap - 1) {
        n = cap - 1;
        while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    }
    for (uint32_t i = 0; i < n; i++) out[i] = s[i];
    out[n] = 0;
    return n;
}

static uint32_t sappend(char *out, uint32_t cap, const char *s) {
    uint32_t n = slen(out);
    return n + scopy(out + n, cap - n, s);
}

static void set_err(game *g, int32_t line, const char *a, const char *b) {
    adv_error *e = g->err;
    e->line = line;
    e->message[0] = 0;
    sappend(e->message, sizeof e->message, a);
    if (b) {
        sappend(e->message, sizeof e->message, ": ");
        sappend(e->message, sizeof e->message, b);
    }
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

static int32_t cp_width(uint32_t cp) { return cp < 0x800 ? 8 : 16; } /* as gui_text_width counts */

static int32_t imin(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t imax(int32_t a, int32_t b) { return a > b ? a : b; }

static gui_rect rect(int32_t x, int32_t y, int32_t w, int32_t h) {
    gui_rect r = {(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h};
    return r;
}

static gui_rect clip_rect(gui_rect a, gui_rect b) {
    int32_t x0 = imax(a.x, b.x), y0 = imax(a.y, b.y);
    int32_t x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
    return rect(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
}

static int32_t empty(gui_rect r) { return r.w <= 0 || r.h <= 0; }

static int32_t touch(gui_rect a, gui_rect b) { return !empty(clip_rect(a, b)); }

static int32_t inside(gui_rect r, int32_t x, int32_t y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void path_of(const game *g, const char *rel, char *out, uint32_t cap) {
    out[0] = 0;
    if (rel[0] != '/') scopy(out, cap, g->dir);
    sappend(out, cap, rel);
}

/* ---- the palette ---- */

/* CLUT 0..15: the UI (script `palette` and character colors override); 16..255 the fixed image palette. */
static void palette_init(game *g) {
    static const uint8_t ui[ADV_UI_COLORS * 3] = {
        0, 0, 0,          /* 0 clear (black on the scene) */
        0, 0, 0,          /* black */
        255, 255, 255,    /* text */
        16, 24, 64,       /* window */
        160, 176, 224,    /* border */
        40, 52, 110,      /* button */
        80, 104, 200,     /* hot */
        255, 220, 120,    /* accent */
        150, 150, 160,    /* dim */
        255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255, 255};
    for (uint32_t i = 0; i < sizeof ui; i++) g->clut[i] = ui[i];
    for (uint32_t i = 1; i < ADV_UI_COLORS; i++)
        if (g->sc.palette_set & (1u << i))
            for (uint32_t k = 0; k < 3; k++) g->clut[i * 3 + k] = g->sc.palette[i * 3 + k];
    for (uint32_t r = 0; r < 6; r++)
        for (uint32_t gg = 0; gg < 8; gg++)
            for (uint32_t b = 0; b < 5; b++) {
                uint32_t i = ADV_PAL_IMAGE + r * 40 + gg * 5 + b;
                g->clut[i * 3] = (uint8_t)(r * 255 / 5);
                g->clut[i * 3 + 1] = (uint8_t)(gg * 255 / 7);
                g->clut[i * 3 + 2] = (uint8_t)(b * 255 / 4);
            }
}

/* Writes the CLUT scaled by level/FADE_STEPS (FADE_STEPS: as it is). */
static void clut_level(game *g, int32_t level) {
    uint8_t rgb[768];
    for (uint32_t i = 0; i < 768; i++) rgb[i] = (uint8_t)((uint32_t)g->clut[i] * (uint32_t)level / FADE_STEPS);
    fnd_status st = fnd_fb_clut_write(g->fb, 0, 256, rgb);
    if (st < 0 && !g->fail) g->fail = st;
}

/* ---- music ---- */

/* Ends the player, if any, and waits for it, so that /dev/sgu is free again. */
static void music_stop(game *g) {
    g->music = -1;
    if (!g->player) return;
    int32_t code;
    fnd_proc_kill(g->player); /* fails when it has ended by itself */
    if (fnd_proc_wait(g->player, &code) != FND_OK) fnd_close(g->player);
    g->player = 0;
}

/* Starts the track at the string offset (-1: silence). The track already playing goes on. */
static fnd_status music_play(game *g, int32_t track) {
    if (track >= 0 && track == g->music && g->player &&
        fnd_sys_wait(g->player, 0, 0) == FND_E_WOULD_BLOCK)
        return FND_OK;
    music_stop(g);
    if (track < 0) return FND_OK;
    char path[256];
    path_of(g, adv_str(&g->sc, track), path, sizeof path);
    fnd_handle f;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) return st;
    uint8_t head[4];
    uint32_t got = 0;
    st = fnd_read(f, head, sizeof head, &got);
    fnd_close(f);
    if (st != FND_OK) return st;
    if (got != sizeof head || be32(head) != SGUB_MAGIC) return FND_E_FORMAT;
    static const char *const flag = "-b";
    const char *argv[3] = {PLAYER, flag, path};
    fnd_exec_t ex;
    zero(&ex, sizeof ex);
    ex.argc = 3;
    ex.argv = argv;
    st = fnd_proc_exec(PLAYER, &ex, &g->player);
    if (st != FND_OK) {
        g->player = 0;
        return st;
    }
    g->music = track;
    return FND_OK;
}

/* ---- SGC commands (the UI plane) ---- */

static void sg_flush(game *g) {
    uint32_t total = 0, stalls = 0;
    while (total < g->sgn) {
        uint32_t done = 0;
        fnd_status st = fnd_sgc_submit(g->sgc, g->sg + total, g->sgn - total, &done);
        if (!done) { /* fnd_sgc_submit stops short; a full FIFO is waited out, not dropped */
            if (st != FND_E_WOULD_BLOCK || ++stalls > 200u) {
                if (st < 0 && !g->fail) g->fail = st;
                break;
            }
            fnd_sys_sleep(1);
            continue;
        }
        stalls = 0;
        total += done;
    }
    g->sgn = 0;
}

static void sg_reserve(game *g, uint32_t words) {
    if (g->sgn + words > FND_SGC_FIFO_WORDS) sg_flush(g);
}

static void sg_put(game *g, uint32_t w) { g->sg[g->sgn++] = w; }

static void sg_color(game *g, uint32_t color) {
    if (color == g->sgcolor) return;
    sg_put(g, FND_SGC_OP_SET_COLOR | (color & 0xFFu));
    g->sgcolor = color;
}

static void sg_rect(game *g, gui_rect r, uint32_t color) {
    if (empty(r)) return;
    sg_reserve(g, 6);
    sg_color(g, color);
    sg_put(g, FND_SGC_OP_RECT);
    sg_put(g, (uint32_t)r.x & 0xFFFFu);
    sg_put(g, (uint32_t)r.y & 0xFFFFu);
    sg_put(g, (uint32_t)(r.x + r.w) & 0xFFFFu);
    sg_put(g, (uint32_t)(r.y + r.h) & 0xFFFFu);
}

static void sg_text(game *g, const char *s, uint32_t len, int32_t x, int32_t y, uint32_t color, gui_rect clip) {
    const char *end = s + len;
    while (s < end) {
        uint32_t cp = utf8_next(&s);
        int32_t w = cp_width(cp);
        if (cp > 0xFFFFu) cp = 0xFFFD;
        if (cp > 0x20 && x < clip.x + clip.w && x + w > clip.x) {
            sg_reserve(g, 5);
            sg_color(g, color);
            sg_put(g, FND_SGC_OP_GLYPH);
            sg_put(g, cp);
            sg_put(g, (uint32_t)x & 0xFFFFu);
            sg_put(g, (uint32_t)y & 0xFFFFu);
        }
        x += w;
    }
}

static void sg_triangle(game *g, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color) {
    sg_reserve(g, 8);
    sg_color(g, color);
    sg_put(g, FND_SGC_OP_TRIANGLE);
    sg_put(g, (uint32_t)x0 & 0xFFFFu);
    sg_put(g, (uint32_t)y0 & 0xFFFFu);
    sg_put(g, (uint32_t)x1 & 0xFFFFu);
    sg_put(g, (uint32_t)y1 & 0xFFFFu);
    sg_put(g, (uint32_t)x2 & 0xFFFFu);
    sg_put(g, (uint32_t)y2 & 0xFFFFu);
}

static gui_rect cursor_rect(int32_t x, int32_t y) { return rect(x - 1, y - 1, 12, 16); }

/* The mouse arrow: a black triangle with a white one inside. */
static void sg_cursor(game *g, int32_t x, int32_t y) {
    sg_triangle(g, x - 1, y - 1, x - 1, y + 14, x + 10, y + 10, ADV_PAL_BLACK);
    sg_triangle(g, x, y + 1, x, y + 11, x + 7, y + 9, ADV_PAL_TEXT);
}

/* Clears r on the UI plane and draws again the recorded commands that touch it, then the cursor. */
static void ui_redraw(game *g, gui_rect r) {
    gui_rect screen = rect(0, 0, SW, SH);
    r = clip_rect(r, screen);
    if (empty(r)) return;
    sg_flush(g);
    for (uint32_t tries = 0;; tries++) {
        fnd_status st = fnd_sgc_set_clip(g->sgc, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)(r.x + r.w), (uint32_t)(r.y + r.h));
        if (st != FND_E_BUSY || tries > 100) {
            if (st < 0 && !g->fail) g->fail = st;
            break;
        }
        fnd_sys_sleep(1);
    }
    sg_reserve(g, 2);
    sg_color(g, ADV_PAL_CLEAR);
    sg_put(g, FND_SGC_OP_SCREEN_FILL);
    const gui_ctx *c = &g->ui;
    for (uint32_t i = 0; i < c->ncmd; i++) {
        const gui_cmd *m = &c->cmds[i];
        gui_rect b = rect(m->x, m->y, m->w, m->h);
        if (!touch(b, r)) continue;
        if (m->op == GUI_OP_RECT) {
            sg_rect(g, clip_rect(b, r), m->color);
        } else if (m->op == GUI_OP_FRAME) {
            sg_rect(g, clip_rect(rect(b.x, b.y, b.w, 1), r), m->color);
            sg_rect(g, clip_rect(rect(b.x, b.y + b.h - 1, b.w, 1), r), m->color);
            sg_rect(g, clip_rect(rect(b.x, b.y, 1, b.h), r), m->color);
            sg_rect(g, clip_rect(rect(b.x + b.w - 1, b.y, 1, b.h), r), m->color);
        } else if (m->op == GUI_OP_TEXT) {
            sg_text(g, c->text + m->text_off, m->text_len, m->x, m->y, m->color, r);
        }
    }
    if (g->cursor_on && touch(cursor_rect(g->cursor_x, g->cursor_y), r)) sg_cursor(g, g->cursor_x, g->cursor_y);
    sg_flush(g);
}

/* ---- images in the SGC window pool ---- */

/* Reads the header of an image (w, h, flags) once. Returns 0 or an error. */
static fnd_status image_info(game *g, int32_t image) {
    if (g->iknown[image]) return FND_OK;
    char path[256];
    path_of(g, adv_str(&g->sc, g->sc.image[image].path), path, sizeof path);
    fnd_handle f;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) return st;
    uint8_t head[12];
    uint32_t got = 0;
    st = fnd_read(f, head, sizeof head, &got);
    fnd_close(f);
    if (st != FND_OK) return st;
    uint32_t w = (uint32_t)head[4] << 8 | head[5], h = (uint32_t)head[6] << 8 | head[7];
    if (got != sizeof head || be32(head) != IMG_MAGIC || !w || !h || w > SW || h > SH || head[9] > 1) return FND_E_FORMAT;
    g->iw[image] = (int16_t)w;
    g->ih[image] = (int16_t)h;
    g->iflags[image] = head[8];
    g->iknown[image] = 1;
    return FND_OK;
}

static int32_t pinned(const game *g, int32_t image) {
    if (image == g->bg) return 1;
    for (int32_t i = 0; i < g->nspr; i++)
        if (g->spr[i].image == image) return 1;
    return 0;
}

static pool_slot *pool_find(game *g, int32_t image) {
    for (int32_t i = 0; i < g->npool; i++)
        if (g->pool[i].image == image) return &g->pool[i];
    return 0;
}

/* The offset of a free gap of size bytes (slots are kept in offset order), or 0. */
static uint32_t pool_gap(const game *g, uint32_t size, int32_t *at) {
    uint32_t start = FND_SGC_TARGET_POOL;
    for (int32_t i = 0; i <= g->npool; i++) {
        uint32_t end = i < g->npool ? g->pool[i].ofs : FND_SGC_TARGET_POOL_END;
        if (end >= start && end - start >= size) {
            *at = i;
            return start;
        }
        if (i < g->npool) start = (g->pool[i].ofs + g->pool[i].size + 3u) & ~3u;
    }
    return 0;
}

static void pool_remove(game *g, int32_t i) {
    for (int32_t k = i; k + 1 < g->npool; k++) g->pool[k] = g->pool[k + 1];
    g->npool--;
}

/* Streams the image's PackBits or raw pixels into the pool at ofs. Runs and literals are copied whole
 * (__builtin_memset/memcpy are tight loops; a byte-at-a-time decoder costs tens of instructions a byte). */
static fnd_status pool_upload(game *g, int32_t image, uint32_t ofs) {
    char path[256];
    path_of(g, adv_str(&g->sc, g->sc.image[image].path), path, sizeof path);
    fnd_handle f;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) return st;
    uint8_t *in = g->io, *out = g->io + 8192;
    uint32_t have = 0, pos = 0, total = (uint32_t)g->iw[image] * (uint32_t)g->ih[image], done = 0, staged = 0;
    uint32_t run = 0, literal = 0; /* PackBits state: bytes left of a repeat / of a literal */
    int32_t packed = -1;           /* -1 until the header is read */
    uint8_t value = 0;
    while (done < total && st == FND_OK) {
        uint32_t room = 4096 - staged;
        if (room > total - done) room = total - done;
        if (run) {
            uint32_t n = run < room ? run : room;
            __builtin_memset(out + staged, value, n);
            staged += n;
            done += n;
            run -= n;
        } else {
            if (pos == have) {
                st = fnd_read(f, in, 8192, &have);
                pos = 0;
                if (st != FND_OK) break;
                if (!have) { st = FND_E_FORMAT; break; }
            }
            if (packed < 0) {
                if (have < 12) { st = FND_E_FORMAT; break; }
                packed = in[9];
                pos = 12;
                continue;
            }
            if (!packed || literal) {
                uint32_t n = have - pos;
                if (packed && n > literal) n = literal;
                if (n > room) n = room;
                __builtin_memcpy(out + staged, in + pos, n);
                pos += n;
                staged += n;
                done += n;
                if (packed) literal -= n;
            } else {
                int32_t n = (int8_t)in[pos++];
                if (n >= 0) {
                    literal = (uint32_t)n + 1u;
                } else if (n != -128) {
                    if (pos == have) { /* the repeated byte is in the next block */
                        st = fnd_read(f, in, 8192, &have);
                        pos = 0;
                        if (st != FND_OK) break;
                        if (!have) { st = FND_E_FORMAT; break; }
                    }
                    value = in[pos++];
                    run = (uint32_t)(1 - n);
                }
                continue;
            }
        }
        if (staged == 4096 || done == total) {
            st = fnd_sgc_pool_write(g->sgc, ofs, out, staged);
            ofs += staged;
            staged = 0;
        }
    }
    fnd_close(f);
    return st;
}

/* Makes the image resident; evicts the least recently used images that are not on the screen. */
static fnd_status pool_ensure(game *g, int32_t image, pool_slot **out) {
    pool_slot *p = pool_find(g, image);
    if (p) {
        p->used = ++g->clock;
        *out = p;
        return FND_OK;
    }
    fnd_status st = image_info(g, image);
    if (st != FND_OK) return st;
    uint32_t size = ((uint32_t)g->iw[image] * (uint32_t)g->ih[image] + 3u) & ~3u;
    int32_t at = 0;
    uint32_t ofs;
    while (!(ofs = pool_gap(g, size, &at)) || g->npool >= POOL_SLOTS) {
        int32_t victim = -1;
        for (int32_t i = 0; i < g->npool; i++)
            if (!pinned(g, g->pool[i].image) && (victim < 0 || g->pool[i].used < g->pool[victim].used)) victim = i;
        if (victim < 0) return FND_E_NO_MEMORY;
        pool_remove(g, victim);
    }
    for (int32_t k = g->npool; k > at; k--) g->pool[k] = g->pool[k - 1];
    g->npool++;
    p = &g->pool[at];
    p->image = image;
    p->ofs = ofs;
    p->size = size;
    p->used = ++g->clock;
    st = pool_upload(g, image, ofs);
    if (st != FND_OK) {
        pool_remove(g, at);
        return st;
    }
    *out = p;
    return FND_OK;
}

/* ---- the scene (fb0) ---- */

static void blit(game *g, fnd_fb_blit *b) {
    fnd_status st = fnd_fb_blit_op(g->fb, b, 0, 0);
    if (st < 0 && !g->fail) g->fail = st;
}

static gui_rect image_rect(const game *g, int32_t image, int32_t x, int32_t y) {
    return rect(x, y, g->iw[image], g->ih[image]);
}

/* Copies the part of an image placed at (x, y) that lies in r. */
static void blit_image(game *g, int32_t image, int32_t x, int32_t y, gui_rect r) {
    pool_slot *p;
    gui_rect in = clip_rect(image_rect(g, image, x, y), r);
    if (empty(in)) return;
    fnd_status st = pool_ensure(g, image, &p);
    if (st != FND_OK) {
        if (!g->fail) g->fail = st;
        return;
    }
    fnd_fb_blit b;
    zero(&b, sizeof b);
    b.kind = FND_FB_BLIT_POOL;
    b.flags = (g->iflags[image] & 1u) ? FND_FB_BLIT_KEY : 0;
    b.rop = FND_FB_ROP_COPY;
    b.key = 0;
    b.color = p->ofs + (uint32_t)(in.y - y) * (uint32_t)g->iw[image] + (uint32_t)(in.x - x);
    b.sx = g->iw[image];
    b.dx = in.x;
    b.dy = in.y;
    b.w = in.w;
    b.h = in.h;
    blit(g, &b);
}

/* Draws the scene inside r: black, the background, the sprites from the bottom. */
static void compose(game *g, gui_rect r) {
    r = clip_rect(r, rect(0, 0, SW, SH));
    if (empty(r)) return;
    int32_t covered = g->bg >= 0 && g->iknown[g->bg] && g->iw[g->bg] == SW && g->ih[g->bg] == SH;
    if (!covered) {
        fnd_fb_blit b;
        zero(&b, sizeof b);
        b.kind = FND_FB_BLIT_FILL;
        b.color = ADV_PAL_BLACK;
        b.dx = r.x;
        b.dy = r.y;
        b.w = r.w;
        b.h = r.h;
        blit(g, &b);
    }
    if (g->bg >= 0) blit_image(g, g->bg, 0, 0, r);
    for (int32_t i = 0; i < g->nspr; i++) blit_image(g, g->spr[i].image, g->spr[i].x, g->spr[i].y, r);
}

static void sprite_place(game *g, sprite *s) {
    int32_t w = g->iw[s->image], h = g->ih[s->image];
    s->x = s->pos == ADV_POS_LEFT ? 0 : s->pos == ADV_POS_RIGHT ? SW - w : (SW - w) / 2;
    s->y = SH - h;
}

static gui_rect sprite_rect(const game *g, const sprite *s) { return image_rect(g, s->image, s->x, s->y); }

/* ---- input and frames ---- */

static void ui_build(game *g);

static int32_t key(const game *g, uint32_t offset, uint32_t usage) {
    return fnd_input_key(&g->st.w[offset / 4u], usage);
}

/* Shows what changed, waits for the next frame and reads the input. */
static void frame(game *g, act *a) {
    zero(a, sizeof *a);
    /* the UI */
    gui_rect old_cursor = cursor_rect(g->cursor_x, g->cursor_y);
    int32_t cursor_was = g->cursor_on, moved_cursor = g->cursor_on != g->mouse_seen ||
                                                      (g->mouse_seen && (g->cursor_x != g->mx || g->cursor_y != g->my));
    g->cursor_on = g->mouse_seen;
    g->cursor_x = g->mx;
    g->cursor_y = g->my;
    g->gin.mx = (int16_t)g->mx;
    g->gin.my = (int16_t)g->my;
    if (gui_wants_frame(&g->ui, &g->gin)) {
        ui_build(g);
        gui_rect d[GUI_MAX_DAMAGE];
        uint32_t n = gui_damage(&g->ui, d, GUI_MAX_DAMAGE);
        for (uint32_t i = 0; i < n; i++) ui_redraw(g, d[i]);
    }
    if (moved_cursor) {
        if (cursor_was) ui_redraw(g, old_cursor);
        if (g->cursor_on) ui_redraw(g, cursor_rect(g->cursor_x, g->cursor_y));
    }
    g->gin.pressed = g->gin.released = 0;
    /* the next frame */
    uint32_t now = g->vsync;
    fnd_status st = fnd_fb_wait_vsync(g->fb, g->vsync, 10, &now);
    if (st == FND_OK) g->vsync = now;
    else if (st != FND_E_TIMEOUT && !g->fail) g->fail = st;
    g->frame++;
    /* the input */
    if (!g->in || fnd_input_get_state(g->in, &g->st) != FND_OK) return;
    const uint32_t P = FND_INPUT_OFF_KEY_PRESSED;
    uint32_t bp = fnd_input_word(&g->st, FND_INPUT_OFF_BUTTONS_PRESSED);
    uint32_t pad = fnd_input_word(&g->st, FND_INPUT_OFF_PAD + FND_INPUT_PAD_PRESSED);
    int32_t mx = (int32_t)fnd_input_word(&g->st, FND_INPUT_OFF_MOUSE_X);
    int32_t my = (int32_t)fnd_input_word(&g->st, FND_INPUT_OFF_MOUSE_Y);
    mx = imax(0, imin(SW - 1, mx));
    my = imax(0, imin(SH - 1, my));
    if (mx != g->mx || my != g->my) {
        a->moved = 1;
        g->mouse_seen = 1;
        g->mx = mx;
        g->my = my;
    }
    a->click = (bp & 1u) != 0;
    if (a->click) g->mouse_seen = 1;
    a->advance = key(g, P, K_ENTER) || key(g, P, K_SPACE) || key(g, P, K_KP_ENTER) || a->click || (pad & 1u);
    a->up = key(g, P, K_UP) || (pad & 0x10u);
    a->down = key(g, P, K_DOWN) || (pad & 0x20u);
    a->menu = key(g, P, K_ESC) || (bp & 2u) || (pad & 0x200u);
    a->skip = key(g, FND_INPUT_OFF_KEY_DOWN, K_LCTRL) || key(g, FND_INPUT_OFF_KEY_DOWN, K_RCTRL);
    if (a->click) g->gin.pressed = GUI_BUTTON_LEFT;
}

static void ui_dirty(game *g) { gui_request_frame(&g->ui); }

/* ---- the UI ---- */

static gui_rect item_rect(const list *l, int32_t i, int32_t top) {
    if (l->kind == 0) return rect(120, top + i * 36, 400, 30);
    return rect(200, top + 36 + i * 32, 240, 28);
}

static int32_t list_top(const game *g, const list *l) {
    if (l->kind == 0) {
        int32_t area = g->window_on && g->mode == ADV_MODE_ADV ? WIN_Y - 40 : SH;
        return imax(8, (area - l->n * 36) / 2);
    }
    return (SH - (36 + l->n * 32 + 8)) / 2;
}

static void draw_list(game *g, const list *l, const char *id) {
    int32_t top = list_top(g, l);
    gui_push_id(&g->ui, id);
    if (l->kind == 1) {
        gui_rect box = rect(180, top - 8, 280, 36 + l->n * 32 + 16);
        gui_panel(&g->ui, "box", &box, ADV_PAL_WINDOW, ADV_PAL_BORDER);
        int32_t tw = gui_text_width(l->title);
        gui_text(&g->ui, "title", 320 - tw / 2, top + 6, l->title, ADV_PAL_ACCENT);
    }
    for (int32_t i = 0; i < l->n; i++) {
        char id_item[4] = {'i', (char)('0' + i / 10), (char)('0' + i % 10), 0};
        char id_text[4] = {'t', (char)('0' + i / 10), (char)('0' + i % 10), 0};
        gui_rect r = item_rect(l, i, top);
        gui_panel(&g->ui, id_item, &r, i == l->sel ? ADV_PAL_HOT : ADV_PAL_BUTTON, ADV_PAL_BORDER);
        int32_t tw = gui_text_width(l->item[i]);
        gui_text(&g->ui, id_text, r.x + (r.w - tw) / 2, r.y + (r.h - 16) / 2, l->item[i], ADV_PAL_TEXT);
    }
    gui_pop_id(&g->ui);
}

static void ui_build(game *g) {
    gui_begin(&g->ui, &g->gin);
    char part[LINE_BYTES];
    if (g->window_on) {
        int32_t left = g->reveal; /* characters still to show of the newest lines */
        if (g->mode == ADV_MODE_ADV) {
            gui_rect win = rect(WIN_X, WIN_Y, WIN_W, WIN_H);
            gui_panel(&g->ui, "win", &win, ADV_PAL_WINDOW, ADV_PAL_BORDER);
            if (g->name[0]) {
                gui_rect box = rect(WIN_X, WIN_Y - 28, gui_text_width(g->name) + 24, 26);
                gui_panel(&g->ui, "namebox", &box, ADV_PAL_WINDOW, ADV_PAL_BORDER);
                gui_text(&g->ui, "name", WIN_X + 12, WIN_Y - 23, g->name, g->name_color);
            }
        } else {
            gui_rect page = rect(NVL_X, NVL_Y, NVL_W, NVL_H);
            gui_panel(&g->ui, "nvl", &page, ADV_PAL_WINDOW, ADV_PAL_BORDER);
        }
        for (int32_t i = 0; i < g->nline; i++) {
            const line *ln = &g->lines[i];
            char id[4] = {'L', (char)('0' + i / 10), (char)('0' + i % 10), 0};
            const char *s = ln->text;
            if (i >= g->reveal_from) {
                /* the first `left` characters of the new lines */
                uint32_t n = 0;
                const char *p = s;
                int32_t k = 0;
                while (*p && k < left) { utf8_next(&p); k++; }
                n = (uint32_t)(p - s);
                for (uint32_t j = 0; j < n; j++) part[j] = s[j];
                part[n] = 0;
                left -= k;
                s = part;
            }
            gui_text(&g->ui, id, ln->x, ln->y, s, ln->color);
        }
        /* the "continue" mark once everything is shown */
        int32_t done = g->reveal >= g->reveal_total && !g->show_choices && g->nline;
        gui_rect mark = g->mode == ADV_MODE_ADV ? rect(WIN_X + WIN_W - 22, WIN_Y + WIN_H - 18, 10, 8)
                                                : rect(NVL_X + NVL_W - 22, NVL_Y + NVL_H - 18, 10, 8);
        if (done && (g->blink & 32) == 0) gui_panel(&g->ui, "mark", &mark, ADV_PAL_ACCENT, -1);
    }
    if (g->show_choices) draw_list(g, &g->choices, "ch");
    if (g->show_menu) draw_list(g, &g->menu, "mn");
    if (g->notice[0]) {
        int32_t tw = gui_text_width(g->notice);
        gui_rect box = rect(320 - tw / 2 - 16, 8, tw + 32, 28);
        gui_panel(&g->ui, "noticebox", &box, ADV_PAL_WINDOW, ADV_PAL_ACCENT);
        gui_text(&g->ui, "notice", 320 - tw / 2, 14, g->notice, ADV_PAL_TEXT);
    }
    gui_end(&g->ui);
}

/* Lays out text (already formatted) from line g->nline on: wrapped to width, '\n' breaks. */
static int32_t layout(game *g, const char *text, int32_t x, int32_t y, int32_t width, int32_t color, int32_t max) {
    const char *p = text;
    int32_t added = 0;
    while (*p && g->nline < max) {
        line *ln = &g->lines[g->nline];
        int32_t w = 0, chars = 0;
        uint32_t n = 0;
        while (*p && *p != '\n') {
            const char *q = p;
            uint32_t cp = utf8_next(&q);
            int32_t cw = cp_width(cp);
            if (w + cw > width || n + (uint32_t)(q - p) >= LINE_BYTES) break;
            while (p < q) ln->text[n++] = *p++;
            w += cw;
            chars++;
        }
        ln->text[n] = 0;
        ln->x = x;
        ln->y = y + g->nline * LINE_H;
        ln->color = color;
        ln->chars = chars;
        if (*p == '\n') p++;
        g->nline++;
        added += chars;
    }
    return added;
}

static int32_t count_lines(const char *text, int32_t width) {
    int32_t lines = 1, w = 0;
    const char *p = text;
    while (*p) {
        if (*p == '\n') { lines++; w = 0; p++; continue; }
        uint32_t cp = utf8_next(&p);
        if (w + cp_width(cp) > width) { lines++; w = 0; }
        w += cp_width(cp);
    }
    return lines;
}

/* Puts a say line on the page: name (-1 none) and its color, the formatted text. */
static void page_say(game *g, const char *name, int32_t color, const char *text) {
    g->window_on = 1;
    if (g->mode == ADV_MODE_ADV) {
        g->nline = 0;
        scopy(g->name, sizeof g->name, name);
        g->name_color = color;
        g->reveal_from = 0;
        g->reveal_total = layout(g, text, TEXT_X, TEXT_Y, WIN_W - 2 * (TEXT_X - WIN_X), ADV_PAL_TEXT, ADV_LINES);
    } else {
        int32_t need = count_lines(text, NVL_W - 2 * (NVL_TEXT_X - NVL_X)) + (name[0] ? 1 : 0);
        if (g->nline + need > NVL_LINES) g->nline = 0;
        g->name[0] = 0;
        g->reveal_from = g->nline;
        g->reveal_total = 0;
        if (name[0]) g->reveal_total += layout(g, name, NVL_TEXT_X, NVL_TEXT_Y, NVL_W - 2 * (NVL_TEXT_X - NVL_X), color, NVL_LINES);
        g->reveal_total += layout(g, text, NVL_TEXT_X + (name[0] ? 16 : 0), NVL_TEXT_Y,
                                  NVL_W - 2 * (NVL_TEXT_X - NVL_X) - (name[0] ? 16 : 0), ADV_PAL_TEXT, NVL_LINES);
    }
    g->reveal = 0;
    scopy(g->snippet, sizeof g->snippet, text);
    ui_dirty(g);
}

static void say_fields(game *g, int32_t chr, int32_t text, int32_t literal, char *name, int32_t *color, char *out) {
    name[0] = 0;
    *color = ADV_PAL_TEXT;
    if (chr >= 0) {
        scopy(name, ITEM_BYTES, adv_str(&g->sc, g->sc.chr[chr].name));
        *color = g->sc.chr[chr].color;
    } else if (literal >= 0) {
        scopy(name, ITEM_BYTES, adv_str(&g->sc, literal));
    }
    adv_format(&g->vm, text, out, 512);
}

/* ---- transitions ---- */

static void fade(game *g, int32_t out, int32_t skip) {
    if (skip) {
        clut_level(g, out ? 0 : FADE_STEPS);
        return;
    }
    act a;
    for (int32_t i = 1; i <= FADE_STEPS; i++) {
        clut_level(g, out ? FADE_STEPS - i : i);
        frame(g, &a);
    }
}

/* ---- saves ---- */

static void save_path(const game *g, int32_t slot, char *out) {
    char name[12] = {'s', 'a', 'v', 'e', (char)('1' + slot), '.', 's', 'a', 'v', 0};
    path_of(g, name, out, 256);
}

/* The snippet of a save slot ("" when it is empty or unreadable). */
static void slot_label(game *g, int32_t slot, char *out) {
    char path[256];
    uint8_t head[8 + SNIPPET];
    save_path(g, slot, path);
    char num[4] = {(char)('1' + slot), ':', ' ', 0};
    scopy(out, ITEM_BYTES, num);
    fnd_handle f;
    uint32_t got = 0;
    if (fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f) != FND_OK) {
        sappend(out, ITEM_BYTES, "----");
        return;
    }
    fnd_status st = fnd_read(f, head, sizeof head, &got);
    fnd_close(f);
    if (st != FND_OK || got != sizeof head || be32(head) != GAME_SAVE_MAGIC) {
        sappend(out, ITEM_BYTES, "----");
        return;
    }
    head[sizeof head - 1] = 0;
    char snip[24];
    scopy(snip, sizeof snip, (const char *)head + 8);
    for (char *p = snip; *p; p++)
        if (*p == '\n') *p = ' ';
    sappend(out, ITEM_BYTES, snip);
}

static fnd_status save_game(game *g, int32_t slot) {
    uint8_t *b = g->io;
    uint32_t n = 0;
    put32(b, GAME_SAVE_MAGIC);
    put32(b + 4, 2); /* 2 added the music track */
    zero(b + 8, SNIPPET);
    scopy((char *)b + 8, SNIPPET, g->snippet);
    n = 8 + SNIPPET;
    put32(b + n, (uint32_t)g->bg); n += 4;
    put32(b + n, (uint32_t)g->window_on << 8 | (uint32_t)g->mode); n += 4;
    put32(b + n, (uint32_t)g->nspr); n += 4;
    for (int32_t i = 0; i < g->nspr; i++) {
        put32(b + n, (uint32_t)g->spr[i].tag); n += 4;
        put32(b + n, (uint32_t)g->spr[i].image); n += 4;
        put32(b + n, (uint32_t)g->spr[i].pos); n += 4;
    }
    put32(b + n, (uint32_t)g->music); n += 4;
    uint32_t vm = adv_vm_save(&g->vm, g->pc, b + n, SAVE_BYTES - n);
    if (!vm) return FND_E_LIMIT;
    n += vm;
    char path[256];
    save_path(g, slot, path);
    fnd_handle f;
    fnd_status st = fnd_file_open(path, FND_OPEN_WRITE | FND_OPEN_CREATE | FND_OPEN_TRUNC, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) return st;
    uint32_t put = 0;
    st = fnd_write(f, b, n, &put);
    fnd_close(f);
    return st == FND_OK && put != n ? FND_E_IO : st;
}

static fnd_status load_game(game *g, int32_t slot) {
    char path[256];
    save_path(g, slot, path);
    fnd_handle f;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) return st;
    uint32_t len = 0, got = 0;
    uint8_t *b = g->io;
    while (st == FND_OK && len < SAVE_BYTES) {
        st = fnd_read(f, b + len, SAVE_BYTES - len, &got);
        if (st != FND_OK || !got) break;
        len += got;
    }
    fnd_close(f);
    if (st != FND_OK) return st;
    uint32_t n = 8 + SNIPPET;
    if (len < n + 12 || be32(b) != GAME_SAVE_MAGIC) return FND_E_FORMAT;
    uint32_t version = be32(b + 4);
    if (version != 1 && version != 2) return FND_E_FORMAT;
    int32_t bg = (int32_t)be32(b + n), wm = (int32_t)be32(b + n + 4), nspr = (int32_t)be32(b + n + 8);
    n += 12;
    if (bg < -1 || bg >= g->sc.nimage || nspr < 0 || nspr > MAX_SPRITES || len < n + (uint32_t)nspr * 12u) return FND_E_FORMAT;
    sprite spr[MAX_SPRITES];
    for (int32_t i = 0; i < nspr; i++) {
        spr[i].tag = (int32_t)be32(b + n);
        spr[i].image = (int32_t)be32(b + n + 4);
        spr[i].pos = (int32_t)be32(b + n + 8);
        n += 12;
        if (spr[i].image < 0 || spr[i].image >= g->sc.nimage || spr[i].tag != g->sc.image[spr[i].image].tag ||
            spr[i].pos < ADV_POS_KEEP || spr[i].pos > ADV_POS_RIGHT)
            return FND_E_FORMAT;
    }
    int32_t music = -1;
    if (version == 2) {
        if (len < n + 4) return FND_E_FORMAT;
        music = (int32_t)be32(b + n);
        n += 4;
        if (music != -1 && !adv_is_music(&g->sc, music)) return FND_E_FORMAT;
    }
    if (adv_vm_load(&g->vm, b + n, len - n) < 0) return FND_E_FORMAT;
    for (int32_t i = 0; i < nspr; i++) {
        st = image_info(g, spr[i].image);
        if (st != FND_OK) return st;
        sprite_place(g, &spr[i]);
    }
    if (bg >= 0 && (st = image_info(g, bg)) != FND_OK) return st;
    g->bg = bg;
    g->nspr = nspr;
    for (int32_t i = 0; i < nspr; i++) g->spr[i] = spr[i];
    g->window_on = (wm >> 8) & 1;
    g->mode = wm & 1;
    g->nline = 0;
    g->name[0] = 0;
    g->show_choices = 0;
    compose(g, rect(0, 0, SW, SH));
    ui_dirty(g);
    music_play(g, music); /* a track that cannot start leaves the loaded game silent */
    return FND_OK;
}

/* ---- menus ---- */

/* Fills l from items separated by '\n'. */
static void list_set(list *l, int32_t kind, const char *title, const char *items) {
    l->kind = kind;
    l->sel = 0;
    l->n = 0;
    scopy(l->title, sizeof l->title, title);
    const char *p = items;
    while (*p && l->n < MAX_ITEMS) {
        const char *q = p;
        while (*q && *q != '\n') q++;
        uint32_t k = (uint32_t)(q - p);
        if (k > ITEM_BYTES - 1) { /* cut on a UTF-8 boundary */
            k = ITEM_BYTES - 1;
            while (k && ((uint8_t)p[k] & 0xC0) == 0x80) k--;
        }
        for (uint32_t i = 0; i < k; i++) l->item[l->n][i] = p[i];
        p = q;
        l->item[l->n][k] = 0;
        l->n++;
        if (*p) p++;
    }
}

/* Moves the selection with the keys and the mouse. Returns the item chosen, -1 none yet, -2 cancelled. */
static int32_t list_input(game *g, list *l, const act *a) {
    int32_t top = list_top(g, l), old = l->sel;
    if (a->up) l->sel = (l->sel + l->n - 1) % l->n;
    if (a->down) l->sel = (l->sel + 1) % l->n;
    int32_t hit = -1;
    for (int32_t i = 0; i < l->n; i++)
        if (inside(item_rect(l, i, top), g->mx, g->my)) hit = i;
    if (a->moved && hit >= 0) l->sel = hit;
    if (l->sel != old) ui_dirty(g);
    if (a->click) return hit;
    if (a->advance) return l->sel;
    if (a->menu) return -2;
    return -1;
}

static void notice(game *g, const char *text) {
    scopy(g->notice, sizeof g->notice, text);
    ui_dirty(g);
}

/* The save/load slot list; returns R_LOADED after a load, else R_OK. */
static int32_t slots(game *g, int32_t loading) {
    char items[SAVE_SLOTS * ITEM_BYTES + 16];
    items[0] = 0;
    for (int32_t i = 0; i < SAVE_SLOTS; i++) {
        char label[ITEM_BYTES];
        slot_label(g, i, label);
        sappend(items, sizeof items, label);
        sappend(items, sizeof items, "\n");
    }
    sappend(items, sizeof items, "もどる");
    list_set(&g->menu, 1, loading ? "ロード" : "セーブ", items);
    g->show_menu = 1;
    ui_dirty(g);
    for (;;) {
        act a;
        frame(g, &a);
        if (g->fail) return R_QUIT;
        if (g->notice[0] && (a.advance || a.menu || a.click)) notice(g, "");
        int32_t k = list_input(g, &g->menu, &a);
        if (k == -1) continue;
        if (k < 0 || k == SAVE_SLOTS) break;
        fnd_status st = loading ? load_game(g, k) : save_game(g, k);
        if (st != FND_OK) {
            notice(g, loading ? "ロードできません" : "セーブできません");
            continue;
        }
        if (loading) {
            g->show_menu = 0;
            ui_dirty(g);
            return R_LOADED;
        }
        notice(g, "セーブしました");
        slot_label(g, k, g->menu.item[k]);
    }
    g->show_menu = 0;
    ui_dirty(g);
    return R_OK;
}

/* The game menu (Esc, the right button). Returns R_OK to go on, R_LOADED, R_TITLE or R_QUIT. */
static int32_t game_menu(game *g) {
    for (;;) {
        list_set(&g->menu, 1, "メニュー", "セーブ\nロード\nタイトルへ\nゲーム終了\nもどる");
        g->show_menu = 1;
        ui_dirty(g);
        int32_t k = -1;
        while (k == -1) {
            act a;
            frame(g, &a);
            if (g->fail) return R_QUIT;
            k = list_input(g, &g->menu, &a);
        }
        g->show_menu = 0;
        ui_dirty(g);
        if (k == 0 || k == 1) {
            int32_t r = slots(g, k == 1);
            if (r != R_OK) return r;
            continue;
        }
        return k == 2 ? R_TITLE : k == 3 ? R_QUIT : R_OK;
    }
}

/* ---- the events ---- */

/* Waits until the player continues (or skips); the text appears TEXT_SPEED characters per frame. */
static int32_t wait_say(game *g) {
    for (;;) {
        act a;
        frame(g, &a);
        if (g->fail) return R_QUIT;
        if (a.menu) {
            int32_t r = game_menu(g);
            if (r != R_OK) return r;
            continue;
        }
        if (g->reveal < g->reveal_total) {
            g->reveal = a.advance || a.skip ? g->reveal_total : g->reveal + TEXT_SPEED;
            ui_dirty(g);
            continue;
        }
        if ((g->blink++ & 31) == 0) ui_dirty(g);
        if (a.advance || a.skip) return R_OK;
    }
}

static int32_t do_menu(game *g, const adv_event *ev) {
    if (ev->b >= 0) {
        char name[ITEM_BYTES], text[512];
        int32_t color;
        say_fields(g, ev->a, ev->b, ev->c, name, &color, text);
        page_say(g, name, color, text);
        g->reveal = g->reveal_total;
    }
    g->choices.kind = 0;
    g->choices.n = ev->nchoice;
    g->choices.sel = 0;
    for (int32_t i = 0; i < ev->nchoice; i++) adv_format(&g->vm, ev->choice[i], g->choices.item[i], ITEM_BYTES);
    g->show_choices = 1;
    ui_dirty(g);
    for (;;) {
        act a;
        frame(g, &a);
        if (g->fail) return R_QUIT;
        if (a.menu) {
            int32_t r = game_menu(g);
            if (r != R_OK) {
                g->show_choices = 0;
                return r;
            }
            continue;
        }
        a.menu = 0;
        int32_t k = list_input(g, &g->choices, &a);
        if (k >= 0) {
            g->show_choices = 0;
            ui_dirty(g);
            adv_vm_choose(&g->vm, k);
            return R_OK;
        }
    }
}

static int32_t do_scene(game *g, const adv_event *ev, int32_t skip) {
    if (ev->type == ADV_EV_SHOW || ev->type == ADV_EV_SCENE) {
        if (ev->a >= 0) {
            fnd_status st = image_info(g, ev->a);
            if (st != FND_OK) {
                set_err(g, g->sc.insn[ev->pc].line, "cannot read image", adv_str(&g->sc, g->sc.image[ev->a].path));
                return -1;
            }
        }
    }
    if (ev->b == ADV_TR_FADE) fade(g, 1, skip);
    gui_rect dirty = rect(0, 0, 0, 0);
    if (ev->type == ADV_EV_SCENE) {
        g->bg = ev->a;
        g->nspr = 0;
        dirty = rect(0, 0, SW, SH);
    } else if (ev->type == ADV_EV_SHOW) {
        int32_t tag = g->sc.image[ev->a].tag, i = 0;
        while (i < g->nspr && g->spr[i].tag != tag) i++;
        if (i == g->nspr) {
            if (g->nspr == MAX_SPRITES) {
                set_err(g, g->sc.insn[ev->pc].line, "too many images shown", 0);
                return -1;
            }
            g->nspr++;
            g->spr[i].pos = ADV_POS_CENTER;
        } else {
            dirty = sprite_rect(g, &g->spr[i]);
        }
        g->spr[i].tag = tag;
        g->spr[i].image = ev->a;
        if (ev->c != ADV_POS_KEEP) g->spr[i].pos = ev->c;
        sprite_place(g, &g->spr[i]);
        gui_rect now = sprite_rect(g, &g->spr[i]);
        if (empty(dirty)) dirty = now;
        else {
            int32_t x0 = imin(dirty.x, now.x), y0 = imin(dirty.y, now.y);
            dirty = rect(x0, y0, imax(dirty.x + dirty.w, now.x + now.w) - x0, imax(dirty.y + dirty.h, now.y + now.h) - y0);
        }
    } else {
        for (int32_t i = 0; i < g->nspr; i++) {
            if (g->spr[i].tag != ev->a) continue;
            dirty = sprite_rect(g, &g->spr[i]);
            for (int32_t k = i; k + 1 < g->nspr; k++) g->spr[k] = g->spr[k + 1];
            g->nspr--;
            break;
        }
    }
    compose(g, dirty);
    if (g->fail) {
        set_err(g, g->sc.insn[ev->pc].line, "cannot show the image", fnd_strerror(g->fail));
        return -1;
    }
    if (ev->b == ADV_TR_FADE) fade(g, 0, skip);
    return 0;
}

static int32_t do_pause(game *g, int32_t frames) {
    for (int32_t n = 0; frames < 0 || n < frames; n++) {
        act a;
        frame(g, &a);
        if (g->fail) return R_QUIT;
        if (a.menu) {
            int32_t r = game_menu(g);
            if (r != R_OK) return r;
            continue;
        }
        if (a.advance || a.skip) break;
    }
    return R_OK;
}

static int32_t skipping(game *g) {
    return fnd_input_key(&g->st.w[FND_INPUT_OFF_KEY_DOWN / 4u], K_LCTRL) ||
           fnd_input_key(&g->st.w[FND_INPUT_OFF_KEY_DOWN / 4u], K_RCTRL);
}

/* Runs the VM from its state until the game ends or the player leaves. */
static int32_t run(game *g) {
    for (;;) {
        adv_event ev;
        int32_t type = adv_vm_next(&g->vm, &ev);
        int32_t r = R_OK;
        g->pc = ev.pc;
        if (type == ADV_EV_SAY) {
            char name[ITEM_BYTES], text[512];
            int32_t color;
            say_fields(g, ev.a, ev.b, ev.c, name, &color, text);
            page_say(g, name, color, text);
            r = wait_say(g);
        } else if (type == ADV_EV_MENU) {
            r = do_menu(g, &ev);
        } else if (type == ADV_EV_SCENE || type == ADV_EV_SHOW || type == ADV_EV_HIDE) {
            if (do_scene(g, &ev, skipping(g)) < 0) return -1;
        } else if (type == ADV_EV_PAUSE) {
            r = do_pause(g, ev.a);
        } else if (type == ADV_EV_WINDOW) {
            g->window_on = ev.a;
            ui_dirty(g);
        } else if (type == ADV_EV_MODE) {
            g->mode = ev.a;
            g->nline = 0;
            g->name[0] = 0;
            ui_dirty(g);
        } else if (type == ADV_EV_NVL_CLEAR) {
            g->nline = 0;
            ui_dirty(g);
        } else if (type == ADV_EV_MUSIC) {
            fnd_status st = music_play(g, ev.a);
            if (st != FND_OK) {
                set_err(g, g->sc.insn[ev.pc].line, "cannot play music", adv_str(&g->sc, ev.a));
                return -1;
            }
        } else if (type == ADV_EV_END) {
            return R_TITLE;
        } else {
            *g->err = g->vm.err;
            return -1;
        }
        if (g->fail) {
            set_err(g, 0, "device error", fnd_strerror(g->fail));
            return -1;
        }
        if (r != R_OK && r != R_LOADED) return r;
    }
}

static void reset_screen(game *g) {
    music_stop(g);
    g->bg = -1;
    g->nspr = 0;
    g->nline = 0;
    g->name[0] = 0;
    g->window_on = 0;
    g->mode = ADV_MODE_ADV;
    g->show_choices = g->show_menu = 0;
    g->notice[0] = 0;
    compose(g, rect(0, 0, SW, SH));
    ui_dirty(g);
}

/* The title menu: 0 new game, 1 a save was loaded, -1 quit. */
static int32_t title(game *g) {
    reset_screen(g);
    int32_t img = adv_find_image(&g->sc, "title");
    if (img >= 0 && image_info(g, img) == FND_OK) {
        g->bg = img;
        compose(g, rect(0, 0, SW, SH));
    }
    for (;;) {
        list_set(&g->menu, 1, g->sc.title >= 0 ? adv_str(&g->sc, g->sc.title) : "advge",
                 "はじめから\nつづきから\nおわる");
        g->show_menu = 1;
        ui_dirty(g);
        int32_t k = -1;
        while (k == -1) {
            act a;
            frame(g, &a);
            if (g->fail) return -1;
            k = list_input(g, &g->menu, &a);
            if (k == -2) k = -1; /* Esc does nothing here */
        }
        g->show_menu = 0;
        if (k == 0) return 0;
        if (k == 2) return -1;
        adv_vm_init(&g->vm, &g->sc, g->frame * 2654435761u + 1u);
        if (slots(g, 1) == R_LOADED) return 1;
    }
}

/* ---- the WAL interface ---- */

int32_t adv_load(const char *path, void **out, adv_error *err) {
    err->line = 0;
    err->message[0] = 0;
    *out = 0;
    game *g = (game *)fnd_mem_alloc(sizeof(game));
    if (!g) return FND_E_NO_MEMORY;
    zero(g, sizeof *g);
    g->err = err;
    /* path: a script, or a directory holding main.adv */
    char file[256];
    fnd_stat_t info;
    fnd_status st = fnd_path_stat(path, &info);
    scopy(file, sizeof file, path);
    if (st == FND_OK && info.type == FND_TYPE_DIR) {
        if (file[0] && file[slen(file) - 1] != '/') sappend(file, sizeof file, "/");
        scopy(g->dir, sizeof g->dir, file);
        sappend(file, sizeof file, "main.adv");
    } else {
        uint32_t cut = slen(file);
        while (cut && file[cut - 1] != '/') cut--;
        scopy(g->dir, sizeof g->dir, file);
        g->dir[cut] = 0;
    }
    fnd_handle f;
    st = fnd_file_open(file, FND_OPEN_READ, FND_MODE_DEFAULT, &f);
    if (st != FND_OK) {
        set_err(g, 0, "cannot open", file);
        fnd_mem_free(g);
        return st;
    }
    st = fnd_stream_stat(f, &info);
    uint32_t size = st == FND_OK && !info.size_hi ? info.size_lo : 0xFFFFFFFFu;
    char *src = st == FND_OK && size < 1024u * 1024u ? (char *)fnd_mem_alloc(size + 1) : 0;
    uint32_t len = 0;
    if (!src && st == FND_OK) st = size >= 1024u * 1024u ? FND_E_LIMIT : FND_E_NO_MEMORY;
    while (st == FND_OK && len < size) {
        uint32_t got = 0;
        st = fnd_read(f, src + len, size - len, &got);
        if (!got) break;
        len += got;
    }
    fnd_close(f);
    if (st != FND_OK) {
        set_err(g, 0, "cannot read", file);
        if (src) fnd_mem_free(src);
        fnd_mem_free(g);
        return st;
    }
    int32_t r = adv_compile(&g->sc, src, len, err);
    fnd_mem_free(src);
    if (r < 0) {
        fnd_mem_free(g);
        return FND_E_FORMAT;
    }
    for (int32_t i = 0; i < ADV_MAX_IMAGES; i++) g->iknown[i] = 0;
    *out = g;
    return FND_OK;
}

void adv_free(void *game_) {
    if (game_) fnd_mem_free(game_);
}

int32_t adv_info(void *game_, int32_t *labels) {
    game *g = (game *)game_;
    if (labels) *labels = g->sc.nlabel;
    return g->sc.ninsn;
}

static fnd_status open_devices(game *g) {
    fnd_status st = fnd_file_open("/dev/fb0", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &g->fb);
    if (st != FND_OK) return st;
    st = fnd_file_open("/dev/sgc", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &g->sgc);
    if (st != FND_OK) {
        fnd_close(g->fb);
        g->fb = 0;
        return st;
    }
    st = fnd_file_open("/dev/input", FND_OPEN_READ, FND_MODE_DEFAULT, &g->in);
    if (st != FND_OK) g->in = 0;
    st = fnd_fb_set_format(g->fb, FND_FB_INDEX8_640);
    if (st == FND_OK) st = fnd_sgc_set_format(g->sgc, 1);
    if (st == FND_OK) st = fnd_sgc_set_resolution(g->sgc, 1);
    if (st == FND_OK && g->in) fnd_input_grab(g->in, 1);
    return st;
}

static void close_devices(game *g) {
    music_stop(g);
    if (g->in) fnd_close(g->in); /* closing releases the grab */
    if (g->sgc) fnd_close(g->sgc); /* resets the SGC */
    if (g->fb) fnd_close(g->fb);  /* restores the console */
    g->in = g->sgc = g->fb = 0;
}

int32_t adv_play(void *game_, uint32_t flags, adv_error *err) {
    game *g = (game *)game_;
    g->err = err;
    err->line = 0;
    err->message[0] = 0;
    g->fail = FND_OK;
    fnd_status st = open_devices(g);
    if (st != FND_OK) {
        set_err(g, 0, "cannot open the display", fnd_strerror(st));
        close_devices(g);
        return st;
    }
    g->music = -1;
    g->player = 0;
    palette_init(g);
    clut_level(g, FADE_STEPS);
    gui_theme theme = {ADV_PAL_CLEAR, ADV_PAL_BUTTON, ADV_PAL_TEXT, ADV_PAL_BORDER, ADV_PAL_HOT, ADV_PAL_HOT, ADV_PAL_ACCENT, 0};
    gui_init(&g->ui, SW, SH, &theme, 0);
    g->sgcolor = 0xFFFFFFFFu;
    g->npool = 0;
    if (g->in && fnd_input_get_state(g->in, &g->st) == FND_OK) { /* drops the clicks and keys from before */
        g->mx = imax(0, imin(SW - 1, (int32_t)fnd_input_word(&g->st, FND_INPUT_OFF_MOUSE_X)));
        g->my = imax(0, imin(SH - 1, (int32_t)fnd_input_word(&g->st, FND_INPUT_OFF_MOUSE_Y)));
    }
    int32_t result = 0;
    for (;;) {
        int32_t loaded = 0;
        if (!(flags & ADV_PLAY_NO_TITLE)) {
            loaded = title(g);
            if (loaded < 0) break;
        }
        if (!loaded) {
            reset_screen(g);
            adv_vm_init(&g->vm, &g->sc, g->frame * 2654435761u + g->vsync + 1u);
        }
        int32_t r = run(g);
        if (r < 0) { /* show the error until a key */
            char text[160];
            text[0] = 0;
            sappend(text, sizeof text, "スクリプトエラー: ");
            sappend(text, sizeof text, err->message);
            notice(g, text);
            g->show_choices = g->show_menu = 0;
            act a;
            do frame(g, &a); while (!a.advance && !a.menu && !g->fail);
            result = FND_E_FORMAT;
            break;
        }
        if (r == R_QUIT || (flags & ADV_PLAY_NO_TITLE)) break;
    }
    close_devices(g);
    return result;
}
