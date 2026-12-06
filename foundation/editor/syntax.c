/* Line by line highlighting of /bin/edit (edit.h). A state carries what is
 * still open at the end of a line: a block comment or a triple quoted string. */
#include "edit.h"

enum { LANG_TEXT, LANG_C, LANG_SOL, LANG_SHELL, LANG_PYTHON, LANG_ASM, LANG_YAML, LANG_MARKDOWN, LANGS };
enum { ST_NONE, ST_BLOCK_COMMENT, ST_TRIPLE_DOUBLE, ST_TRIPLE_SINGLE, ST_FENCE };

struct lang {
    const char *name;
    const char *extensions; /* space separated, with a space at both ends */
    const char *line_comment;
    const char *quotes;
    const char *keywords, *types; /* space separated, with a space at both ends */
};

static const struct lang langs[LANGS] = {
    {"Text", "", 0, "", "", ""},
    {"C", " c h cc cpp hpp rs ", "//", "\"'",
     " if else for while do switch case default break continue return goto sizeof typedef struct union enum "
     "static extern const volatile inline restrict class public private protected virtual template typename "
     "namespace using new delete this operator true false nullptr fn let mut pub impl use mod match loop "
     "trait where unsafe ",
     " void char short int long float double signed unsigned bool size_t int8_t int16_t int32_t int64_t "
     "uint8_t uint16_t uint32_t uint64_t uintptr_t u8 u16 u32 u64 i8 i16 i32 i64 usize isize str "},
    {"sol", " sol ", "#", "\"'",
     " fn if else while end local return include import const struct ",
     " dup drop swap over rot add sub mul div mod and or xor not shl shr eq ne lt gt le ge load store "},
    {"Shell", " sh fsh ", "#", "\"'",
     " if then else elif fi for do done while until case esac in function return exit cd set export ", " "},
    {"Python", " py ", "#", "\"'",
     " def class if elif else for while try except finally with as import from return yield pass break "
     "continue raise lambda global nonlocal assert del and or not in is True False None async await ",
     " int str bytes float bool list dict set tuple object self "},
    {"Asm", " a s asm ", ";", "\"'", " ", " "},
    {"YAML", " yaml yml ", "#", "\"'", " true false null ", " "},
    {"Markdown", " md ", 0, "", "", ""},
};

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_word(int c) {
    return is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z') || c == '_' || (c & 0x80);
}

/* Whether [s, s + len) is one of the words of list. */
static int in_list(const char *list, const char *s, uint32_t len) {
    while (*list) {
        while (*list == ' ')
            ++list;
        uint32_t i = 0;
        while (i < len && list[i] == s[i])
            ++i;
        if (i == len && (list[i] == ' ' || !list[i]))
            return 1;
        while (*list && *list != ' ')
            ++list;
    }
    return 0;
}

uint32_t syntax_detect(const char *path) {
    const char *dot = 0;
    for (const char *p = path; *p; ++p) {
        if (*p == '.')
            dot = p + 1;
        else if (*p == '/')
            dot = 0;
    }
    if (!dot)
        return LANG_TEXT;
    char ext[8];
    uint32_t n = 0;
    while (dot[n] && n < sizeof ext) {
        ext[n] = (char)lower((uint8_t)dot[n]);
        ++n;
    }
    if (!n || n == sizeof ext)
        return LANG_TEXT;
    for (uint32_t i = 1; i < LANGS; ++i)
        if (in_list(langs[i].extensions, ext, n))
            return i;
    return LANG_TEXT;
}

const char *syntax_name(uint32_t lang) { return langs[lang < LANGS ? lang : LANG_TEXT].name; }

static void paint(uint8_t *hl, uint32_t from, uint32_t to, uint8_t color) {
    if (hl)
        while (from < to)
            hl[from++] = color;
}

static int starts(const char *s, uint32_t len, uint32_t at, const char *prefix) {
    for (; *prefix; ++prefix, ++at)
        if (at >= len || s[at] != *prefix)
            return 0;
    return 1;
}

/* The index after the closing marker, or len + 1 if the line ends first. */
static uint32_t find_close(const char *s, uint32_t len, uint32_t at, const char *marker, uint32_t n) {
    for (; at + n <= len; ++at)
        if (starts(s, len, at, marker))
            return at + n;
    return len + 1u;
}

