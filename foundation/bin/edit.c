/* /bin/edit: a screen editor with micro-like keys on libtcon
 * (doc/spec_Foundation_edit.md). This file is the screen and the keys; the
 * text is in editor/buffer.c and the highlighting in editor/syntax.c. */
#include "cmd.h"
#include "edit.h"

#define TABS 16u
#define TAB_STOP 4u
#define MAX_ROWS 64u
#define HL_LIMIT 8192u /* longer lines are not highlighted */
#define QUERY_CAP 128u

#define A_TEXT TCON_ATTR(TCON_WHITE, TCON_BLACK)
#define A_GUTTER TCON_ATTR(TCON_GRAY, TCON_BLACK)
#define A_BAR TCON_ATTR(TCON_BLACK, TCON_WHITE)
#define A_BAR_OFF TCON_ATTR(TCON_BRIGHT_WHITE, TCON_GRAY)
#define A_HINT TCON_ATTR(TCON_BRIGHT_CYAN, TCON_BLACK)
#define A_CONTROL TCON_ATTR(TCON_GRAY, TCON_BLACK)
#define SELECT_BG TCON_BLUE

static const uint8_t hl_color[HL_COUNT] = {TCON_WHITE, TCON_BRIGHT_YELLOW, TCON_BRIGHT_CYAN,
                                           TCON_BRIGHT_GREEN, TCON_BRIGHT_MAGENTA, TCON_GRAY,
                                           TCON_BRIGHT_RED};

static tcon *screen;
static uint32_t cols, rows, text_rows;
static buffer_t *tabs[TABS];
static uint32_t tab_count, current;
static buffer_t *buf; /* tabs[current] */
static int quit_all;

static char message[160];
static char *clip;
static uint32_t clip_len, clip_cap;
static char query[QUERY_CAP], replacement[QUERY_CAP];

static uint32_t group, typing_group;
static pos_t typing_at;
static int typed_space;

/* What each text row shows, to redraw only rows that changed. */
typedef struct {
    uint32_t ver, number, left, sel_from, sel_to, state, shape;
} row_t;
static row_t shown[MAX_ROWS];
static uint8_t hl[HL_LIMIT];

/* ---- small helpers ---- */

static uint32_t append(char *out, uint32_t cap, uint32_t n, const char *s) {
    while (*s && n + 1u < cap)
        out[n++] = *s++;
    out[n] = 0;
    return n;
}

static uint32_t append_number(char *out, uint32_t cap, uint32_t n, uint32_t value) {
    char digits[11];
    uint32_t len = 10;
    digits[10] = 0;
    do {
        digits[--len] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    return append(out, cap, n, digits + len);
}

static void say(const char *a, const char *b) {
    uint32_t n = append(message, sizeof message, 0, a);
    append(message, sizeof message, n, b);
}

static line_t *line(uint32_t y) { return buf->lines[y]; }
static int pos_less(pos_t a, pos_t b) { return a.y < b.y || (a.y == b.y && a.x < b.x); }
static int pos_equal(pos_t a, pos_t b) { return a.y == b.y && a.x == b.x; }

static uint32_t decode_at(const line_t *l, uint32_t x, uint32_t *cp) {
    return tcon_utf8_decode(l->data + x, l->len - x, cp);
}

/* Cells the scalar takes when it starts at display column col. */
static uint32_t cell_width(uint32_t cp, uint32_t col) {
    if (cp == '\t')
        return TAB_STOP - col % TAB_STOP;
    return tcon_width(screen, cp);
}

static uint32_t column_of(const line_t *l, uint32_t x) {
    uint32_t col = 0;
    for (uint32_t i = 0; i < x && i < l->len;) {
        uint32_t cp;
        i += decode_at(l, i, &cp);
        col += cell_width(cp, col);
    }
    return col;
}

/* The byte offset of the character at display column want, or the end. */
static uint32_t offset_at(const line_t *l, uint32_t want) {
    uint32_t col = 0, i = 0;
    while (i < l->len) {
        uint32_t cp, n = decode_at(l, i, &cp), w = cell_width(cp, col);
        if (col + w > want)
            break;
        col += w;
        i += n;
    }
    return i;
}

static uint32_t next_offset(const line_t *l, uint32_t x) {
    uint32_t cp;
    return x < l->len ? x + decode_at(l, x, &cp) : x;
}

static uint32_t prev_offset(const line_t *l, uint32_t x) {
    if (!x)
        return 0;
    uint32_t i = x - 1u;
    while (i && x - i < 4u && ((uint8_t)l->data[i] & 0xC0u) == 0x80u)
        --i;
    uint32_t cp;
    return i + decode_at(l, i, &cp) == x ? i : x - 1u;
}

static uint32_t gutter_width(void) {
    uint32_t digits = 1;
    for (uint32_t n = buf->count; n >= 10u; n /= 10u)
        ++digits;
    return (digits < 3u ? 3u : digits) + 1u;
}

/* ---- selection ---- */

static int selection(pos_t *from, pos_t *to) {
    if (!buf->selecting || pos_equal(buf->anchor, buf->cursor))
        return 0;
    int forward = pos_less(buf->anchor, buf->cursor);
    *from = forward ? buf->anchor : buf->cursor;
    *to = forward ? buf->cursor : buf->anchor;
    return 1;
}

/* Cursor movement: with Shift it extends the selection. */
static void move_to(pos_t p, uint32_t mods, int keep_column) {
    if (mods & FND_MOD_SHIFT) {
        if (!buf->selecting) {
            buf->anchor = buf->cursor;
            buf->selecting = 1;
        }
    } else {
        buf->selecting = 0;
    }
    buf->cursor = p;
    if (!keep_column)
        buf->want_col = column_of(line(p.y), p.x);
    typing_group = 0;
}

static void set_cursor(pos_t p) {
    if (p.y >= buf->count)
        p.y = buf->count - 1u;
    if (p.x > line(p.y)->len)
        p.x = line(p.y)->len;
    move_to(p, 0, 0);
}

static void vertical(int32_t delta, uint32_t mods) {
    int32_t y = (int32_t)buf->cursor.y + delta;
    pos_t p;
    p.y = y < 0 ? 0u : (uint32_t)y >= buf->count ? buf->count - 1u : (uint32_t)y;
    p.x = offset_at(line(p.y), buf->want_col);
    move_to(p, mods, 1);
}

static int char_class(const line_t *l, uint32_t x) {
    int c = (uint8_t)l->data[x];
    if (c == ' ' || c == '\t')
        return 0;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80)
        return 1;
    return 2;
}

