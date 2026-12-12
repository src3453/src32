#include <foundation/libgui.h>

#define OP_RECT GUI_OP_RECT
#define OP_FRAME GUI_OP_FRAME
#define OP_TEXT GUI_OP_TEXT

#define FNV_BASIS 2166136261u
#define FNV_PRIME 16777619u

static uint32_t fnv(uint32_t h, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        h = (h ^ ((v >> (i * 8)) & 0xFF)) * FNV_PRIME;
    }
    return h;
}

static int32_t imin(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t imax(int32_t a, int32_t b) { return a > b ? a : b; }

static int32_t rect_empty(const gui_rect *r) { return r->w <= 0 || r->h <= 0; }

static gui_rect rect_union(gui_rect a, gui_rect b) {
    if (rect_empty(&a)) return b;
    if (rect_empty(&b)) return a;
    int32_t x0 = imin(a.x, b.x), y0 = imin(a.y, b.y);
    int32_t x1 = imax(a.x + a.w, b.x + b.w), y1 = imax(a.y + a.h, b.y + b.h);
    gui_rect r = {(int16_t)x0, (int16_t)y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0)};
    return r;
}

static int32_t rect_touch(const gui_rect *a, const gui_rect *b) {
    return a->x <= b->x + b->w && b->x <= a->x + a->w && a->y <= b->y + b->h && b->y <= a->y + a->h;
}

static gui_rect rect_clip(gui_rect a, gui_rect b) {
    int32_t x0 = imax(a.x, b.x), y0 = imax(a.y, b.y);
    int32_t x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
    gui_rect r = {(int16_t)x0, (int16_t)y0, (int16_t)(x1 > x0 ? x1 - x0 : 0), (int16_t)(y1 > y0 ? y1 - y0 : 0)};
    return r;
}

void gui_init(gui_ctx *c, int32_t width, int32_t height, const gui_theme *theme, const uint8_t *font) {
    uint8_t *p = (uint8_t *)c;
    for (uint32_t i = 0; i < sizeof(*c); i++) p[i] = 0;
    c->width = (int16_t)width;
    c->height = (int16_t)height;
    c->theme = *theme;
    c->font = font;
    c->spacing = 4;
    c->line_h = GUI_FONT_H;
    c->ascent = 14;
    c->wide = GUI_FONT_W * 2;
    c->open_group = -1;
    c->force = 1;
}

static int32_t input_equal(const gui_input *a, const gui_input *b) {
    return a->mx == b->mx && a->my == b->my && a->down == b->down && a->pressed == b->pressed &&
           a->released == b->released && a->key == b->key;
}

int32_t gui_wants_frame(const gui_ctx *c, const gui_input *in) {
    return !c->has_prev || c->force || c->request || !input_equal(in, &c->prev_in);
}

void gui_request_frame(gui_ctx *c) { c->request = 1; }
void gui_invalidate(gui_ctx *c) { c->force = 1; }

void gui_begin(gui_ctx *c, const gui_input *in) {
    c->in = *in;
    c->ncmd = 0;
    c->ntext = 0;
    c->ngroups[c->cur] = 0;
    c->open_group = -1;
    c->overflow = 0;
    c->idn = 0;
    c->hot = 0;
    c->ndamage = 0;
    c->cx = c->cy = 0;
    c->dir = GUI_VERTICAL;
}

static void add_damage(gui_ctx *c, gui_rect r) {
    gui_rect screen = {0, 0, c->width, c->height};
    r = rect_clip(r, screen);
    if (rect_empty(&r)) return;
    for (uint32_t i = 0; i < c->ndamage; i++) {
        if (rect_touch(&c->damage[i], &r)) {
            r = rect_union(c->damage[i], r);
            c->damage[i] = c->damage[--c->ndamage];
            i = (uint32_t)-1; /* rescan: the merged rectangle may touch others */
        }
    }
    if (c->ndamage == GUI_MAX_DAMAGE) {
        gui_rect all = r;
        for (uint32_t i = 0; i < c->ndamage; i++) all = rect_union(all, c->damage[i]);
        c->damage[0] = all;
        c->ndamage = 1;
        return;
    }
    c->damage[c->ndamage++] = r;
}

