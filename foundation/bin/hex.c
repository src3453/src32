/* /bin/hex: a hex editor on libtcon with edit-like keys
 * (doc/spec_Foundation_shell.md §10.3).
 *
 * The file is never loaded whole. Pages are read on demand into a small
 * cache; edits are kept as a sorted list of changed bytes (the overlay) and
 * only those bytes are written back on save, so the size is not limited and
 * the file keeps its size. */
#include "cmd.h"
#include <foundation/api.h>
#include <foundation/libtcon.h>

#define PAGE 1024u
#define PAGES 8u
#define OV_CAP 4096u
#define UNDO_CAP 4096u
#define PAT_CAP 32u
#define INPUT_CAP 80u

#define A_TEXT TCON_ATTR(TCON_WHITE, TCON_BLACK)
#define A_ZERO TCON_ATTR(TCON_GRAY, TCON_BLACK)
#define A_ADDR TCON_ATTR(TCON_CYAN, TCON_BLACK)
#define A_HEAD TCON_ATTR(TCON_GRAY, TCON_BLACK)
#define A_EDITED TCON_ATTR(TCON_BRIGHT_YELLOW, TCON_BLACK)
#define A_HERE TCON_ATTR(TCON_BLACK, TCON_BRIGHT_CYAN)
#define A_OTHER TCON_ATTR(TCON_BRIGHT_WHITE, TCON_BLUE)
#define A_BAR TCON_ATTR(TCON_BLACK, TCON_WHITE)
#define A_BAR_OFF TCON_ATTR(TCON_BRIGHT_WHITE, TCON_GRAY)
#define A_HINT TCON_ATTR(TCON_BRIGHT_CYAN, TCON_BLACK)
#define A_MESSAGE TCON_ATTR(TCON_BRIGHT_YELLOW, TCON_BLACK)

static tcon *screen;
static uint32_t cols, rows, view_rows, per_row, addr_digits;

static const char *path;
static fnd_handle file;
static uint32_t file_size, read_only;

/* The bytes of the file: a small cache of pages. */
typedef struct {
    uint32_t base, len, tick;
    uint8_t data[PAGE];
} page_t;
static page_t pages[PAGES];
static uint32_t page_tick;
static page_t *last_page;
static uint32_t io_failed;

/* The changes not saved yet, sorted by offset. */
static uint32_t ov_off[OV_CAP];
static uint8_t ov_val[OV_CAP], ov_orig[OV_CAP];
static uint32_t ov_count;

/* The history of changes; undo_pos entries are applied. */
static uint32_t undo_off[UNDO_CAP];
static uint8_t undo_old[UNDO_CAP], undo_new[UNDO_CAP];
static uint32_t undo_len, undo_pos;

static uint32_t cursor, top, nibble, ascii_pane, quit, confirm_quit;
static char message[96];
static uint8_t pattern[PAT_CAP];
static uint32_t pattern_len;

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

static void hex_text(char *out, uint32_t value, uint32_t digits) {
    for (uint32_t i = 0; i < digits; ++i)
        out[i] = "0123456789ABCDEF"[(value >> ((digits - 1u - i) * 4u)) & 15u];
    out[digits] = 0;
}

static void say(const char *a, const char *b) {
    uint32_t n = append(message, sizeof message, 0, a);
    append(message, sizeof message, n, b);
}

static void say_address(const char *a, uint32_t address) {
    char text[9];
    hex_text(text, address, 8);
    say(a, text);
}

static int hex_digit(uint32_t c) {
    if (c >= '0' && c <= '9')
        return (int)(c - '0');
    if (c >= 'a' && c <= 'f')
        return (int)(c - 'a') + 10;
    if (c >= 'A' && c <= 'F')
        return (int)(c - 'A') + 10;
    return -1;
}

/* ---- the file ---- */

static fnd_status seek_to(uint32_t offset) {
    uint32_t args[4] = {FND_SEEK_SET, 0, offset, 0};
    return fnd_call(file, FND_ST_SEEK, args, 0, 0, 0, 0, 0);
}