static pos_t word_right(pos_t p) {
    line_t *l = line(p.y);
    if (p.x == l->len) {
        if (p.y + 1u < buf->count)
            ++p.y, p.x = 0;
        return p;
    }
    while (p.x < l->len && !char_class(l, p.x))
        ++p.x;
    if (p.x < l->len) {
        int kind = char_class(l, p.x);
        while (p.x < l->len && char_class(l, p.x) == kind)
            ++p.x;
    }
    return p;
}

static pos_t word_left(pos_t p) {
    if (!p.x) {
        if (p.y)
            --p.y, p.x = line(p.y)->len;
        return p;
    }
    line_t *l = line(p.y);
    while (p.x && !char_class(l, p.x - 1u))
        --p.x;
    if (p.x) {
        int kind = char_class(l, p.x - 1u);
        while (p.x && char_class(l, p.x - 1u) == kind)
            --p.x;
    }
    return p;
}

/* ---- edits ---- */

static void no_memory(void) { say("Out of memory", ""); }

static int delete_range(pos_t from, pos_t to, uint32_t g) {
    if (!buf_delete(buf, from, to, g)) {
        no_memory();
        return 0;
    }
    set_cursor(from);
    return 1;
}

static int delete_selection(uint32_t g) {
    pos_t from, to;
    if (!selection(&from, &to))
        return 0;
    delete_range(from, to, g);
    return 1;
}

static void insert_text(const char *text, uint32_t len, uint32_t g) {
    pos_t end;
    if (!buf_insert(buf, buf->cursor, text, len, g, &end))
        no_memory();
    else
        set_cursor(end);
}

/* A run of typed characters undoes as one word. */
static void type_char(uint32_t cp) {
    char text[4];
    uint32_t len = tcon_utf8_encode(cp, text);
    int space = cp == ' ';
    uint32_t g = typing_group;
    if (buf->selecting || !g || !pos_equal(typing_at, buf->cursor) || (space && !typed_space))
        g = ++group;
    delete_selection(g);
    insert_text(text, len, g);
    typing_group = g;
    typing_at = buf->cursor;
    typed_space = space;
}

static uint32_t indent_of(const line_t *l) {
    uint32_t n = 0;
    while (n < l->len && (l->data[n] == ' ' || l->data[n] == '\t'))
        ++n;
    return n;
}

static void enter(void) {
    uint32_t g = ++group;
    delete_selection(g);
    char text[81];
    uint32_t n = indent_of(line(buf->cursor.y));
    if (n > buf->cursor.x)
        n = buf->cursor.x;
    if (n > sizeof text - 1u)
        n = sizeof text - 1u;
    text[0] = '\n';
    ed_copy(text + 1, line(buf->cursor.y)->data, n);
    insert_text(text, n + 1u, g);
}

/* Spaces if the file already indents with them, else a tab. */
static int uses_spaces(void) {
    for (uint32_t y = 0; y < buf->count && y < 200u; ++y) {
        if (line(y)->len && line(y)->data[0] == '\t')
            return 0;
        if (line(y)->len > 3u && line(y)->data[0] == ' ' && line(y)->data[1] == ' ' &&
            line(y)->data[2] != '*')
            return 1;
    }
    return 0;
}

/* Indents (direction 1) or unindents the lines of the selection. */
static void shift_block(int indent) {
    pos_t from, to, cursor = buf->cursor, anchor = buf->anchor;
    uint32_t selecting = buf->selecting;
    if (!selection(&from, &to))
        from = to = buf->cursor;
    else if (!to.x && to.y > from.y)
        --to.y;
    int spaces = uses_spaces();
    uint32_t g = ++group;
    for (uint32_t y = from.y; y <= to.y; ++y) {
        pos_t at = {y, 0}, end;
        int32_t moved = 0;
        if (indent) {
            if (!line(y)->len)
                continue;
            moved = spaces ? (int32_t)TAB_STOP : 1;
            if (!buf_insert(buf, at, spaces ? "    " : "\t", (uint32_t)moved, g, &end)) {
                no_memory();
                break;
            }
        } else {
            uint32_t n = 0;
            if (line(y)->len && line(y)->data[0] == '\t')
                n = 1;
            else
                while (n < TAB_STOP && n < line(y)->len && line(y)->data[n] == ' ')
                    ++n;
            pos_t stop = {y, n};
            if (!buf_delete(buf, at, stop, g)) {
                no_memory();
                break;
            }
            moved = -(int32_t)n;
        }
        if (cursor.y == y)
            cursor.x = (int32_t)cursor.x + moved < 0 ? 0u : (uint32_t)((int32_t)cursor.x + moved);
        if (anchor.y == y)
            anchor.x = (int32_t)anchor.x + moved < 0 ? 0u : (uint32_t)((int32_t)anchor.x + moved);
    }
    set_cursor(cursor);
    buf->anchor = anchor;
    buf->selecting = selecting;
}