void gui_end(gui_ctx *c) {
    uint8_t prev = (uint8_t)(c->cur ^ 1);
    gui_rect screen = {0, 0, c->width, c->height};
    if (!c->has_prev || c->force || c->overflow) {
        add_damage(c, screen);
    } else {
        const gui_group *now = c->groups[c->cur], *old = c->groups[prev];
        uint32_t nn = c->ngroups[c->cur], no = c->ngroups[prev];
        for (uint32_t i = 0; i < nn; i++) {
            int32_t found = -1;
            for (uint32_t j = 0; j < no; j++) {
                if (old[j].id == now[i].id) { found = (int32_t)j; break; }
            }
            if (found < 0) {
                add_damage(c, now[i].bounds);
            } else if (old[found].hash != now[i].hash) {
                add_damage(c, old[found].bounds);
                add_damage(c, now[i].bounds);
            }
        }
        for (uint32_t j = 0; j < no; j++) {
            int32_t found = 0;
            for (uint32_t i = 0; i < nn; i++) {
                if (old[j].id == now[i].id) { found = 1; break; }
            }
            if (!found) add_damage(c, old[j].bounds);
        }
    }
    if (c->in.released & GUI_BUTTON_LEFT) c->active = 0;
    c->prev_in = c->in;
    c->has_prev = 1;
    c->force = 0;
    c->request = 0;
    c->cur = prev; /* the list just built becomes the previous one */
}

uint32_t gui_damage(const gui_ctx *c, gui_rect *out, uint32_t max) {
    uint32_t n = c->ndamage < max ? c->ndamage : max;
    for (uint32_t i = 0; i < n; i++) out[i] = c->damage[i];
    return n;
}

/* ---- ids ---- */

static uint32_t hash_str(uint32_t h, const char *s) {
    while (*s) h = (h ^ (uint8_t)*s++) * FNV_PRIME;
    return h;
}

static uint32_t make_id(const gui_ctx *c, const char *s) {
    uint32_t h = c->idn ? c->idstack[c->idn - 1] : FNV_BASIS;
    h = hash_str(h, s);
    return h ? h : 1; /* 0 means "none" */
}

void gui_push_id(gui_ctx *c, const char *s) {
    if (c->idn >= GUI_MAX_ID_STACK) { c->overflow = 1; return; }
    uint32_t h = c->idn ? c->idstack[c->idn - 1] : FNV_BASIS;
    c->idstack[c->idn++] = hash_str(h, s);
}

void gui_pop_id(gui_ctx *c) {
    if (c->idn) c->idn--;
}

/* ---- layout ---- */

void gui_layout(gui_ctx *c, int32_t x, int32_t y, int32_t dir) {
    c->cx = (int16_t)x;
    c->cy = (int16_t)y;
    c->dir = dir == GUI_HORIZONTAL ? GUI_HORIZONTAL : GUI_VERTICAL;
}

void gui_set_spacing(gui_ctx *c, int32_t spacing) { c->spacing = (int16_t)spacing; }

static gui_rect next_rect(gui_ctx *c, int32_t w, int32_t h) {
    gui_rect r = {c->cx, c->cy, (int16_t)w, (int16_t)h};
    if (c->dir == GUI_VERTICAL) c->cy = (int16_t)(c->cy + h + c->spacing);
    else c->cx = (int16_t)(c->cx + w + c->spacing);
    return r;
}

void gui_next_rect(gui_ctx *c, int32_t w, int32_t h, gui_rect *out) { *out = next_rect(c, w, h); }

/* ---- text ---- */

/* Decodes one UTF-8 code point; invalid bytes decode as U+FFFD one byte at a time. */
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

static int32_t cells(uint32_t cp) { return cp < 0x800 ? 1 : 2; }

int32_t gui_text_width(const char *s) {
    int32_t w = 0;
    while (*s) w += cells(utf8_next(&s)) * GUI_FONT_W;
    return w;
}

void gui_set_font(gui_ctx *c, int32_t ttf, int32_t line_h, int32_t ascent, int32_t wide, const uint8_t *adv) {
    if (ttf <= 0 || !adv || line_h <= 0) {
        c->ttf = 0;
        c->line_h = GUI_FONT_H;
        c->ascent = 14;
        c->wide = GUI_FONT_W * 2;
    } else {
        c->ttf = (uint8_t)ttf;
        c->line_h = (int16_t)line_h;
        c->ascent = (int16_t)ascent;
        c->wide = (int16_t)wide;
        for (uint32_t i = 0; i < 256; i++) c->adv[i] = adv[i];
    }
    c->force = 1;
}

void gui_set_button_style(gui_ctx *c, int32_t min_w, int32_t left) {
    c->button_min = (int16_t)min_w;
    c->button_left = left ? 1 : 0;
}

int32_t gui_text_width_c(const gui_ctx *c, const char *s) {
    if (!c->ttf) return gui_text_width(s);
    int32_t w = 0;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        w += cp < 256 ? c->adv[cp] : c->wide;
    }
    return w;
}

/* ---- recording ---- */

static int32_t group_begin(gui_ctx *c, uint32_t id) {
    uint16_t n = c->ngroups[c->cur];
    if (n >= GUI_MAX_GROUPS) { c->overflow = 1; return 0; }
    gui_group *g = &c->groups[c->cur][n];
    g->id = id;
    g->hash = FNV_BASIS;
    g->bounds.x = g->bounds.y = g->bounds.w = g->bounds.h = 0;
    g->first = c->ncmd;
    g->count = 0;
    c->open_group = n;
    return 1;
}

