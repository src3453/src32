/* TrueType fonts for the display server: see font.h. stb_truetype is compiled in (no WAL). */
#include <math.h>
#include <stddef.h>
#include "stb_rect_pack.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include <foundation/sgc.h>
#include "font.h"

#define CONF_PATH "/etc/gui.conf"
#define CONF_MAX 2048u
#define SIZE_MIN 8
#define SIZE_MAX 40 /* a cell then stays within one IPC message (4096 bytes) */
#define ASCII_FIRST 0x21u
#define ASCII_COUNT 94u
#define ATLAS_DEFAULT_KIB 256u
#define ATLAS_MAX_KIB 1024u

struct slot {
    uint32_t cp;    /* 0: free */
    uint32_t stamp; /* last use, for LRU */
    int16_t adv, xoff, yoff;
    uint16_t w, h;
};

struct fontent {
    stbtt_fontinfo info;
    uint8_t *file;
    float scale;
    int32_t ascent, line;
    uint16_t cell_w, cell_h, cell_bytes;
    uint32_t base;     /* VRAM offset of slot 0 */
    uint32_t nslots, pinned;
    struct slot *slots;
    int16_t ascii_adv[128];
    uint32_t clock;
    uint8_t ok;
    int32_t px;
};

static struct fontent fonts[FONT_MAX];
static uint32_t nfonts, atlas_bytes;
static fnd_handle sgch;
static uint32_t n_rendered, n_hits, ui_id;
static uint32_t no_aa; /* gui.conf `antialias 0`: glyph coverage is thresholded to 0 or 255 */
static uint8_t cell[4096] __attribute__((aligned(4)));
static uint8_t stage[4096] __attribute__((aligned(4)));
static uint32_t stage_at, stage_len;

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static uint32_t parse_uint(const char **p) {
    uint32_t v = 0;
    while (**p >= '0' && **p <= '9') v = v * 10u + (uint32_t)(*(*p)++ - '0');
    return v;
}

static int match_word(const char **p, const char *word) {
    const char *s = *p;
    while (*word) if (*s++ != *word++) return 0;
    if (*s && !is_space(*s)) return 0;
    while (is_space(*s)) ++s;
    *p = s;
    return 1;
}

static int load_font(struct fontent *f, const char *path, int32_t size) {
    fnd_handle h;
    if (fnd_file_open(path, FND_OPEN_READ, 0, &h) != FND_OK) return 0;
    fnd_stat_t st;
    uint32_t got = 0;
    int ok = fnd_stream_stat(h, &st) == FND_OK && !st.size_hi && st.size_lo >= 64u;
    if (ok && !(f->file = fnd_mem_alloc(st.size_lo))) ok = 0;
    if (ok) ok = fnd_read(h, f->file, st.size_lo, &got) == FND_OK && got == st.size_lo;
    fnd_close(h);
    if (!ok) { if (f->file) fnd_mem_free(f->file); f->file = 0; return 0; }
    int off = stbtt_GetFontOffsetForIndex(f->file, 0);
    if (off < 0 || !stbtt_InitFont(&f->info, f->file, off)) {
        fnd_mem_free(f->file);
        f->file = 0;
        return 0;
    }
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    f->px = size;
    f->scale = stbtt_ScaleForPixelHeight(&f->info, (float)size);
    f->ascent = (int32_t)(asc * f->scale + 0.5f);
    f->line = (int32_t)((asc - desc + gap) * f->scale + 0.5f);
    int32_t below = (int32_t)(-desc * f->scale + 0.5f);
    f->cell_w = (uint16_t)(size + size / 4 + 1);
    f->cell_h = (uint16_t)(f->ascent + below + 2);
    if (f->cell_h > 2 * size) f->cell_h = (uint16_t)(2 * size);
    if ((uint32_t)f->cell_w * f->cell_h > sizeof cell) return 0;
    f->cell_bytes = (uint16_t)(((uint32_t)f->cell_w * f->cell_h + 3u) & ~3u);
    for (uint32_t cp = 0x20; cp < 0x7Fu; ++cp) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&f->info, (int)cp, &adv, &lsb);
        f->ascii_adv[cp] = (int16_t)(adv * f->scale + 0.5f);
    }
    return 1;
}