static page_t *load_page(uint32_t base) {
    page_t *victim = &pages[0];
    for (uint32_t i = 0; i < PAGES; ++i) {
        if (pages[i].len && pages[i].base == base) {
            pages[i].tick = ++page_tick;
            return &pages[i];
        }
        if (!pages[i].len || pages[i].tick < victim->tick)
            victim = &pages[i];
        if (!pages[i].len)
            break;
    }
    uint32_t want = file_size - base < PAGE ? file_size - base : PAGE;
    victim->len = 0;
    last_page = 0;
    fnd_status status = seek_to(base);
    uint32_t done = 0;
    while (status == FND_OK && done < want) {
        uint32_t got = 0;
        status = fnd_read(file, victim->data + done, want - done, &got);
        if (status == FND_OK && !got)
            status = FND_E_IO;
        done += got;
    }
    if (status != FND_OK) {
        io_failed = 1;
        return 0;
    }
    victim->base = base;
    victim->len = want;
    victim->tick = ++page_tick;
    return victim;
}

static void drop_pages(void) {
    for (uint32_t i = 0; i < PAGES; ++i)
        pages[i].len = 0;
    last_page = 0;
}

/* The byte the file holds (not counting unsaved changes). */
static uint8_t disk_byte(uint32_t offset) {
    page_t *p = last_page;
    if (!p || offset - p->base >= p->len) {
        p = load_page(offset & ~(PAGE - 1u));
        if (!p)
            return 0;
        last_page = p;
    }
    return p->data[offset - p->base];
}

/* The first entry of the overlay at or after offset. */
static uint32_t ov_lower(uint32_t offset) {
    uint32_t low = 0, high = ov_count;
    while (low < high) {
        uint32_t mid = (low + high) / 2u;
        if (ov_off[mid] < offset)
            low = mid + 1u;
        else
            high = mid;
    }
    return low;
}

static uint8_t get_byte(uint32_t offset) {
    if (ov_count) {
        uint32_t i = ov_lower(offset);
        if (i < ov_count && ov_off[i] == offset)
            return ov_val[i];
    }
    return disk_byte(offset);
}

static int is_edited(uint32_t offset) {
    if (!ov_count)
        return 0;
    uint32_t i = ov_lower(offset);
    return i < ov_count && ov_off[i] == offset;
}

/* Sets a byte in the overlay: 0, or 1 if the overlay is full. */
static int put_byte(uint32_t offset, uint8_t value) {
    uint32_t i = ov_lower(offset);
    if (i < ov_count && ov_off[i] == offset) {
        if (ov_orig[i] == value) { /* back to what the file holds */
            for (uint32_t j = i + 1u; j < ov_count; ++j) {
                ov_off[j - 1u] = ov_off[j];
                ov_val[j - 1u] = ov_val[j];
                ov_orig[j - 1u] = ov_orig[j];
            }
            --ov_count;
        } else {
            ov_val[i] = value;
        }
        return 0;
    }
    uint8_t original = disk_byte(offset);
    if (original == value)
        return 0;
    if (ov_count == OV_CAP)
        return 1;
    for (uint32_t j = ov_count; j > i; --j) {
        ov_off[j] = ov_off[j - 1u];
        ov_val[j] = ov_val[j - 1u];
        ov_orig[j] = ov_orig[j - 1u];
    }
    ov_off[i] = offset;
    ov_val[i] = value;
    ov_orig[i] = original;
    ++ov_count;
    return 0;
}

/* A user change, recorded for undo. merge: this is the second nibble of a
 * byte whose first nibble was just changed. */
static void change_byte(uint32_t offset, uint8_t value, int merge) {
    uint8_t old = get_byte(offset);
    if (read_only) {
        say("READ ONLY FILE", "");
        return;
    }
    if (old == value && !(merge && undo_pos && undo_off[undo_pos - 1u] == offset))
        return;
    if (put_byte(offset, value)) {
        say("TOO MANY CHANGES: SAVE WITH CTRL+S", "");
        return;
    }
    if (merge && undo_pos && undo_off[undo_pos - 1u] == offset) {
        undo_new[undo_pos - 1u] = value;
        undo_len = undo_pos;
        return;
    }
    if (undo_pos == UNDO_CAP) { /* forget the oldest half */
        uint32_t keep = UNDO_CAP / 2u, from = UNDO_CAP - keep;
        for (uint32_t i = 0; i < keep; ++i) {
            undo_off[i] = undo_off[from + i];
            undo_old[i] = undo_old[from + i];
            undo_new[i] = undo_new[from + i];
        }
        undo_pos = keep;
    }
    undo_off[undo_pos] = offset;
    undo_old[undo_pos] = old;
    undo_new[undo_pos] = value;
    undo_len = ++undo_pos;
}