static void tab_key(uint32_t mods) {
    pos_t from, to;
    if (mods & FND_MOD_SHIFT) {
        shift_block(0);
    } else if (selection(&from, &to) && from.y != to.y) {
        shift_block(1);
    } else if (uses_spaces()) {
        uint32_t g = ++group;
        delete_selection(g);
        uint32_t col = column_of(line(buf->cursor.y), buf->cursor.x);
        insert_text("    ", TAB_STOP - col % TAB_STOP, g);
    } else {
        uint32_t g = ++group;
        delete_selection(g);
        insert_text("\t", 1, g);
    }
}

static void backspace(uint32_t mods) {
    uint32_t g = ++group;
    if (delete_selection(g))
        return;
    pos_t to = buf->cursor, from = to;
    if (mods & FND_MOD_CTRL)
        from = word_left(to);
    else if (to.x)
        from.x = prev_offset(line(to.y), to.x);
    else if (to.y)
        from.y = to.y - 1u, from.x = line(from.y)->len;
    delete_range(from, to, g);
}

static void delete_forward(uint32_t mods) {
    uint32_t g = ++group;
    if (delete_selection(g))
        return;
    pos_t from = buf->cursor, to = from;
    if (mods & FND_MOD_CTRL)
        to = word_right(from);
    else if (from.x < line(from.y)->len)
        to.x = next_offset(line(from.y), from.x);
    else if (from.y + 1u < buf->count)
        to.y = from.y + 1u, to.x = 0;
    delete_range(from, to, g);
}

/* The current line with its newline, as a range; on the last line the newline
 * before it, so that cutting it removes the line. */
static void line_range(uint32_t y, pos_t *from, pos_t *to) {
    from->y = to->y = y;
    from->x = 0;
    to->x = line(y)->len;
    if (y + 1u < buf->count) {
        to->y = y + 1u;
        to->x = 0;
    }
}

static int set_clip(pos_t from, pos_t to, int add_newline) {
    uint32_t len = buf_extract(buf, from, to, 0), need = len + 1u;
    if (need > clip_cap) {
        uint32_t cap;
        char *fresh = ed_alloc(need, &cap);
        if (!fresh) {
            no_memory();
            return 0;
        }
        ed_free(clip, clip_cap);
        clip = fresh;
        clip_cap = cap;
    }
    buf_extract(buf, from, to, clip);
    clip_len = len;
    if (add_newline && (!len || clip[len - 1u] != '\n'))
        clip[clip_len++] = '\n';
    return 1;
}

static void copy(void) {
    pos_t from, to;
    if (selection(&from, &to)) {
        if (set_clip(from, to, 0))
            say("Copied", "");
        return;
    }
    line_range(buf->cursor.y, &from, &to);
    if (set_clip(from, to, 1))
        say("Copied line", "");
}

/* Removes the current line, whether or not it is the last. */
static void remove_line(uint32_t g) {
    pos_t from, to;
    line_range(buf->cursor.y, &from, &to);
    if (from.y == to.y && from.y) { /* the last line */
        from.y -= 1u;
        from.x = line(from.y)->len;
    }
    delete_range(from, to, g);
}

static void cut(int whole_line) {
    pos_t from, to;
    uint32_t g = ++group;
    if (!whole_line && selection(&from, &to)) {
        if (set_clip(from, to, 0)) {
            delete_range(from, to, g);
            say("Cut", "");
        }
        return;
    }
    line_range(buf->cursor.y, &from, &to);
    if (set_clip(from, to, 1)) {
        remove_line(g);
        say("Cut line", "");
    }
}

static void paste(void) {
    if (!clip_len) {
        say("The clipboard is empty", "");
        return;
    }
    uint32_t g = ++group;
    delete_selection(g);
    insert_text(clip, clip_len, g);
}

static void duplicate(void) {
    pos_t from = {buf->cursor.y, 0}, to = {buf->cursor.y, line(buf->cursor.y)->len}, end;
    uint32_t len = to.x + 1u, cap;
    char *text = ed_alloc(len, &cap);
    if (!text) {
        no_memory();
        return;
    }
    text[0] = '\n';
    buf_extract(buf, from, to, text + 1);
    if (!buf_insert(buf, to, text, len, ++group, &end))
        no_memory();
    else {
        pos_t p = {end.y, buf->cursor.x};
        set_cursor(p);
    }
    ed_free(text, cap);
}

/* Alt+Up / Alt+Down: swaps the current line with its neighbour. */
static void move_line(int down) {
    uint32_t y = buf->cursor.y, x = buf->cursor.x;
    if (down ? y + 1u >= buf->count : !y)
        return;
    uint32_t first = down ? y : y - 1u; /* swap first and first + 1 */
    line_t *a = line(first), *b = line(first + 1u);
    uint32_t len = a->len + b->len + 1u, cap;
    char *text = ed_alloc(len, &cap);
    if (!text) {
        no_memory();
        return;
    }
    ed_copy(text, b->data, b->len);
    text[b->len] = '\n';
    for (uint32_t i = 0; i < a->len; ++i)
        text[b->len + 1u + i] = a->data[i];
    pos_t from = {first, 0}, to = {first + 1u, b->len}, end;
    uint32_t g = ++group;
    if (buf_delete(buf, from, to, g) && buf_insert(buf, from, text, len, g, &end)) {
        pos_t p = {down ? y + 1u : y - 1u, x};
        set_cursor(p);
    } else {
        no_memory();
    }
    ed_free(text, cap);
}

static void undo_redo(int redo) {
    pos_t cursor;
    if (redo ? buf_redo(buf, &cursor) : buf_undo(buf, &cursor))
        set_cursor(cursor);
    else
        say(redo ? "Nothing to redo" : "Nothing to undo", "");
}

/* ---- drawing ---- */

static void ensure_state(uint32_t y) {
    if (!buf->state_valid) {
        line(0)->state = 0;
        buf->state_valid = 1;
    }
    while (buf->state_valid <= y) {
        line_t *prev = line(buf->state_valid - 1u);
        line(buf->state_valid)->state = syntax_line(buf->lang, prev->data, prev->len, prev->state, 0);
        ++buf->state_valid;
    }
}