static void group_end(gui_ctx *c) {
    gui_group *g = &c->groups[c->cur][c->ngroups[c->cur]];
    uint32_t h = fnv(FNV_BASIS, g->id);
    for (uint32_t i = g->first; i < c->ncmd; i++) {
        const gui_cmd *m = &c->cmds[i];
        h = fnv(h, (uint32_t)m->op | ((uint32_t)m->color << 8) | ((uint32_t)m->reserved0 << 16));
        h = fnv(h, ((uint32_t)(uint16_t)m->x << 16) | (uint16_t)m->y);
        h = fnv(h, ((uint32_t)(uint16_t)m->w << 16) | (uint16_t)m->h);
        for (uint32_t k = 0; k < m->text_len; k++) h = (h ^ (uint8_t)c->text[m->text_off + k]) * FNV_PRIME;
    }
    g->hash = h;
    g->count = (uint16_t)(c->ncmd - g->first);
    c->ngroups[c->cur]++;
    c->open_group = -1;
}

static void emit(gui_ctx *c, uint8_t op, uint8_t color, gui_rect r, const char *text) {
    if (c->open_group < 0) return;
    uint32_t len = 0;
    if (text) while (text[len]) len++;
    if (c->ncmd >= GUI_MAX_CMDS || c->ntext + len > GUI_TEXT_BYTES) { c->overflow = 1; return; }
    gui_cmd *m = &c->cmds[c->ncmd++];
    m->op = op;
    m->color = color;
    m->reserved0 = op == OP_TEXT ? c->ttf : 0;
    m->reserved1 = 0;
    m->x = r.x; m->y = r.y; m->w = r.w; m->h = r.h;
    m->text_off = c->ntext;
    m->text_len = (uint16_t)len;
    for (uint32_t i = 0; i < len; i++) c->text[c->ntext++] = text[i];
    gui_group *g = &c->groups[c->cur][c->ngroups[c->cur]];
    g->bounds = rect_union(g->bounds, r);
}

/* ---- widgets ---- */

void gui_label(gui_ctx *c, const char *s) {
    uint32_t id = make_id(c, s);
    gui_rect r = next_rect(c, gui_text_width_c(c, s), c->line_h);
    if (!group_begin(c, id)) return;
    emit(c, OP_TEXT, c->theme.fg, r, s);
    group_end(c);
}

