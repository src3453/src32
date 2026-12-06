/* more / less [-n LINES] [FILE...]: a pager (doc/spec_Foundation_shell.md
 * section 10.3). The text comes from the files or from STDIN (a pipe or a
 * redirection) and the keys from CONSOLE, so `ls /bin | more` works.
 *
 * The input is read into memory (TEXT_MAX bytes at most) and cut into screen
 * rows once. Going forward prints rows below the earlier ones so that they stay
 * in the screen's scroll-back, like a classic more; going backward clears the
 * screen and redraws the page that ends at the new row. `more` ends at the end
 * of the text, `less` (built from the same file, see less.c) waits for q. When
 * STDOUT is not the console the text is just copied. */
#include "cmd.h"

#ifdef PAGER_LESS
#define NAME "less"
#define EXIT_AT_END 0
#else
#define NAME "more"
#define EXIT_AT_END 1
#endif
#define USAGE NAME " [-n LINES] [FILE...]"
#define TEXT_MAX (128u * 1024u)
#define ROWS_MAX 32768u
#define PATTERN_MAX 64u

static uint8_t *text;
static uint32_t text_len, truncated;
static uint32_t *rows; /* start offset of each screen row; rows[row_count] = text_len */
static uint32_t row_count;
static uint32_t width, page; /* cells per row; rows per page */
static uint32_t bottom;      /* rows [bottom - page, bottom) are on the screen */
static char pattern[PATTERN_MAX + 1u];
static uint32_t pattern_len;

static char output[FND_IPC_MAX_DATA];
static uint32_t output_len;

static void flush(void) {
    if (output_len)
        (void)fnd_write(fnd_console(), output, output_len, 0);
    output_len = 0;
}

static void put(const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        if (output_len == sizeof output)
            flush();
        output[output_len++] = s[i];
    }
}

static void puts_(const char *s) { put(s, cmd_len(s)); }

/* The scalar value at text[i] and its length in bytes; 0xFFFFFFFF if invalid. */
static uint32_t decode(uint32_t i, uint32_t *cp) {
    uint32_t b = text[i], need, v;
    if (b < 0x80u) {
        *cp = b;
        return 1;
    }
    if (b >= 0xC2u && b <= 0xDFu)
        need = 1, v = b & 0x1Fu;
    else if ((b & 0xF0u) == 0xE0u)
        need = 2, v = b & 0x0Fu;
    else if (b >= 0xF0u && b <= 0xF4u)
        need = 3, v = b & 0x07u;
    else
        goto bad;
    if (i + need >= text_len)
        goto bad;
    for (uint32_t k = 1; k <= need; ++k) {
        uint32_t c = text[i + k];
        if ((c & 0xC0u) != 0x80u)
            goto bad;
        v = v << 6 | (c & 0x3Fu);
    }
    *cp = v;
    return need + 1u;
bad:
    *cp = 0xFFFFFFFFu;
    return 1;
}

static int is_wide(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x115Fu) || (cp >= 0x2E80u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) || (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE6Fu) || (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) || (cp >= 0x20000u && cp <= 0x3FFFDu);
}

/* Cells a scalar takes at column col. */
static uint32_t cell_width(uint32_t cp, uint32_t col) {
    if (cp == '\t')
        return 8u - (col & 7u);
    if (cp < 0x20u || cp == 0x7Fu)
        return 2u; /* shown as ^X */
    return is_wide(cp) ? 2u : 1u;
}

/* The end of the screen row that starts at i (a newline is part of its row). */
static uint32_t row_end(uint32_t i) {
    uint32_t col = 0;
    while (i < text_len) {
        uint32_t cp, n = decode(i, &cp);
        if (cp == '\n')
            return i + 1u;
        if (cp == '\r') {
            ++i;
            continue;
        }
        uint32_t w = cell_width(cp, col);
        if (col + w > width && col > 0)
            return i;
        col += w;
        i += n;
    }
    return i;
}