uint32_t font_init(void) {
    nfonts = 0;
    atlas_bytes = 0;
    fnd_handle h;
    static char conf[CONF_MAX + 1];
    uint32_t got = 0;
    if (fnd_file_open(CONF_PATH, FND_OPEN_READ, 0, &h) != FND_OK) return 0;
    fnd_read(h, conf, CONF_MAX, &got);
    fnd_close(h);
    conf[got] = 0;
    uint32_t atlas_kib = ATLAS_DEFAULT_KIB, ui_want = 0, jit_only = 0;
    ui_id = 0;
    no_aa = 0;
    struct { uint32_t id; int32_t size; char path[96]; } want[FONT_MAX];
    uint32_t nwant = 0;
    for (const char *p = conf; *p;) {
        while (is_space(*p)) ++p;
        if (*p == '#' || *p == '\n') { while (*p && *p != '\n') ++p; if (*p) ++p; continue; }
        if (match_word(&p, "atlas")) {
            atlas_kib = parse_uint(&p);
        } else if (match_word(&p, "antialias")) {
            no_aa = parse_uint(&p) ? 0u : 1u; /* antialias 0: hard-edged glyphs */
        } else if (match_word(&p, "jit_only")) {
            jit_only = parse_uint(&p); /* 1: no ASCII pre-render at session start; every glyph is drawn on first use */
        } else if (match_word(&p, "ui_font")) {
            ui_want = parse_uint(&p);
        } else if (match_word(&p, "font")) {
            uint32_t id = parse_uint(&p);
            while (is_space(*p)) ++p;
            uint32_t n = 0;
            char path[96];
            while (*p && *p != '\n' && !is_space(*p) && n < sizeof path - 1u) path[n++] = *p++;
            path[n] = 0;
            while (is_space(*p)) ++p;
            int32_t size = (int32_t)parse_uint(&p);
            if (id >= 1u && id <= FONT_MAX && size >= SIZE_MIN && size <= SIZE_MAX && n && nwant < FONT_MAX) {
                want[nwant].id = id;
                want[nwant].size = size;
                for (uint32_t i = 0; i <= n; ++i) want[nwant].path[i] = path[i];
                ++nwant;
            }
        }
        while (*p && *p != '\n') ++p;
    }
    if (!nwant) return 0;
    if (atlas_kib < 16u) atlas_kib = 16u;
    if (atlas_kib > ATLAS_MAX_KIB) atlas_kib = ATLAS_MAX_KIB;
    uint32_t total = atlas_kib * 1024u, share = (total / nwant) & ~3u;
    for (uint32_t i = 0; i < nwant; ++i) {
        struct fontent *f = &fonts[want[i].id - 1u];
        if (f->ok || !load_font(f, want[i].path, want[i].size)) continue;
        f->nslots = share / f->cell_bytes;
        f->pinned = !jit_only && f->nslots >= ASCII_COUNT + 16u ? ASCII_COUNT : 0;
        f->slots = fnd_mem_alloc(f->nslots * (uint32_t)sizeof *f->slots);
        if (!f->nslots || !f->slots) { if (f->slots) fnd_mem_free(f->slots); f->slots = 0; continue; }
        f->base = FND_SGC_TARGET_POOL_END - total + i * share;
        f->ok = 1;
        ++nfonts;
    }
    atlas_bytes = nfonts ? total : 0;
    if (ui_want >= 1u && ui_want <= FONT_MAX && fonts[ui_want - 1u].ok) ui_id = ui_want;
    for (uint32_t id = 1; !ui_id && id <= FONT_MAX; ++id)
        if (fonts[id - 1u].ok) ui_id = id;
    return nfonts;
}

uint32_t font_atlas_bytes(void) { return atlas_bytes; }

static void stage_flush(void) {
    if (stage_len) fnd_sgc_pool_write(sgch, stage_at, stage, stage_len);
    stage_len = 0;
}

/* Writes one cell of `bytes` to VRAM `at`, joining it to the previous one when contiguous. */
static void upload(uint32_t at, const uint8_t *data, uint32_t bytes, int join) {
    if (!join) {
        stage_flush();
        fnd_sgc_pool_write(sgch, at, data, bytes);
        return;
    }
    if (stage_len && (stage_at + stage_len != at || stage_len + bytes > sizeof stage)) stage_flush();
    if (!stage_len) stage_at = at;
    for (uint32_t i = 0; i < bytes; ++i) stage[stage_len + i] = data[i];
    stage_len += bytes;
}