static void move_to(uint32_t offset) {
    cursor = offset < file_size ? offset : file_size - 1u;
    nibble = 0;
}

static void undo(void) {
    if (!undo_pos) {
        say("NOTHING TO UNDO", "");
        return;
    }
    --undo_pos;
    (void)put_byte(undo_off[undo_pos], undo_old[undo_pos]);
    move_to(undo_off[undo_pos]);
}

static void redo(void) {
    if (undo_pos == undo_len) {
        say("NOTHING TO REDO", "");
        return;
    }
    (void)put_byte(undo_off[undo_pos], undo_new[undo_pos]);
    move_to(undo_off[undo_pos]);
    ++undo_pos;
}

static void save(void) {
    if (!ov_count) {
        say("NO CHANGES", "");
        return;
    }
    fnd_status status = FND_OK;
    uint8_t chunk[PAGE];
    for (uint32_t i = 0; i < ov_count && status == FND_OK;) {
        uint32_t n = 0;
        while (i + n < ov_count && n < PAGE && ov_off[i + n] == ov_off[i] + n) {
            chunk[n] = ov_val[i + n];
            ++n;
        }
        status = seek_to(ov_off[i]);
        for (uint32_t done = 0; status == FND_OK && done < n;) {
            uint32_t put = 0;
            status = fnd_write(file, chunk + done, n - done, &put);
            if (status == FND_OK && !put)
                status = FND_E_IO;
            done += put;
        }
        i += n;
    }
    if (status == FND_OK)
        status = fnd_sync(file);
    if (status != FND_OK) {
        say("SAVE FAILED: ", fnd_strerror(status));
        return;
    }
    uint32_t n = append(message, sizeof message, 0, "SAVED ");
    n = append_number(message, sizeof message, n, ov_count);
    append(message, sizeof message, n, " BYTES CHANGED");
    ov_count = 0;
    drop_pages();
}

/* ---- screen ---- */

static uint32_t cell_attr(uint32_t offset, uint32_t pane) {
    if (offset == cursor)
        return pane == ascii_pane ? A_HERE : A_OTHER;
    if (is_edited(offset))
        return A_EDITED;
    return get_byte(offset) ? A_TEXT : A_ZERO;
}

static void draw(void) {
    char text[16];
    uint32_t row_of_cursor = cursor / per_row;
    if (cursor < top)
        top = row_of_cursor * per_row;
    else if (row_of_cursor >= top / per_row + view_rows)
        top = (row_of_cursor - view_rows + 1u) * per_row;

    /* Title bar. */
    tcon_fill(screen, 0, 0, cols, ' ', A_BAR);
    uint32_t used = tcon_print(screen, 0, 0, " HEX ", A_BAR);
    tcon_print(screen, 0, used, path, A_BAR);
    if (ov_count)
        tcon_put(screen, 0, cols - 2u, '*', A_BAR);

    /* Info line. */
    tcon_fill(screen, 1, 0, cols, ' ', A_HINT);
    char info[96];
    uint32_t len = append(info, sizeof info, 0, "SIZE ");
    len = append_number(info, sizeof info, len, file_size);
    len = append(info, sizeof info, len, "  @");
    hex_text(text, cursor, 8);
    len = append(info, sizeof info, len, text);
    len = append(info, sizeof info, len, " = ");
    hex_text(text, get_byte(cursor), 2);
    len = append(info, sizeof info, len, text);
    len = append(info, sizeof info, len, "  ");
    len = append(info, sizeof info, len, ascii_pane ? "ASCII" : "HEX");
    if (read_only)
        len = append(info, sizeof info, len, "  READ ONLY");
    else if (ov_count) {
        len = append(info, sizeof info, len, "  ");
        len = append_number(info, sizeof info, len, ov_count);
        append(info, sizeof info, len, " CHANGED");
    }
    tcon_print(screen, 1, 0, info, A_HINT);

    /* Column header. */
    uint32_t hex_col = addr_digits + 1u, ascii_col = hex_col + 3u * per_row + 1u;
    tcon_fill(screen, 2, 0, cols, ' ', A_HEAD);
    for (uint32_t c = 0; c < per_row; ++c) {
        hex_text(text, c, 2);
        tcon_print(screen, 2, hex_col + 3u * c, text, A_HEAD);
    }

    for (uint32_t r = 0; r < view_rows; ++r) {
        uint32_t row = 3u + r, address = top + r * per_row;
        tcon_fill(screen, row, 0, cols, ' ', A_TEXT);
        if (address >= file_size)
            continue;
        hex_text(text, address, addr_digits);
        tcon_print(screen, row, 0, text, A_ADDR);
        tcon_put(screen, row, ascii_col - 1u, '|', A_HEAD);
        tcon_put(screen, row, ascii_col + per_row, '|', A_HEAD);
        for (uint32_t c = 0; c < per_row; ++c) {
            uint32_t offset = address + c;
            if (offset >= file_size)
                break;
            uint8_t b = get_byte(offset);
            hex_text(text, b, 2);
            tcon_print(screen, row, hex_col + 3u * c, text, cell_attr(offset, 0));
            /* U+E000 + glyph number: the console draws every one of the 256 glyphs. */
            tcon_put(screen, row, ascii_col + c, 0xE000u + b, cell_attr(offset, 1));
        }
    }

    tcon_fill(screen, rows - 2u, 0, cols, ' ', A_MESSAGE);
    tcon_print(screen, rows - 2u, 0, message, A_MESSAGE);
    tcon_fill(screen, rows - 1u, 0, cols, ' ', A_BAR_OFF);
    tcon_print(screen, rows - 1u, 0, "^S Save ^Q Quit ^F Find ^L Goto ^Z Undo Tab Pane", A_BAR_OFF);

    uint32_t cell = cursor - top;
    uint32_t cur_col = ascii_pane ? ascii_col + cell % per_row : hex_col + 3u * (cell % per_row) + nibble;
    tcon_cursor(screen, 3u + cell / per_row, cur_col, 1);
    (void)tcon_refresh(screen);
}

