#ifndef GUISRV_FONT_H
#define GUISRV_FONT_H
/* TrueType fonts for the display server (doc/spec_Foundation_gui.md §6.5).
 *
 * /etc/gui.conf lists the fonts. stb_truetype renders a glyph into an 8-bit alpha cell; the cells live in an
 * atlas at the top of the SGC window pool (VRAM) and the SGC's BLIT command draws them. ASCII (0x21..0x7E)
 * is rendered when a session opens and stays; every other code point is rendered when it is first drawn
 * (JIT) into a slot that is recycled least-recently-used. Each slot keeps the glyph's metrics. */
#include <foundation/fnd.h>

#define FONT_MAX 4u /* font ids 1..FONT_MAX; id 0 is the SGC's Unifont */

typedef struct font_glyph {
    uint32_t src;    /* VRAM offset of the alpha cell (BLIT source) */
    int16_t adv;     /* advance width in pixels */
    int16_t xoff;    /* bitmap left edge relative to the pen */
    int16_t yoff;    /* bitmap top edge relative to the top of the line */
    uint16_t w, h;   /* bitmap size; 0 for a glyph without ink */
    uint16_t stride; /* bytes per bitmap row in the atlas */
} font_glyph;

/* Reads /etc/gui.conf and loads the fonts. Returns the number of fonts (0: none, the Unifont is used). */
uint32_t font_init(void);
/* Bytes at the top of the window pool that the atlas takes (0 without fonts). */
uint32_t font_atlas_bytes(void);
/* The atlas is empty and its ASCII glyphs are rendered into VRAM through sgc. */
void font_session_begin(fnd_handle sgc);
void font_session_end(void);
/* Line height and ascent (pixels below the line top where the baseline is). 0 when id is not a loaded font. */
int32_t font_metrics(uint32_t id, int32_t *ascent);
/* The glyph for cp, rendered now when it is not cached. Returns 0 when the font is not usable. */
int32_t font_glyph_get(uint32_t id, uint32_t cp, font_glyph *out);
/* Advance of cp: from the cache, or from the font's metrics without rendering (the result is not cached). */
int32_t font_advance(uint32_t id, uint32_t cp);
/* The font the desktop applications use (`ui_font <id>` in gui.conf; the lowest loaded id by default); 0 when
 * none is loaded. */
uint32_t font_ui(void);
/* The pixel size the font was configured with (an em; the advance of a code point without a table entry). */
int32_t font_px(uint32_t id);
/* Counters (tests): glyphs rendered since the session began, cache hits. */
void font_stats(uint32_t *rendered, uint32_t *hits);
#endif
