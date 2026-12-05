#ifndef FOUNDATION_LIBTCON_H
#define FOUNDATION_LIBTCON_H
#include <foundation/fnd.h>

/* libtcon ("terminal controller"): the WAL "tcon" 1.0 (/lib/tcon.1.wal), a
 * curses-like screen over the console (doc/spec_Foundation_API.md "libtcon").
 * Programs import both "fnd" and "tcon".
 *
 * Drawing goes into a back buffer; tcon_refresh sends only the cells that
 * differ from what the screen shows, as ANSI sequences. tcon_scroll moves
 * rows with CSI L / M, so that scrolling costs a few bytes. Nothing is read
 * back from the console. */

/* An attribute: foreground and background, ANSI colors 0..15. */
#define TCON_ATTR(fg, bg) ((uint32_t)(fg) | (uint32_t)(bg) << 4)
#define TCON_FG(attr) ((attr) & 15u)
#define TCON_BG(attr) ((attr) >> 4 & 15u)

enum {
    TCON_BLACK, TCON_RED, TCON_GREEN, TCON_YELLOW, TCON_BLUE, TCON_MAGENTA, TCON_CYAN, TCON_WHITE,
    TCON_GRAY, TCON_BRIGHT_RED, TCON_BRIGHT_GREEN, TCON_BRIGHT_YELLOW, TCON_BRIGHT_BLUE,
    TCON_BRIGHT_MAGENTA, TCON_BRIGHT_CYAN, TCON_BRIGHT_WHITE
};

typedef struct tcon tcon;

/* Takes the screen: reads its size and display mode, sets the console to
 * FND_CON_RAW_NOBREAK (Ctrl+C is a key) and clears it. */
fnd_status tcon_open(tcon **out);
/* Clears the screen, restores colors, cursor and LINE mode, frees t. */
void tcon_close(tcon *t);

uint32_t tcon_cols(const tcon *t);
uint32_t tcon_rows(const tcon *t);
/* 1 if the display shows double width characters (8x16 mode). */
uint32_t tcon_has_wide(const tcon *t);
/* Cells a Unicode scalar takes: 1 or 2, the same in every display mode. */
uint32_t tcon_width(const tcon *t, uint32_t cp);

/* Drawing. Positions are 0-based; what falls outside the screen is clipped.
 * Control characters are drawn as '?'. */
/* One character; returns its width. A wide one that does not fit becomes a blank. */
uint32_t tcon_put(tcon *t, uint32_t row, uint32_t col, uint32_t cp, uint32_t attr);
/* UTF-8 text; returns the cells used. */
uint32_t tcon_print(tcon *t, uint32_t row, uint32_t col, const char *text, uint32_t attr);
/* n copies of a 1 cell character. */
void tcon_fill(tcon *t, uint32_t row, uint32_t col, uint32_t n, uint32_t cp, uint32_t attr);

/* Where the cursor rests after a refresh. visible = 0 hides it. */
void tcon_cursor(tcon *t, uint32_t row, uint32_t col, uint32_t visible);

/* Moves the rows [top, bottom) up by lines (down if negative), both on the
 * screen and in the back buffer; the rows that come in are blank in attr.
 * Rows outside the range do not change. */
void tcon_scroll(tcon *t, uint32_t top, uint32_t bottom, int32_t lines, uint32_t attr);

/* Sends the changes. */
fnd_status tcon_refresh(tcon *t);
/* Forget what the screen shows: the next refresh draws everything. */
void tcon_invalidate(tcon *t);

/* UTF-8 helpers shared with users of the library. */
/* Decodes one scalar of [s, s + len), len > 0; returns the bytes used. A
 * byte that does not start a valid sequence is U+FFFD of 1 byte. */
uint32_t tcon_utf8_decode(const char *s, uint32_t len, uint32_t *cp);
/* Writes 1..4 bytes; returns how many. */
uint32_t tcon_utf8_encode(uint32_t cp, char *out);

#endif