/* ---- the message line as an input ---- */

static fnd_status read_key(fnd_key_t *key) {
    fnd_status status;
    do
        status = fnd_con_getkey(key);
    while (status == FND_E_INTERRUPTED);
    if (status != FND_OK)
        quit = 1;
    return status;
}

static int is_ctrl(const fnd_key_t *k, char c) {
    return k->code == FND_KEY_CHAR && (k->mods & FND_MOD_CTRL) && k->ch == (uint32_t)c;
}

static int is_cancel(const fnd_key_t *k) {
    return k->code == FND_KEY_ESC || is_ctrl(k, 'c') || is_ctrl(k, 'q');
}

/* Reads a line on the message row; 1 on Enter, 0 on cancel. */
static int prompt(const char *label, char *value, uint32_t cap) {
    uint32_t len = 0;
    value[0] = 0;
    for (;;) {
        uint32_t row = rows - 2u, used;
        tcon_fill(screen, row, 0, cols, ' ', A_TEXT);
        used = tcon_print(screen, row, 0, label, A_HINT);
        used += tcon_print(screen, row, used, value, A_TEXT);
        tcon_cursor(screen, row, used < cols ? used : cols - 1u, 1);
        (void)tcon_refresh(screen);
        fnd_key_t k;
        if (read_key(&k) != FND_OK)
            return 0;
        if (is_cancel(&k))
            return 0;
        if (k.code == FND_KEY_ENTER)
            return 1;
        if (k.code == FND_KEY_BACKSPACE) {
            if (len)
                value[--len] = 0;
        } else if (is_ctrl(&k, 'u')) {
            len = 0;
            value[0] = 0;
        } else if (k.code == FND_KEY_CHAR && !(k.mods & (FND_MOD_CTRL | FND_MOD_ALT)) && k.ch >= 32u &&
                   k.ch < 127u && len + 1u < cap) {
            value[len++] = (char)k.ch;
            value[len] = 0;
        }
    }
}

/* ---- goto and find ---- */

static void goto_address(void) {
    char text[INPUT_CAP];
    if (!prompt("Goto (hex address, +/-offset): ", text, sizeof text))
        return;
    const char *s = text;
    int sign = 0;
    if (*s == '+' || *s == '-')
        sign = *s++ == '+' ? 1 : -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    uint32_t value = 0, digits = 0;
    for (; *s; ++s, ++digits) {
        int d = hex_digit((uint8_t)*s);
        if (d < 0 || digits >= 8u) {
            say("BAD ADDRESS", "");
            return;
        }
        value = value << 4 | (uint32_t)d;
    }
    if (!digits) {
        say("BAD ADDRESS", "");
        return;
    }
    if (sign > 0) {
        if (value >= file_size - cursor) {
            say("ADDRESS OUT OF RANGE", "");
            return;
        }
        value += cursor;
    } else if (sign < 0) {
        if (value > cursor) {
            say("ADDRESS OUT OF RANGE", "");
            return;
        }
        value = cursor - value;
    }
    if (value >= file_size) {
        say("ADDRESS OUT OF RANGE", "");
        return;
    }
    move_to(value);
}