static uint32_t markdown_line(const char *s, uint32_t len, uint32_t state, uint8_t *hl) {
    int fence = starts(s, len, 0, "```");
    if (state == ST_FENCE) {
        paint(hl, 0, len, HL_STRING);
        return fence ? ST_NONE : ST_FENCE;
    }
    if (fence) {
        paint(hl, 0, len, HL_STRING);
        return ST_FENCE;
    }
    uint8_t color = len && s[0] == '#' ? HL_KEYWORD : len && s[0] == '>' ? HL_COMMENT : HL_TEXT;
    paint(hl, 0, len, color);
    return ST_NONE;
}

uint32_t syntax_line(uint32_t lang, const char *s, uint32_t len, uint32_t state, uint8_t *hl) {
    if (lang == LANG_MARKDOWN)
        return markdown_line(s, len, state, hl);
    paint(hl, 0, len, HL_TEXT);
    if (lang == LANG_TEXT || lang >= LANGS)
        return ST_NONE;
    const struct lang *l = &langs[lang];
    uint32_t i = 0;
    if (state != ST_NONE) {
        const char *marker = state == ST_BLOCK_COMMENT ? "*/" : state == ST_TRIPLE_DOUBLE ? "\"\"\"" : "'''";
        uint8_t color = state == ST_BLOCK_COMMENT ? HL_COMMENT : HL_STRING;
        uint32_t end = find_close(s, len, 0, marker, state == ST_BLOCK_COMMENT ? 2u : 3u);
        paint(hl, 0, end > len ? len : end, color);
        if (end > len)
            return state;
        i = end;
    }
    if (lang == LANG_C && !state) {
        uint32_t k = 0;
        while (k < len && (s[k] == ' ' || s[k] == '\t'))
            ++k;
        if (k < len && s[k] == '#') {
            uint32_t end = k + 1u;
            while (end < len && is_word((uint8_t)s[end]))
                ++end;
            paint(hl, k, end, HL_PREPROC);
            i = end;
        }
    }
    while (i < len) {
        int c = (uint8_t)s[i];
        if (lang == LANG_C && c == '/' && i + 1u < len && s[i + 1u] == '*') {
            uint32_t end = find_close(s, len, i + 2u, "*/", 2);
            paint(hl, i, end > len ? len : end, HL_COMMENT);
            if (end > len)
                return ST_BLOCK_COMMENT;
            i = end;
            continue;
        }
        if (lang == LANG_PYTHON && (starts(s, len, i, "\"\"\"") || starts(s, len, i, "'''"))) {
            const char *marker = c == '"' ? "\"\"\"" : "'''";
            uint32_t end = find_close(s, len, i + 3u, marker, 3);
            paint(hl, i, end > len ? len : end, HL_STRING);
            if (end > len)
                return c == '"' ? ST_TRIPLE_DOUBLE : ST_TRIPLE_SINGLE;
            i = end;
            continue;
        }
        /* '#' in shell and YAML starts a comment only at a word boundary. */
        if (l->line_comment && starts(s, len, i, l->line_comment) &&
            (!(lang == LANG_SHELL || lang == LANG_YAML) || !i || s[i - 1u] == ' ' || s[i - 1u] == '\t')) {
            paint(hl, i, len, HL_COMMENT);
            break;
        }
        int quote = 0;
        for (const char *q = l->quotes; *q; ++q)
            quote |= c == *q;
        if (quote) {
            uint32_t end = i + 1u;
            while (end < len && (uint8_t)s[end] != c)
                end += s[end] == '\\' && end + 1u < len ? 2u : 1u;
            if (end < len)
                ++end;
            else if (c == '\'' && lang == LANG_C) { /* a Rust lifetime */
                ++i;
                continue;
            }
            paint(hl, i, end, HL_STRING);
            i = end;
            continue;
        }
        if (is_word(c)) {
            uint32_t end = i + 1u;
            while (end < len && is_word((uint8_t)s[end]))
                ++end;
            if (is_digit(c))
                paint(hl, i, end, HL_NUMBER);
            else if (in_list(l->keywords, s + i, end - i))
                paint(hl, i, end, HL_KEYWORD);
            else if (in_list(l->types, s + i, end - i))
                paint(hl, i, end, HL_TYPE);
            i = end;
            continue;
        }
        ++i;
    }
    return ST_NONE;
}