static void scroll_to_cursor(void) {
    uint32_t y = buf->cursor.y, width = cols - gutter_width();
    if (y < buf->top)
        buf->top = y;
    if (y >= buf->top + text_rows)
        buf->top = y - text_rows + 1u;
    if (buf->top && buf->top >= buf->count)
        buf->top = buf->count - 1u;
    uint32_t col = column_of(line(y), buf->cursor.x);
    /* Horizontal steps of a quarter screen: not a full redraw on every key. */
    if (col < buf->left)
        buf->left = col > width / 4u ? col - width / 4u : 0;
    if (col + 2u > buf->left + width)
        buf->left = col + 2u - width + width / 4u;
}

static void describe_row(uint32_t r, row_t *out) {
    uint32_t y = buf->top + r, gutter = gutter_width();
    *out = (row_t){0, 0, 0, 0, 0, 0, gutter | buf->lang << 8};
    if (y >= buf->count)
        return;
    ensure_state(y);
    line_t *l = line(y);
    out->ver = l->ver;
    out->number = y + 1u;
    out->left = buf->left;
    out->state = l->state;
    pos_t from, to;
    if (selection(&from, &to) && y >= from.y && y <= to.y) {
        out->sel_from = (y == from.y ? from.x : 0) + 1u;
        out->sel_to = (y == to.y ? to.x : l->len + 1u) + 1u;
    }
}

static void draw_row(uint32_t r, const row_t *d) {
    uint32_t screen_row = r + 1u, gutter = d->shape & 255u;
    if (!d->ver) {
        tcon_fill(screen, screen_row, 0, cols, ' ', A_TEXT);
        tcon_put(screen, screen_row, 0, '~', A_GUTTER);
        return;
    }
    char number[12];
    uint32_t n = append_number(number, sizeof number, 0, d->number);
    tcon_fill(screen, screen_row, 0, gutter, ' ', A_GUTTER);
    if (n < gutter)
        tcon_print(screen, screen_row, gutter - 1u - n, number, A_GUTTER);

    line_t *l = line(d->number - 1u);
    const uint8_t *colors = 0;
    if (buf->lang && l->len <= HL_LIMIT) {
        syntax_line(buf->lang, l->data, l->len, l->state, hl);
        colors = hl;
    }
    uint32_t width = cols - gutter, col = 0, i = 0;
    while (i < l->len && col < d->left + width) {
        uint32_t cp, bytes = decode_at(l, i, &cp), w = cell_width(cp, col);
        uint32_t attr = TCON_ATTR(colors ? hl_color[colors[i]] : TCON_WHITE, TCON_BLACK);
        if (d->sel_from && i + 1u >= d->sel_from && i + 1u < d->sel_to)
            attr = TCON_ATTR(TCON_BRIGHT_WHITE, SELECT_BG);
        if (col + w > d->left) {
            uint32_t from = col > d->left ? col - d->left : 0;
            if (cp == '\t' || col < d->left || from + w > width) {
                /* a tab, or a wide character cut by an edge: blanks */
                uint32_t blanks = col + w - d->left - from;
                if (blanks > width - from)
                    blanks = width - from;
                tcon_fill(screen, screen_row, gutter + from, blanks, ' ', attr);
            } else if (cp < 0x20u || cp == 0x7Fu || (cp >= 0x80u && cp < 0xA0u)) {
                tcon_put(screen, screen_row, gutter + from, '.', A_CONTROL);
            } else {
                tcon_put(screen, screen_row, gutter + from, cp, attr);
            }
        }
        col += w;
        i += bytes;
    }
    uint32_t used = col > d->left ? col - d->left : 0;
    if (used < width) {
        /* a selected newline shows as one selected blank */
        if (i == l->len && d->sel_from && l->len + 1u >= d->sel_from && l->len + 1u < d->sel_to &&
            col >= d->left) {
            tcon_put(screen, screen_row, gutter + used, ' ', TCON_ATTR(TCON_BRIGHT_WHITE, SELECT_BG));
            ++used;
        }
        tcon_fill(screen, screen_row, gutter + used, width - used, ' ', A_TEXT);
    }
}

/* If the new rows are mostly old rows moved by some lines, move them on the
 * screen first: then only the rows that came in (and line numbers) are sent. */
static void scroll_rows(const row_t *next) {
    uint32_t first = 0;
    while (first < text_rows && next[first].ver == shown[first].ver)
        ++first;
    if (first == text_rows)
        return;
    int32_t best = 0;
    uint32_t best_hits = 2; /* fewer matching rows are not worth a scroll */
    for (int32_t d = 1 - (int32_t)(text_rows - first); d < (int32_t)(text_rows - first); ++d) {
        uint32_t hits = 0, stay = 0;
        for (uint32_t r = first; r < text_rows; ++r) {
            int32_t old = (int32_t)r + d;
            stay += next[r].ver && next[r].ver == shown[r].ver;
            if (old >= (int32_t)first && old < (int32_t)text_rows)
                hits += next[r].ver && next[r].ver == shown[old].ver;
        }
        if (d && hits > best_hits && hits > stay) {
            best = d;
            best_hits = hits;
        }
    }
    if (!best)
        return;
    tcon_scroll(screen, 1u + first, 1u + text_rows, best, A_TEXT);
    row_t blank = {0, 0, 0, 0, 0, 0, ~0u};
    if (best > 0) {
        for (uint32_t r = first; r < text_rows; ++r)
            shown[r] = r + (uint32_t)best < text_rows ? shown[r + (uint32_t)best] : blank;
    } else {
        for (uint32_t r = text_rows; r-- > first;)
            shown[r] = r >= first + (uint32_t)-best ? shown[r - (uint32_t)-best] : blank;
    }
}