static int matches(uint32_t offset) {
    for (uint32_t i = 0; i < pattern_len; ++i)
        if (get_byte(offset + i) != pattern[i])
            return 0;
    return 1;
}

/* Looks for the pattern after (or before) the cursor, wrapping around.
 * Esc or Ctrl+C stops a long search. */
static void search(int forward) {
    if (!pattern_len) {
        say("NO PATTERN: CTRL+F", "");
        return;
    }
    if (pattern_len > file_size) {
        say("NOT FOUND", "");
        return;
    }
    uint32_t last = file_size - pattern_len; /* the last offset a match can start at */
    uint32_t at = cursor;
    for (uint32_t step = 1; step <= file_size; ++step) {
        if (forward)
            at = at >= last ? 0 : at + 1u;
        else
            at = at == 0 ? last : at - 1u;
        if ((step & 0x3FFFu) == 0) {
            fnd_key_t k;
            if (fnd_con_pollkey(&k) == FND_OK && is_cancel(&k)) {
                say("SEARCH CANCELLED", "");
                return;
            }
        }
        if (matches(at)) {
            move_to(at);
            say_address("FOUND @", at);
            return;
        }
    }
    say("NOT FOUND", "");
}

static void find(void) {
    char text[INPUT_CAP];
    uint32_t len = 0;
    if (!prompt(ascii_pane ? "Find text: " : "Find hex bytes: ", text, sizeof text) || !text[0])
        return;
    if (ascii_pane) {
        for (; text[len] && len < PAT_CAP; ++len)
            pattern[len] = (uint8_t)text[len];
        if (text[len]) {
            say("PATTERN TOO LONG", "");
            return;
        }
    } else {
        uint32_t digits = 0;
        int high = 0;
        for (const char *s = text; *s; ++s) {
            if (*s == ' ')
                continue;
            int d = hex_digit((uint8_t)*s);
            if (d < 0) {
                say("BAD HEX BYTES", "");
                return;
            }
            if (len >= PAT_CAP) {
                say("PATTERN TOO LONG", "");
                return;
            }
            if (digits++ % 2u == 0) {
                high = d;
                pattern[len] = (uint8_t)(d << 4);
                ++len;
            } else {
                pattern[len - 1u] = (uint8_t)(high << 4 | d);
            }
        }
        if (digits % 2u) {
            say("ODD NUMBER OF DIGITS", "");
            return;
        }
    }
    pattern_len = len;
    search(1);
}

/* ---- keys ---- */