static void render_row(uint32_t r) {
    uint32_t col = 0;
    for (uint32_t i = rows[r], end = rows[r + 1u]; i < end;) {
        uint32_t cp, n = decode(i, &cp);
        if (cp == '\n' || cp == '\r') {
            i += n;
            continue;
        }
        if (cp == '\t') {
            for (uint32_t w = cell_width(cp, col); w; --w)
                put(" ", 1);
            col += cell_width(cp, col);
        } else if (cp < 0x20u || cp == 0x7Fu) {
            char c[2] = {'^', (char)(cp == 0x7Fu ? '?' : cp + 64u)};
            put(c, 2);
            col += 2u;
        } else if (cp == 0xFFFFFFFFu) {
            put("?", 1);
            ++col;
        } else {
            put((const char *)text + i, n);
            col += cell_width(cp, col);
        }
        i += n;
    }
    put("\n", 1);
}

static void index_rows(void) {
    row_count = 0;
    for (uint32_t i = 0; i < text_len;) {
        if (row_count >= ROWS_MAX) {
            text_len = i;
            truncated = 1;
            break;
        }
        rows[row_count++] = i;
        i = row_end(i);
    }
    rows[row_count] = text_len;
}

static void print_forward(uint32_t n) {
    for (; n && bottom < row_count; --n)
        render_row(bottom++);
}

/* Shows the page that ends at row nb. */
static void redraw(uint32_t nb) {
    uint32_t least = page < row_count ? page : row_count;
    if (nb < least)
        nb = least;
    if (nb > row_count)
        nb = row_count;
    puts_("\033[2J\033[H");
    for (uint32_t r = nb > page ? nb - page : 0; r < nb; ++r)
        render_row(r);
    bottom = nb;
}

static void put_dec(uint32_t v) {
    char t[11];
    uint32_t n = 0;
    do
        t[n++] = (char)('0' + v % 10u), v /= 10u;
    while (v);
    while (n)
        put(&t[--n], 1);
}

static void prompt(const char *message, int at_end, int has_next) {
    puts_("\033[7m");
    if (message) {
        puts_(message);
    } else if (at_end) {
        puts_(has_next ? "(END - space: next file)" : "(END)");
        if (truncated)
            puts_(" (truncated)");
    } else {
        puts_(NAME " (");
        put_dec(row_count ? bottom * 100u / row_count : 100u);
        puts_("%)");
        if (truncated)
            puts_(" (truncated)");
    }
    puts_("\033[0m");
    flush();
}

static void encode(uint32_t cp, char *buf, uint32_t *n) {
    if (cp < 0x80u) {
        buf[0] = (char)cp, *n = 1;
    } else if (cp < 0x800u) {
        buf[0] = (char)(0xC0u | cp >> 6), buf[1] = (char)(0x80u | (cp & 0x3Fu)), *n = 2;
    } else if (cp < 0x10000u) {
        buf[0] = (char)(0xE0u | cp >> 12), buf[1] = (char)(0x80u | (cp >> 6 & 0x3Fu));
        buf[2] = (char)(0x80u | (cp & 0x3Fu)), *n = 3;
    } else {
        buf[0] = (char)(0xF0u | cp >> 18), buf[1] = (char)(0x80u | (cp >> 12 & 0x3Fu));
        buf[2] = (char)(0x80u | (cp >> 6 & 0x3Fu)), buf[3] = (char)(0x80u | (cp & 0x3Fu)), *n = 4;
    }
}

/* Reads a search pattern on the prompt row; 0 if cancelled or empty. */
static int read_pattern(void) {
    char entry[PATTERN_MAX + 1u];
    uint32_t len = 0;
    for (;;) {
        puts_("\r\033[K/");
        put(entry, len);
        flush();
        fnd_key_t key;
        if (fnd_con_getkey(&key) != FND_OK || key.code == FND_KEY_ESC)
            return 0;
        if (key.code == FND_KEY_ENTER)
            break;
        if (key.code == FND_KEY_BACKSPACE) {
            while (len && (((uint8_t)entry[len - 1u]) & 0xC0u) == 0x80u)
                --len;
            if (len)
                --len;
        } else if (key.code == FND_KEY_CHAR && key.ch >= 0x20u) {
            char buf[4];
            uint32_t n;
            encode(key.ch, buf, &n);
            if (len + n <= PATTERN_MAX)
                for (uint32_t i = 0; i < n; ++i)
                    entry[len++] = buf[i];
        }
    }
    if (!len)
        return 0;
    for (uint32_t i = 0; i < len; ++i)
        pattern[i] = entry[i];
    pattern_len = len;
    return 1;
}