static void forget_rows(void) {
    for (uint32_t r = 0; r < MAX_ROWS; ++r)
        shown[r] = (row_t){0, 0, 0, 0, 0, 0, ~0u};
}

static const char *base_name(const buffer_t *b) {
    const char *name = b->path;
    for (const char *p = b->path; *p; ++p)
        if (*p == '/' && p[1])
            name = p + 1;
    return name[0] ? name : "(new)";
}

static void draw_tabs(void) {
    static char label[PATH_CAP + 16u];
    /* Start far enough right that the current tab is on screen. */
    uint32_t first = current, used = 0;
    for (;;) {
        uint32_t n = 6;
        for (const char *p = base_name(tabs[first]); *p; ++p)
            ++n;
        used += n;
        if (!first || used + 14u > cols)
            break;
        --first;
    }
    uint32_t col = 0;
    for (uint32_t i = first; i < tab_count && col < cols; ++i) {
        uint32_t n = append(label, sizeof label, 0, " ");
        n = append_number(label, sizeof label, n, i + 1u);
        n = append(label, sizeof label, n, " ");
        n = append(label, sizeof label, n, base_name(tabs[i]));
        append(label, sizeof label, n, buf_modified(tabs[i]) ? "* " : " ");
        col += tcon_print(screen, 0, col, label, i == current ? A_BAR : A_BAR_OFF);
        if (col < cols)
            tcon_put(screen, 0, col++, ' ', A_TEXT);
    }
    tcon_fill(screen, 0, col, cols, ' ', A_TEXT);
}

static void draw_status(void) {
    static char text[PATH_CAP + 16u];
    char right[64];
    uint32_t row = rows - 2u;
    uint32_t n = append(right, sizeof right, 0, "Ln ");
    n = append_number(right, sizeof right, n, buf->cursor.y + 1u);
    n = append(right, sizeof right, n, "/");
    n = append_number(right, sizeof right, n, buf->count);
    n = append(right, sizeof right, n, " Col ");
    n = append_number(right, sizeof right, n, column_of(line(buf->cursor.y), buf->cursor.x) + 1u);
    if (cols >= 60u) {
        n = append(right, sizeof right, n, "  ");
        n = append(right, sizeof right, n, syntax_name(buf->lang));
        n = append(right, sizeof right, n, buf->crlf ? "  CRLF" : "  LF");
    }
    n = append(right, sizeof right, n, " ");
    uint32_t m = append(text, sizeof text, 0, " ");
    m = append(text, sizeof text, m, buf->path[0] ? buf->path : "(new)");
    append(text, sizeof text, m, buf_modified(buf) ? " [+]" : "");
    tcon_fill(screen, row, 0, cols, ' ', A_BAR);
    tcon_print(screen, row, 0, text, A_BAR);
    if (n < cols)
        tcon_print(screen, row, cols - n, right, A_BAR);
}

static void draw_message(void) {
    uint32_t row = rows - 1u;
    const char *text = message[0] ? message
                       : cols < 60u ? "^S Save ^Q Quit ^G Help"
                                    : "^S Save  ^Q Quit  ^O Open  ^F Find  ^R Replace  ^Z Undo  ^G Help";
    uint32_t used = tcon_print(screen, row, 0, text, message[0] ? A_TEXT : A_HINT);
    tcon_fill(screen, row, used, cols, ' ', A_TEXT);
}

static void draw(void) {
    static row_t next[MAX_ROWS];
    scroll_to_cursor();
    for (uint32_t r = 0; r < text_rows; ++r)
        describe_row(r, &next[r]);
    scroll_rows(next);
    for (uint32_t r = 0; r < text_rows; ++r) {
        const uint32_t *a = (const uint32_t *)&next[r], *b = (const uint32_t *)&shown[r];
        uint32_t same = 1;
        for (uint32_t i = 0; i < sizeof(row_t) / 4u; ++i)
            same &= a[i] == b[i];
        if (!same) {
            draw_row(r, &next[r]);
            shown[r] = next[r];
        }
    }
    draw_tabs();
    draw_status();
    draw_message();
    uint32_t gutter = gutter_width(), col = column_of(line(buf->cursor.y), buf->cursor.x);
    tcon_cursor(screen, 1u + buf->cursor.y - buf->top, gutter + col - buf->left, 1);
    (void)tcon_refresh(screen);
}

/* ---- the message line as an input ---- */

static fnd_status read_key(fnd_key_t *key) {
    fnd_status status;
    do
        status = fnd_con_getkey(key);
    while (status == FND_E_INTERRUPTED);
    if (status != FND_OK)
        quit_all = 1;
    return status;
}

static int is_cancel(const fnd_key_t *k) {
    return k->code == FND_KEY_ESC ||
           (k->code == FND_KEY_CHAR && (k->mods & FND_MOD_CTRL) && (k->ch == 'c' || k->ch == 'q'));
}

static void show_prompt(const char *label, const char *value) {
    uint32_t row = rows - 1u, used = tcon_print(screen, row, 0, label, A_HINT);
    used += tcon_print(screen, row, used, value, A_TEXT);
    tcon_fill(screen, row, used, cols, ' ', A_TEXT);
    tcon_cursor(screen, row, used, 1);
    (void)tcon_refresh(screen);
}

