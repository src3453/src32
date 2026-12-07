/* color [-b BG] [FG]: sets the console text colors by palette index (0-255)
 * with SGR 38;5;n / 48;5;n. Sent through the CONSOLE role, so it applies even
 * when STDOUT is redirected. No arguments restores the defaults (SGR 0). */
#include "cmd.h"

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

/* Decimal 0-255 only. */
static int parse_index(const char *s, uint32_t *out) {
    uint32_t v = 0, n = 0;
    for (; *s >= '0' && *s <= '9'; ++s, ++n) {
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > 255u)
            return 0;
    }
    if (*s || !n)
        return 0;
    *out = v;
    return 1;
}

static char *put_dec(char *p, uint32_t v) {
    if (v >= 100u) *p++ = (char)('0' + v / 100u);
    if (v >= 10u) *p++ = (char)('0' + v / 10u % 10u);
    *p++ = (char)('0' + v % 10u);
    return p;
}

static char *put_sgr(char *p, uint32_t base, uint32_t index) {
    if (p[-1] != '[')
        *p++ = ';';
    p = put_dec(p, base);
    *p++ = ';';
    *p++ = '5';
    *p++ = ';';
    return put_dec(p, index);
}

#define USAGE "color [-b BG] [FG]"

static int32_t color(uint32_t argc) {
    uint32_t fg = 0, bg = 0;
    int has_fg = 0, has_bg = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *arg = fnd_argv(i);
        if (equal(arg, "-b")) {
            if (has_bg || i + 1u >= argc || !parse_index(fnd_argv(++i), &bg))
                return cmd_usage(USAGE);
            has_bg = 1;
        } else if (!has_fg && parse_index(arg, &fg)) {
            has_fg = 1;
        } else {
            return cmd_usage(USAGE);
        }
    }
    if (!fnd_console())
        return cmd_report("color", 0, FND_E_BAD_HANDLE);
    char text[40], *p = text;
    *p++ = '\x1b';
    *p++ = '[';
    if (!has_fg && !has_bg)
        *p++ = '0';
    if (has_fg) p = put_sgr(p, 38, fg);
    if (has_bg) p = put_sgr(p, 48, bg);
    *p++ = 'm';
    *p = 0;
    fnd_status status = fnd_con_write(text);
    return status == FND_OK ? FND_OK : cmd_report("color", 0, status);
}

CMD_MAIN(color)