/* Moves the page so that the next match after the screen is on it. */
static int search(void) {
    uint32_t from = bottom < row_count ? rows[bottom] : text_len;
    for (uint32_t o = from; o + pattern_len <= text_len; ++o) {
        uint32_t k = 0;
        while (k < pattern_len && text[o + k] == (uint8_t)pattern[k])
            ++k;
        if (k != pattern_len)
            continue;
        uint32_t r = 0;
        while (r + 1u < row_count && rows[r + 1u] <= o)
            ++r;
        redraw(r + page);
        return 1;
    }
    return 0;
}

/* Pages the text in memory. Returns 1 to go on to the next file, 0 to quit. */
static int pager(int has_next) {
    index_rows();
    bottom = 0;
    print_forward(page);
    const char *message = 0;
    for (;;) {
        int at_end = bottom >= row_count;
        if (at_end && EXIT_AT_END) {
            flush();
            return 1;
        }
        prompt(message, at_end, has_next);
        message = 0;
        fnd_key_t key;
        if (fnd_con_getkey(&key) != FND_OK) {
            puts_("\r\033[K");
            flush();
            return 0;
        }
        puts_("\r\033[K");
        uint32_t c = key.code == FND_KEY_CHAR ? key.ch : 0;
        if (c == 'q' || c == 'Q' || key.code == FND_KEY_ESC) {
            flush();
            return 0;
        }
        if (c == ' ' || c == 'f' || key.code == FND_KEY_PAGE_DOWN) {
            if (at_end) {
                if (has_next && c == ' ') {
                    flush();
                    return 1;
                }
            } else {
                print_forward(page);
            }
        } else if (c == 'j' || c == 'e' || key.code == FND_KEY_ENTER || key.code == FND_KEY_DOWN) {
            print_forward(1);
        } else if (c == 'b' || key.code == FND_KEY_PAGE_UP) {
            redraw(bottom > page ? bottom - page : 0);
        } else if (c == 'k' || c == 'y' || key.code == FND_KEY_UP) {
            redraw(bottom ? bottom - 1u : 0);
        } else if (c == 'g' || key.code == FND_KEY_HOME) {
            redraw(0);
        } else if (c == 'G' || key.code == FND_KEY_END) {
            redraw(row_count);
        } else if (c == '/') {
            if (read_pattern() && !search())
                message = "Pattern not found";
            puts_("\r\033[K");
        } else if (c == 'n') {
            if (!pattern_len)
                message = "No previous search";
            else if (!search())
                message = "Pattern not found";
        }
    }
}

static int same(const char *a, const char *b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static int number(const char *s, uint32_t *out) {
    uint32_t v = 0;
    if (!*s)
        return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || v > 100000u)
            return 0;
        v = v * 10u + (uint32_t)(*s - '0');
    }
    *out = v;
    return v > 0;
}

static void append(const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n && text_len < TEXT_MAX; ++i)
        text[text_len++] = (uint8_t)s[i];
}

/* Appends the stream to text; sets truncated if it did not fit. */
static fnd_status load(fnd_handle h) {
    for (;;) {
        uint32_t room = TEXT_MAX - text_len, got = 0;
        if (!room) {
            uint8_t probe;
            fnd_status status = fnd_read(h, &probe, 1, &got);
            if (status == FND_OK && got)
                truncated = 1;
            return status;
        }
        fnd_status status = fnd_read(h, text + text_len, room < FND_IPC_MAX_DATA ? room : FND_IPC_MAX_DATA, &got);
        if (status != FND_OK || got == 0)
            return status;
        text_len += got;
    }
}