static void key_press(const fnd_key_t *k) {
    if (confirm_quit) {
        confirm_quit = 0;
        message[0] = 0;
        if (k->code == FND_KEY_CHAR && (k->ch == 'y' || k->ch == 'Y'))
            quit = 1;
        return;
    }
    message[0] = 0;
    uint32_t mods = k->mods;
    if (k->code == FND_KEY_CHAR && (mods & FND_MOD_CTRL)) {
        switch (k->ch) {
        case 's': save(); break;
        case 'q':
            if (ov_count) {
                confirm_quit = 1;
                uint32_t n = append(message, sizeof message, 0, "Discard ");
                n = append_number(message, sizeof message, n, ov_count);
                append(message, sizeof message, n, " changed bytes? (y/n)");
            } else {
                quit = 1;
            }
            break;
        case 'z': undo(); break;
        case 'y': redo(); break;
        case 'f': find(); break;
        case 'n': search(1); break;
        case 'p': search(0); break;
        case 'l': goto_address(); break;
        case 'w': tcon_invalidate(screen); break;
        case 'g': say("Tab:pane Ctrl+Home/End PgUp/PgDn Del:zero Bksp:back", ""); break;
        default: break;
        }
        return;
    }
    if (mods & FND_MOD_ALT)
        return;
    uint32_t page = view_rows * per_row;
    switch (k->code) {
    case FND_KEY_LEFT: move_to(cursor ? cursor - 1u : 0); return;
    case FND_KEY_RIGHT: move_to(cursor + 1u); return;
    case FND_KEY_UP: move_to(cursor >= per_row ? cursor - per_row : cursor); return;
    case FND_KEY_DOWN: move_to(file_size - cursor > per_row ? cursor + per_row : cursor); return;
    case FND_KEY_PAGE_UP: move_to(cursor >= page ? cursor - page : cursor % per_row); return;
    case FND_KEY_PAGE_DOWN: {
        uint32_t next = file_size - cursor > page ? cursor + page : cursor;
        move_to(next);
        return;
    }
    case FND_KEY_HOME: move_to(mods & FND_MOD_CTRL ? 0 : cursor / per_row * per_row); return;
    case FND_KEY_END: move_to(mods & FND_MOD_CTRL ? file_size - 1u : cursor / per_row * per_row + per_row - 1u); return;
    case FND_KEY_TAB: ascii_pane ^= 1u; nibble = 0; return;
    case FND_KEY_ESC: ascii_pane = nibble = 0; return;
    case FND_KEY_BACKSPACE: move_to(cursor ? cursor - 1u : 0); return;
    case FND_KEY_DELETE: change_byte(cursor, 0, 0); move_to(cursor + 1u); return;
    default: break;
    }
    if (k->code != FND_KEY_CHAR)
        return;
    if (ascii_pane) {
        if (k->ch >= 32u && k->ch <= 126u) {
            change_byte(cursor, (uint8_t)k->ch, 0);
            move_to(cursor + 1u);
        }
        return;
    }
    int d = k->ch < 128u ? hex_digit(k->ch) : -1;
    if (d < 0)
        return;
    uint8_t old = get_byte(cursor);
    if (nibble) {
        change_byte(cursor, (uint8_t)((old & 0xF0u) | (uint32_t)d), 1);
        move_to(cursor + 1u);
    } else {
        change_byte(cursor, (uint8_t)((old & 15u) | (uint32_t)d << 4), 0);
        if (!read_only)
            nibble = 1;
    }
}

/* ---- start ---- */

static int32_t open_file(void) {
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status != FND_OK)
        return cmd_report("hex", path, status);
    if (st.type == FND_TYPE_DIR)
        return cmd_report("hex", path, FND_E_IS_DIR);
    if (st.size_hi) {
        cmd_err("hex: ");
        cmd_err(path);
        cmd_err(": file too large (limit 4 GiB)\n");
        return FND_E_LIMIT;
    }
    if (st.size_lo == 0) {
        cmd_err("hex: ");
        cmd_err(path);
        cmd_err(": empty file has nothing to edit\n");
        return FND_E_BAD_ARG;
    }
    file_size = st.size_lo;
    status = fnd_file_open(path, FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &file);
    if (status != FND_OK) {
        read_only = 1;
        status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &file);
    }
    if (status != FND_OK)
        return cmd_report("hex", path, status);
    return FND_OK;
}

static int32_t hex(uint32_t argc) {
    if (argc != 2u)
        return cmd_usage("hex path");
    path = fnd_argv(1);
    int32_t result = open_file();
    if (result != FND_OK)
        return result;
    fnd_status status = tcon_open(&screen);
    if (status != FND_OK) {
        fnd_close(file);
        return cmd_report("hex", 0, status);
    }
    cols = tcon_cols(screen);
    rows = tcon_rows(screen);
    addr_digits = file_size <= 0x10000u ? 4u : file_size <= 0x1000000u ? 6u : 8u;
    per_row = 16;
    while (per_row > 4u && addr_digits + 3u + 4u * per_row > cols)
        per_row /= 2u;
    if (rows < 8u || addr_digits + 3u + 4u * per_row > cols) {
        tcon_close(screen);
        fnd_close(file);
        return cmd_report("hex", "screen too small", FND_E_UNSUPPORTED);
    }
    view_rows = rows - 5u;
    if (read_only)
        say("READ ONLY FILE", "");

    while (!quit) {
        draw();
        fnd_key_t key;
        if (read_key(&key) != FND_OK)
            break;
        /* Take what is already queued before drawing again. */
        for (uint32_t n = 0; n < 64u; ++n) {
            key_press(&key);
            if (quit || fnd_con_pollkey(&key) != FND_OK)
                break;
        }
    }
    tcon_close(screen);
    fnd_close(file);
    if (io_failed)
        cmd_err("hex: read error\n");
    if (ov_count)
        cmd_err("UNSAVED CHANGES DISCARDED\n");
    return FND_OK;
}

CMD_MAIN(hex)