/* Edits value in place; 1 on Enter, 0 on Esc. */
static int prompt(const char *label, char *value, uint32_t cap) {
    uint32_t len = 0;
    while (value[len])
        ++len;
    message[0] = 0;
    for (;;) {
        /* A long value shows its tail. */
        uint32_t label_len = 0, start = 0;
        while (label[label_len])
            ++label_len;
        while (len - start + label_len + 2u > cols && start < len)
            ++start;
        while (start < len && ((uint8_t)value[start] & 0xC0u) == 0x80u)
            ++start;
        show_prompt(label, value + start);
        fnd_key_t k;
        if (read_key(&k) != FND_OK || is_cancel(&k))
            return 0;
        if (k.code == FND_KEY_ENTER)
            return 1;
        if (k.code == FND_KEY_BACKSPACE) {
            while (len && ((uint8_t)value[--len] & 0xC0u) == 0x80u)
                ;
            value[len] = 0;
        } else if (k.code == FND_KEY_CHAR && (k.mods & FND_MOD_CTRL)) {
            if (k.ch == 'v')
                for (uint32_t i = 0; i < clip_len && clip[i] != '\n' && len + 1u < cap; ++i)
                    value[len++] = clip[i];
            else if (k.ch == 'u')
                len = 0;
            value[len] = 0;
        } else if (k.code == FND_KEY_CHAR && !(k.mods & FND_MOD_ALT) && k.ch >= 32u) {
            char text[4];
            uint32_t n = tcon_utf8_encode(k.ch, text);
            if (len + n < cap) {
                for (uint32_t i = 0; i < n; ++i)
                    value[len++] = text[i];
                value[len] = 0;
            }
        }
    }
}

/* One of the lower case letters in choices, or 0 for cancel. */
static char ask(const char *question, const char *choices) {
    for (;;) {
        show_prompt(question, "");
        fnd_key_t k;
        if (read_key(&k) != FND_OK || is_cancel(&k))
            return 0;
        if (k.code != FND_KEY_CHAR || k.ch >= 128u)
            continue;
        char c = (char)(k.ch >= 'A' && k.ch <= 'Z' ? k.ch + 32u : k.ch);
        for (const char *p = choices; *p; ++p)
            if (c == *p)
                return c;
    }
}

/* ---- search ---- */

static uint32_t length(const char *s) {
    uint32_t n = 0;
    while (s[n])
        ++n;
    return n;
}