static int32_t inside(const gui_rect *r, int32_t x, int32_t y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* Hover/press bookkeeping shared by the interactive widgets. Returns 1 when
 * the widget was clicked; *state is 0 normal, 1 hot, 2 active. */
static int32_t interact(gui_ctx *c, uint32_t id, const gui_rect *r, int32_t *state) {
    int32_t hover = inside(r, c->in.mx, c->in.my);
    if (hover) {
        c->hot = id;
        if ((c->in.pressed & GUI_BUTTON_LEFT) && !c->active) c->active = id;
    }
    int32_t clicked = hover && c->active == id && (c->in.released & GUI_BUTTON_LEFT);
    *state = c->active == id && hover ? 2 : (c->hot == id ? 1 : 0);
    return clicked;
}

int32_t gui_button(gui_ctx *c, const char *s) {
    uint32_t id = make_id(c, s);
    int32_t tw = gui_text_width_c(c, s);
    int32_t bw = tw + 16 > c->button_min ? tw + 16 : c->button_min;
    gui_rect r = next_rect(c, bw, c->line_h + 8);
    int32_t state, clicked = interact(c, id, &r, &state);
    if (group_begin(c, id)) {
        uint8_t fill = state == 2 ? c->theme.active : state == 1 ? c->theme.hot : c->theme.panel;
        emit(c, OP_RECT, fill, r, 0);
        emit(c, OP_FRAME, c->theme.border, r, 0);
        gui_rect t = {(int16_t)(r.x + (c->button_left || !c->button_min ? 8 : (bw - tw) / 2)), (int16_t)(r.y + 4), (int16_t)tw, c->line_h};
        emit(c, OP_TEXT, c->theme.fg, t, s);
        group_end(c);
    }
    return clicked;
}

int32_t gui_checkbox(gui_ctx *c, const char *s, int32_t *value) {
    uint32_t id = make_id(c, s);
    int32_t tw = gui_text_width_c(c, s);
    gui_rect r = next_rect(c, 16 + 6 + tw, c->line_h);
    int32_t state, clicked = interact(c, id, &r, &state);
    if (clicked) *value = !*value;
    if (group_begin(c, id)) {
        gui_rect box = {r.x, (int16_t)(r.y + (c->line_h - 12) / 2), 12, 12};
        emit(c, OP_RECT, state == 2 ? c->theme.active : state == 1 ? c->theme.hot : c->theme.panel, box, 0);
        emit(c, OP_FRAME, c->theme.border, box, 0);
        if (*value) {
            gui_rect mark = {(int16_t)(box.x + 3), (int16_t)(box.y + 3), 6, 6};
            emit(c, OP_RECT, c->theme.accent, mark, 0);
        }
        gui_rect t = {(int16_t)(r.x + 18), r.y, (int16_t)tw, c->line_h};
        emit(c, OP_TEXT, c->theme.fg, t, s);
        group_end(c);
    }
    return clicked;
}

/* A filled rectangle at r with a 1 pixel border (border < 0: none), as one widget group named id. */
void gui_panel(gui_ctx *c, const char *id, const gui_rect *r, int32_t fill, int32_t border) {
    if (!group_begin(c, make_id(c, id))) return;
    emit(c, OP_RECT, (uint8_t)fill, *r, 0);
    if (border >= 0) emit(c, OP_FRAME, (uint8_t)border, *r, 0);
    group_end(c);
}

/* Text with its top left at (x, y) in color, as one widget group named id. Nothing is drawn for "". */
void gui_text(gui_ctx *c, const char *id, int32_t x, int32_t y, const char *s, int32_t color) {
    gui_rect r = {(int16_t)x, (int16_t)y, (int16_t)gui_text_width_c(c, s), c->line_h};
    if (!group_begin(c, make_id(c, id))) return;
    if (*s) emit(c, OP_TEXT, (uint8_t)color, r, s);
    group_end(c);
}

/* ---- software renderer ---- */

static void fill(gui_surface *s, gui_rect r, gui_rect clip, uint8_t color) {
    r = rect_clip(r, clip);
    for (int32_t y = r.y; y < r.y + r.h; y++) {
        uint8_t *row = s->pixels + (int64_t)y * s->stride;
        for (int32_t x = r.x; x < r.x + r.w; x++) row[x] = color;
    }
}

static void draw_text(const char *text, const uint8_t *font, gui_surface *s, const gui_cmd *m, gui_rect clip) {
    const char *p = text + m->text_off;
    const char *end = p + m->text_len;
    int32_t x = m->x;
    while (p < end) {
        uint32_t cp = utf8_next(&p);
        int32_t n = cells(cp);
        if (cp < 256 && font && x < clip.x + clip.w && x + GUI_FONT_W > clip.x) {
            const uint8_t *glyph = font + cp * GUI_FONT_H;
            for (int32_t row = 0; row < GUI_FONT_H; row++) {
                int32_t y = m->y + row;
                if (y < clip.y || y >= clip.y + clip.h) continue;
                uint8_t bits = glyph[row];
                for (int32_t col = 0; col < GUI_FONT_W; col++) {
                    int32_t px = x + col;
                    if ((bits & (0x80u >> col)) && px >= clip.x && px < clip.x + clip.w)
                        s->pixels[(int64_t)y * s->stride + px] = m->color;
                }
            }
        }
        x += n * GUI_FONT_W;
    }
}

void gui_exec(const gui_cmd *cmds, uint32_t n, const char *text, const uint8_t *font, gui_surface *s,
              const gui_rect *clip_in) {
    gui_rect screen = {0, 0, (int16_t)s->width, (int16_t)s->height};
    gui_rect clip = clip_in ? rect_clip(*clip_in, screen) : screen;
    if (rect_empty(&clip)) return;
    for (uint32_t i = 0; i < n; i++) {
        const gui_cmd *m = &cmds[i];
        gui_rect r = {m->x, m->y, m->w, m->h};
        if (!rect_touch(&r, &clip)) continue;
        if (m->op == OP_RECT) {
            fill(s, r, clip, m->color);
        } else if (m->op == OP_FRAME) {
            gui_rect top = {r.x, r.y, r.w, 1}, bot = {r.x, (int16_t)(r.y + r.h - 1), r.w, 1};
            gui_rect lef = {r.x, r.y, 1, r.h}, rig = {(int16_t)(r.x + r.w - 1), r.y, 1, r.h};
            fill(s, top, clip, m->color);
            fill(s, bot, clip, m->color);
            fill(s, lef, clip, m->color);
            fill(s, rig, clip, m->color);
        } else if (m->op == OP_TEXT) {
            draw_text(text, font, s, m, clip);
        }
    }
}

void gui_render(const gui_ctx *c, gui_surface *s, const gui_rect *clip_in) {
    gui_rect screen = {0, 0, (int16_t)imin(c->width, s->width), (int16_t)imin(c->height, s->height)};
    gui_rect clip = clip_in ? rect_clip(*clip_in, screen) : screen;
    if (rect_empty(&clip)) return;
    fill(s, clip, clip, c->theme.bg);
    gui_exec(c->cmds, c->ncmd, c->text, c->font, s, &clip);
}