static int is_console(fnd_handle h) {
    fnd_stat_t st;
    return fnd_stream_stat(h, &st) == FND_OK && st.type == FND_TYPE_CONSOLE;
}

/* STDOUT is not the console: copy like cat. */
static fnd_status copy(fnd_handle h) {
    static uint8_t buf[FND_IPC_MAX_DATA];
    for (;;) {
        uint32_t got = 0;
        fnd_status status = fnd_read(h, buf, sizeof buf, &got);
        if (status != FND_OK || got == 0)
            return status;
        status = fnd_write(fnd_std_out(), buf, got, 0);
        if (status != FND_OK)
            return status;
    }
}

static fnd_status open_input(const char *path, fnd_handle *h) {
    if (same(path, "-")) {
        *h = fnd_std_in();
        return FND_OK;
    }
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status == FND_OK && st.type == FND_TYPE_DIR)
        status = FND_E_IS_DIR;
    return status == FND_OK ? fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, h) : status;
}

static int32_t run(uint32_t argc) {
    uint32_t first = 1, lines = 0;
    for (; first < argc; ++first) {
        const char *arg = fnd_argv(first);
        if (arg[0] != '-' || !arg[1])
            break;
        if (same(arg, "--")) {
            ++first;
            break;
        }
        if (same(arg, "-n") && first + 1u < argc && number(fnd_argv(first + 1u), &lines))
            ++first;
        else
            return cmd_usage(USAGE);
    }
    uint32_t files = argc - first;
    if (!files && is_console(fnd_std_in()))
        return cmd_usage(USAGE);

    int32_t result = FND_OK;
    int interactive = is_console(fnd_std_out());
    if (!interactive) {
        for (uint32_t i = 0; i < (files ? files : 1u); ++i) {
            const char *path = files ? fnd_argv(first + i) : "-";
            fnd_handle h;
            fnd_status status = open_input(path, &h);
            if (status == FND_OK) {
                status = copy(h);
                if (h != fnd_std_in())
                    fnd_close(h);
            }
            if (status != FND_OK) {
                int32_t code = cmd_report(NAME, files ? path : 0, status);
                if (result == FND_OK)
                    result = code;
            }
        }
        return result;
    }

    uint32_t cols, screen_rows;
    fnd_status status = fnd_con_size(&cols, &screen_rows);
    if (status != FND_OK)
        return cmd_report(NAME, 0, status);
    if (cols < 12u || screen_rows < 3u)
        return cmd_report(NAME, "screen too small", FND_E_UNSUPPORTED);
    width = cols - 1u; /* the last cell stays free so a full row does not wrap twice */
    page = lines ? lines : screen_rows - 1u;
    text = fnd_mem_alloc(TEXT_MAX);
    rows = fnd_mem_alloc((ROWS_MAX + 1u) * 4u);
    if (!text || !rows) {
        fnd_mem_free(text);
        fnd_mem_free(rows);
        return cmd_report(NAME, 0, FND_E_NO_MEMORY);
    }
    for (uint32_t i = 0; i < (files ? files : 1u); ++i) {
        const char *path = files ? fnd_argv(first + i) : "-";
        fnd_handle h;
        text_len = truncated = 0;
        status = open_input(path, &h);
        if (status == FND_OK) {
            if (files > 1u) {
                append("::::::::::::::\n", 15);
                append(path, cmd_len(path));
                append("\n::::::::::::::\n", 16);
            }
            status = load(h);
            if (h != fnd_std_in())
                fnd_close(h);
        }
        if (status != FND_OK) {
            int32_t code = cmd_report(NAME, files ? path : 0, status);
            if (result == FND_OK)
                result = code;
            continue;
        }
        if (!pager(i + 1u < files))
            break;
    }
    fnd_mem_free(text);
    fnd_mem_free(rows);
    return result;
}

CMD_MAIN(run)