/* Renders cp into slot `s` of f. */
static void render(struct fontent *f, uint32_t s, uint32_t cp, int join) {
    struct slot *sl = &f->slots[s];
    for (uint32_t i = 0; i < f->cell_bytes; ++i) cell[i] = 0;
    int x0, y0, x1, y1, adv, lsb;
    stbtt_GetCodepointHMetrics(&f->info, (int)cp, &adv, &lsb);
    stbtt_GetCodepointBitmapBox(&f->info, (int)cp, f->scale, f->scale, &x0, &y0, &x1, &y1);
    int32_t w = x1 - x0, h = y1 - y0, top = f->ascent + y0;
    int32_t left = x0;
    if (top < 0) { top = 0; }
    if (w > 0 && h > 0) {
        if (w > f->cell_w) w = f->cell_w;
        if (top + h > f->cell_h) h = f->cell_h - top;
        if (h > 0) {
            stbtt_MakeCodepointBitmap(&f->info, cell, w, h, f->cell_w, f->scale, f->scale, (int)cp);
            if (no_aa)
                for (int32_t y = 0; y < h; ++y)
                    for (int32_t x = 0; x < w; ++x) cell[y * f->cell_w + x] = cell[y * f->cell_w + x] >= 128u ? 255u : 0u;
        } else w = 0;
    } else {
        w = h = 0;
    }
    sl->cp = cp;
    sl->adv = (int16_t)(adv * f->scale + 0.5f);
    sl->xoff = (int16_t)left;
    sl->yoff = (int16_t)top;
    sl->w = (uint16_t)w;
    sl->h = (uint16_t)h;
    sl->stamp = ++f->clock;
    upload(f->base + s * f->cell_bytes, cell, f->cell_bytes, join);
    ++n_rendered;
}

void font_session_begin(fnd_handle sgc) {
    sgch = sgc;
    n_rendered = n_hits = 0;
    for (uint32_t id = 0; id < FONT_MAX; ++id) {
        struct fontent *f = &fonts[id];
        if (!f->ok) continue;
        for (uint32_t s = 0; s < f->nslots; ++s) f->slots[s].cp = 0;
        for (uint32_t s = 0; s < f->pinned; ++s) render(f, s, ASCII_FIRST + s, 1);
        stage_flush();
    }
}

void font_session_end(void) {
    stage_len = 0;
    sgch = 0;
}

static struct fontent *font_of(uint32_t id) {
    return id >= 1u && id <= FONT_MAX && fonts[id - 1u].ok ? &fonts[id - 1u] : 0;
}

int32_t font_metrics(uint32_t id, int32_t *ascent) {
    struct fontent *f = font_of(id);
    if (!f) return 0;
    if (ascent) *ascent = f->ascent;
    return f->line;
}

static void fill(const struct fontent *f, uint32_t s, font_glyph *out) {
    const struct slot *sl = &f->slots[s];
    out->src = f->base + s * f->cell_bytes;
    out->adv = sl->adv;
    out->xoff = sl->xoff;
    out->yoff = sl->yoff;
    out->w = sl->w;
    out->h = sl->h;
    out->stride = f->cell_w;
}

int32_t font_glyph_get(uint32_t id, uint32_t cp, font_glyph *out) {
    struct fontent *f = font_of(id);
    if (!f || !sgch) return 0;
    if (cp >= ASCII_FIRST && cp < ASCII_FIRST + f->pinned) {
        ++n_hits;
        fill(f, cp - ASCII_FIRST, out);
        return 1;
    }
    uint32_t victim = f->pinned, oldest = 0xFFFFFFFFu;
    for (uint32_t s = f->pinned; s < f->nslots; ++s) {
        struct slot *sl = &f->slots[s];
        if (sl->cp == cp) {
            sl->stamp = ++f->clock;
            ++n_hits;
            fill(f, s, out);
            return 1;
        }
        if (!sl->cp) { victim = s; oldest = 0; }
        else if (sl->stamp < oldest) { victim = s; oldest = sl->stamp; }
    }
    render(f, victim, cp, 0);
    fill(f, victim, out);
    return 1;
}

int32_t font_advance(uint32_t id, uint32_t cp) {
    struct fontent *f = font_of(id);
    if (!f) return 0;
    if (cp >= 0x20u && cp < 0x7Fu) return f->ascii_adv[cp];
    for (uint32_t s = f->pinned; s < f->nslots; ++s)
        if (f->slots[s].cp == cp) return f->slots[s].adv;
    int adv, lsb;
    stbtt_GetCodepointHMetrics(&f->info, (int)cp, &adv, &lsb);
    return (int32_t)(adv * f->scale + 0.5f);
}

uint32_t font_ui(void) { return ui_id; }

int32_t font_px(uint32_t id) {
    struct fontent *f = font_of(id);
    return f ? f->px : 0;
}

void font_stats(uint32_t *rendered, uint32_t *hits) {
    if (rendered) *rendered = n_rendered;
    if (hits) *hits = n_hits;
}