/* Case is ignored for ASCII unless the query has a capital. */
static int match_at(const line_t *l, uint32_t x, uint32_t n, int exact) {
    if (x + n > l->len)
        return 0;
    for (uint32_t i = 0; i < n; ++i) {
        char c = l->data[x + i];
        if (!exact && c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        if (c != query[i])
            return 0;
    }
    return 1;
}

static int exact_case(void) {
    for (const char *p = query; *p; ++p)
        if (*p >= 'A' && *p <= 'Z')
            return 1;
    return 0;
}

/* The first match in the line at or after x (or the last before x). */
static int find_in_line(const line_t *l, uint32_t x, int backward, uint32_t *at) {
    uint32_t n = length(query);
    int exact = exact_case();
    if (backward) {
        for (uint32_t i = x > l->len ? l->len : x; i-- > 0;)
            if (match_at(l, i, n, exact)) {
                *at = i;
                return 1;
            }
    } else {
        for (uint32_t i = x; i + n <= l->len; ++i)
            if (match_at(l, i, n, exact)) {
                *at = i;
                return 1;
            }
    }
    return 0;
}

static void select_range(uint32_t y, uint32_t x, uint32_t n) {
    pos_t from = {y, x}, to = {y, x + n};
    set_cursor(to);
    buf->anchor = from;
    buf->selecting = 1;
}

static void find_next(int backward) {
    if (!query[0]) {
        say("No search yet (Ctrl+F)", "");
        return;
    }
    pos_t at = buf->cursor, from, to;
    if (selection(&from, &to))
        at = backward ? from : to;
    uint32_t y = at.y, x = at.x, found;
    for (uint32_t i = 0; i <= buf->count; ++i) {
        if (find_in_line(line(y), x, backward, &found)) {
            select_range(y, found, length(query));
            if (i && (backward ? y >= at.y : y <= at.y))
                say("Search wrapped", "");
            return;
        }
        y = backward ? (y ? y - 1u : buf->count - 1u) : (y + 1u < buf->count ? y + 1u : 0);
        x = backward ? line(y)->len : 0;
    }
    say("Not found: ", query);
}

static void find(void) {
    pos_t from, to;
    if (selection(&from, &to) && from.y == to.y && to.x - from.x < QUERY_CAP) {
        uint32_t n = buf_extract(buf, from, to, query);
        query[n] = 0;
    }
    if (!prompt("Find: ", query, sizeof query) || !query[0])
        return;
    /* Search from the start of the selection, so it can match itself. */
    if (selection(&from, &to))
        set_cursor(from);
    find_next(0);
}

/* Goes through the whole file from the top. */
static void replace(void) {
    if (!prompt("Replace: ", query, sizeof query) || !query[0] ||
        !prompt("With: ", replacement, sizeof replacement))
        return;
    uint32_t n = length(query), m = length(replacement), g = ++group, count = 0;
    int all = 0;
    pos_t back = buf->cursor;
    for (uint32_t y = 0; y < buf->count; ++y) {
        uint32_t x = 0, found;
        while (find_in_line(line(y), x, 0, &found)) {
            if (!all) {
                select_range(y, found, n);
                draw();
                char c = ask("Replace this? (y)es (n)o (a)ll, Esc stops ", "yna");
                if (!c)
                    goto done;
                if (c == 'n') {
                    x = found + n;
                    continue;
                }
                all = c == 'a';
            }
            pos_t from = {y, found}, to = {y, found + n}, end;
            if (!buf_delete(buf, from, to, g) || !buf_insert(buf, from, replacement, m, g, &end)) {
                no_memory();
                return;
            }
            back = end;
            x = found + m;
            ++count;
        }
    }
done:
    set_cursor(back);
    uint32_t k = append(message, sizeof message, 0, "Replaced ");
    k = append_number(message, sizeof message, k, count);
    append(message, sizeof message, k, count == 1u ? " match" : " matches");
}

static void go_to_line(void) {
    char text[12];
    text[0] = 0;
    if (!prompt("Go to line: ", text, sizeof text))
        return;
    uint32_t n = 0;
    for (const char *p = text; *p >= '0' && *p <= '9'; ++p)
        n = n * 10u + (uint32_t)(*p - '0');
    if (!n) {
        say("Not a line number", "");
        return;
    }
    pos_t p = {n - 1u, 0};
    set_cursor(p);
    /* Show the target in the middle of the screen. */
    buf->top = buf->cursor.y > text_rows / 2u ? buf->cursor.y - text_rows / 2u : 0;
}

/* ---- files and tabs ---- */

static void select_tab(uint32_t i) {
    current = i;
    buf = tabs[i];
    typing_group = 0;
}

static void report(const char *what, fnd_status status) {
    uint32_t n = append(message, sizeof message, 0, what);
    n = append(message, sizeof message, n, ": ");
    append(message, sizeof message, n, fnd_strerror(status));
}

/* Opens path (null: an empty buffer) in a new tab. */
static fnd_status open_tab(const char *path) {
    if (tab_count == TABS)
        return FND_E_LIMIT;
    buffer_t *b = buf_new();
    if (!b)
        return FND_E_NO_MEMORY;
    if (path) {
        fnd_status status = buf_load(b, path);
        if (status != FND_OK) {
            buf_free(b);
            return status;
        }
    }
    tabs[tab_count] = b;
    select_tab(tab_count++);
    return FND_OK;
}

static void open_file(void) {
    static char path[PATH_CAP];
    path[0] = 0;
    if (!prompt("Open: ", path, sizeof path) || !path[0])
        return;
    for (uint32_t i = 0; i < tab_count; ++i) {
        uint32_t k = 0;
        while (path[k] && path[k] == tabs[i]->path[k])
            ++k;
        if (!path[k] && !tabs[i]->path[k]) {
            select_tab(i);
            return;
        }
    }
    /* An untouched empty tab is replaced. */
    int untouched = !buf->path[0] && !buf_modified(buf) && buf->count == 1u && !line(0)->len;
    uint32_t old = current;
    fnd_status status = open_tab(path);
    if (status != FND_OK) {
        report(path, status);
    } else if (untouched) {
        buf_free(tabs[old]);
        for (uint32_t i = old; i + 1u < tab_count; ++i)
            tabs[i] = tabs[i + 1u];
        --tab_count;
        select_tab(tab_count - 1u);
    }
}

/* 1 if the buffer is saved. */
static int save(int rename) {
    static char path[PATH_CAP], old[PATH_CAP];
    if (!buf->path[0] || rename) {
        append(path, sizeof path, 0, buf->path);
        if (!prompt("Save as: ", path, sizeof path) || !path[0])
            return 0;
        fnd_stat_t st;
        uint32_t k = 0;
        while (path[k] && path[k] == buf->path[k])
            ++k;
        if ((path[k] || buf->path[k]) && fnd_path_stat(path, &st) == FND_OK &&
            ask("File exists. Overwrite? (y/n) ", "yn") != 'y')
            return 0;
        append(old, sizeof old, 0, buf->path);
        append(buf->path, sizeof buf->path, 0, path);
        fnd_status status = buf_save(buf);
        if (status != FND_OK) {
            append(buf->path, sizeof buf->path, 0, old);
            report("Save failed", status);
            return 0;
        }
        buf->lang = syntax_detect(buf->path);
        buf->state_valid = 0;
        forget_rows();
    } else {
        fnd_status status = buf_save(buf);
        if (status != FND_OK) {
            report("Save failed", status);
            return 0;
        }
    }
    say("Saved ", buf->path);
    return 1;
}

static void close_tab(void) {
    if (buf_modified(buf)) {
        draw();
        char c = ask("Save changes before closing? (y/n, Esc cancels) ", "yn");
        if (!c || (c == 'y' && !save(0)))
            return;
    }
    buf_free(buf);
    for (uint32_t i = current; i + 1u < tab_count; ++i)
        tabs[i] = tabs[i + 1u];
    if (!--tab_count) {
        buf = 0;
        quit_all = 1;
        return;
    }
    select_tab(current < tab_count ? current : tab_count - 1u);
}

static void next_tab(int step) {
    select_tab((current + tab_count + (uint32_t)step) % tab_count);
}

static void help(void) {
    static const char *const lines[] = {
        "edit - keys",
        "",
        "Ctrl+S save          Alt+S  save as",
        "Ctrl+O open          Ctrl+T new tab",
        "Ctrl+Q close tab     Alt+, / Alt+.  previous / next tab",
        "",
        "Shift+arrows select  Ctrl+A select all",
        "Ctrl+C copy          Ctrl+X cut          Ctrl+V paste",
        "Ctrl+K cut line      Ctrl+D duplicate    Alt+Up/Down move line",
        "Ctrl+Z undo          Ctrl+Y redo",
        "Tab / Shift+Tab      indent / unindent",
        "",
        "Ctrl+F find          Ctrl+N / Ctrl+P     next / previous",
        "Ctrl+R replace       Ctrl+L go to line",
        "",
        "Ctrl+Left/Right word   Ctrl+Home/End file   PageUp/PageDown",
        "Ctrl+W redraw",
        "",
        "Press any key.",
    };
    for (uint32_t r = 0; r < rows; ++r)
        tcon_fill(screen, r, 0, cols, ' ', A_TEXT);
    for (uint32_t r = 0; r < sizeof lines / sizeof lines[0] && r + 1u < rows; ++r)
        tcon_print(screen, r + 1u, 2, lines[r], r ? A_TEXT : A_HINT);
    tcon_cursor(screen, 0, 0, 0);
    (void)tcon_refresh(screen);
    fnd_key_t k;
    (void)read_key(&k);
    forget_rows();
}

/* ---- keys ---- */

static void control_key(const fnd_key_t *k) {
    uint32_t ch = k->ch >= 'A' && k->ch <= 'Z' ? k->ch + 32u : k->ch;
    switch (ch) {
    case 's': save(0); break;
    case 'q': close_tab(); break;
    case 'o': open_file(); break;
    case 't': {
        fnd_status status = open_tab(0);
        if (status != FND_OK)
            report("New tab", status);
        break;
    }
    case 'c': copy(); break;
    case 'x': cut(0); break;
    case 'v': paste(); break;
    case 'k': cut(1); break;
    case 'd': duplicate(); break;
    case 'z': undo_redo(0); break;
    case 'y': undo_redo(1); break;
    case 'f': find(); break;
    case 'n': find_next(0); break;
    case 'p': find_next(1); break;
    case 'r': replace(); break;
    case 'l': go_to_line(); break;
    case 'g': help(); break;
    case 'w':
        tcon_invalidate(screen);
        break;
    case 'a': {
        pos_t start = {0, 0}, end = {buf->count - 1u, line(buf->count - 1u)->len};
        set_cursor(end);
        buf->anchor = start;
        buf->selecting = 1;
        break;
    }
    default: break;
    }
}

static void key_press(const fnd_key_t *k) {
    pos_t p = buf->cursor, from, to;
    uint32_t mods = k->mods;
    message[0] = 0;
    switch (k->code) {
    case FND_KEY_CHAR:
        if (mods & FND_MOD_CTRL)
            control_key(k);
        else if (mods & FND_MOD_ALT) {
            if (k->ch == ',') next_tab(-1);
            else if (k->ch == '.') next_tab(1);
            else if (k->ch == 's' || k->ch == 'S') save(1);
        } else if (k->ch >= 32u && k->ch != 127u) {
            type_char(k->ch);
        }
        return;
    case FND_KEY_ENTER: enter(); return;
    case FND_KEY_TAB: tab_key(mods); return;
    case FND_KEY_BACKSPACE: backspace(mods); return;
    case FND_KEY_DELETE: delete_forward(mods); return;
    case FND_KEY_ESC: buf->selecting = 0; return;
    case FND_KEY_LEFT:
        if (!(mods & FND_MOD_SHIFT) && selection(&from, &to))
            p = from;
        else if (mods & FND_MOD_CTRL)
            p = word_left(p);
        else if (p.x)
            p.x = prev_offset(line(p.y), p.x);
        else if (p.y)
            --p.y, p.x = line(p.y)->len;
        move_to(p, mods, 0);
        return;
    case FND_KEY_RIGHT:
        if (!(mods & FND_MOD_SHIFT) && selection(&from, &to))
            p = to;
        else if (mods & FND_MOD_CTRL)
            p = word_right(p);
        else if (p.x < line(p.y)->len)
            p.x = next_offset(line(p.y), p.x);
        else if (p.y + 1u < buf->count)
            ++p.y, p.x = 0;
        move_to(p, mods, 0);
        return;
    case FND_KEY_UP:
        if (mods & FND_MOD_ALT) move_line(0);
        else vertical(-1, mods);
        return;
    case FND_KEY_DOWN:
        if (mods & FND_MOD_ALT) move_line(1);
        else vertical(1, mods);
        return;
    case FND_KEY_PAGE_UP:
    case FND_KEY_PAGE_DOWN: {
        int down = k->code == FND_KEY_PAGE_DOWN;
        if (mods & FND_MOD_CTRL) {
            next_tab(down ? 1 : -1);
            return;
        }
        if (down && buf->top + text_rows < buf->count)
            buf->top += text_rows;
        else if (!down)
            buf->top = buf->top > text_rows ? buf->top - text_rows : 0;
        vertical(down ? (int32_t)text_rows : -(int32_t)text_rows, mods);
        return;
    }
    case FND_KEY_HOME:
        if (mods & FND_MOD_CTRL) {
            p.y = p.x = 0;
        } else { /* the first non-blank, then column 0 */
            uint32_t indent = indent_of(line(p.y));
            p.x = p.x == indent ? 0 : indent;
        }
        move_to(p, mods, 0);
        return;
    case FND_KEY_END:
        if (mods & FND_MOD_CTRL)
            p.y = buf->count - 1u;
        p.x = line(p.y)->len;
        move_to(p, mods, 0);
        return;
    default:
        return;
    }
}

static int32_t edit(uint32_t argc) {
    fnd_status status = tcon_open(&screen);
    if (status != FND_OK)
        return cmd_report("edit", 0, status);
    cols = tcon_cols(screen);
    rows = tcon_rows(screen);
    if (rows < 5u || cols < 20u) {
        tcon_close(screen);
        return cmd_report("edit", "screen too small", FND_E_UNSUPPORTED);
    }
    text_rows = rows - 3u > MAX_ROWS ? MAX_ROWS : rows - 3u;
    forget_rows();

    const char *failed = 0;
    fnd_status failure = FND_OK;
    for (uint32_t i = 1; i < argc; ++i) {
        status = open_tab(fnd_argv(i));
        if (status != FND_OK) {
            failed = fnd_argv(i);
            failure = status;
        }
    }
    if (!tab_count) {
        /* Nothing could be opened: end rather than edit an unrelated buffer. */
        if (failed || open_tab(0) != FND_OK) {
            tcon_close(screen);
            return cmd_report("edit", failed, failed ? failure : FND_E_NO_MEMORY);
        }
    } else {
        select_tab(0);
        if (failed)
            report(failed, failure);
    }

    while (!quit_all) {
        draw();
        fnd_key_t key;
        if (read_key(&key) != FND_OK)
            break;
        /* Take what is already queued before drawing again: typing ahead,
         * key repeat and pasting then cost one redraw. */
        for (uint32_t n = 0; n < 64u; ++n) {
            key_press(&key);
            if (quit_all || fnd_con_pollkey(&key) != FND_OK)
                break;
        }
    }
    tcon_close(screen);
    return FND_OK;
}

CMD_MAIN(edit)
