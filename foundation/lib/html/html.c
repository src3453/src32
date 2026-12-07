/* libhtml: HTML parser and layout engine. See foundation/include/foundation/libhtml.h. */
#include <foundation/libhtml.h>

/* ---------------------------------------------------------------- tags */

#define F_BLOCK 1u  /* block-level for implied </p> and layout defaults */
#define F_VOID 2u   /* no end tag, no children */
#define F_RAW 4u    /* the content is text up to the end tag */
#define F_CLOSEP 8u /* an open <p> ends before it */
#define F_HIDDEN 16u

typedef struct {
    const char *name;
    uint8_t flags;
} tag_info;

#define BP (F_BLOCK | F_CLOSEP)
static const tag_info TAGS[HTML_T_COUNT] = {
    [HTML_T_UNKNOWN] = {"", 0},
    [HTML_T_HTML] = {"html", 0},
    [HTML_T_HEAD] = {"head", F_HIDDEN},
    [HTML_T_TITLE] = {"title", F_RAW | F_HIDDEN},
    [HTML_T_META] = {"meta", F_VOID | F_HIDDEN},
    [HTML_T_LINK] = {"link", F_VOID | F_HIDDEN},
    [HTML_T_BASE] = {"base", F_VOID | F_HIDDEN},
    [HTML_T_STYLE] = {"style", F_RAW | F_HIDDEN},
    [HTML_T_SCRIPT] = {"script", F_RAW | F_HIDDEN},
    [HTML_T_NOSCRIPT] = {"noscript", F_HIDDEN},
    [HTML_T_TEMPLATE] = {"template", F_HIDDEN},
    [HTML_T_BODY] = {"body", 0},
    [HTML_T_P] = {"p", BP},
    [HTML_T_DIV] = {"div", BP},
    [HTML_T_SECTION] = {"section", BP},
    [HTML_T_ARTICLE] = {"article", BP},
    [HTML_T_NAV] = {"nav", BP},
    [HTML_T_HEADER] = {"header", BP},
    [HTML_T_FOOTER] = {"footer", BP},
    [HTML_T_MAIN] = {"main", BP},
    [HTML_T_ASIDE] = {"aside", BP},
    [HTML_T_FIGURE] = {"figure", BP},
    [HTML_T_FIGCAPTION] = {"figcaption", BP},
    [HTML_T_ADDRESS] = {"address", BP},
    [HTML_T_FORM] = {"form", BP},
    [HTML_T_FIELDSET] = {"fieldset", BP},
    [HTML_T_LEGEND] = {"legend", F_BLOCK},
    [HTML_T_DETAILS] = {"details", BP},
    [HTML_T_SUMMARY] = {"summary", F_BLOCK},
    [HTML_T_CENTER] = {"center", BP},
    [HTML_T_H1] = {"h1", BP},
    [HTML_T_H2] = {"h2", BP},
    [HTML_T_H3] = {"h3", BP},
    [HTML_T_H4] = {"h4", BP},
    [HTML_T_H5] = {"h5", BP},
    [HTML_T_H6] = {"h6", BP},
    [HTML_T_UL] = {"ul", BP},
    [HTML_T_OL] = {"ol", BP},
    [HTML_T_DL] = {"dl", BP},
    [HTML_T_PRE] = {"pre", BP},
    [HTML_T_BLOCKQUOTE] = {"blockquote", BP},
    [HTML_T_HR] = {"hr", F_VOID | BP},
    [HTML_T_TABLE] = {"table", BP},
    [HTML_T_CAPTION] = {"caption", F_BLOCK},
    [HTML_T_THEAD] = {"thead", F_BLOCK},
    [HTML_T_TBODY] = {"tbody", F_BLOCK},
    [HTML_T_TFOOT] = {"tfoot", F_BLOCK},
    [HTML_T_TR] = {"tr", F_BLOCK},
    [HTML_T_TD] = {"td", F_BLOCK},
    [HTML_T_TH] = {"th", F_BLOCK},
    [HTML_T_LI] = {"li", F_BLOCK},
    [HTML_T_DT] = {"dt", F_BLOCK},
    [HTML_T_DD] = {"dd", F_BLOCK},
    [HTML_T_BR] = {"br", F_VOID},
    [HTML_T_IMG] = {"img", F_VOID},
    [HTML_T_INPUT] = {"input", F_VOID},
    [HTML_T_WBR] = {"wbr", F_VOID},
    [HTML_T_A] = {"a", 0},
    [HTML_T_B] = {"b", 0},
    [HTML_T_STRONG] = {"strong", 0},
    [HTML_T_I] = {"i", 0},
    [HTML_T_EM] = {"em", 0},
    [HTML_T_U] = {"u", 0},
    [HTML_T_S] = {"s", 0},
    [HTML_T_STRIKE] = {"strike", 0},
    [HTML_T_DEL] = {"del", 0},
    [HTML_T_INS] = {"ins", 0},
    [HTML_T_CODE] = {"code", 0},
    [HTML_T_TT] = {"tt", 0},
    [HTML_T_KBD] = {"kbd", 0},
    [HTML_T_SAMP] = {"samp", 0},
    [HTML_T_VAR] = {"var", 0},
    [HTML_T_CITE] = {"cite", 0},
    [HTML_T_DFN] = {"dfn", 0},
    [HTML_T_Q] = {"q", 0},
    [HTML_T_MARK] = {"mark", 0},
    [HTML_T_SMALL] = {"small", 0},
    [HTML_T_BIG] = {"big", 0},
    [HTML_T_SUB] = {"sub", 0},
    [HTML_T_SUP] = {"sup", 0},
    [HTML_T_SPAN] = {"span", 0},
    [HTML_T_FONT] = {"font", 0},
    [HTML_T_LABEL] = {"label", 0},
    [HTML_T_ABBR] = {"abbr", 0},
    [HTML_T_BUTTON] = {"button", 0},
    [HTML_T_TEXTAREA] = {"textarea", F_RAW},
    [HTML_T_SELECT] = {"select", 0},
    [HTML_T_OPTION] = {"option", 0},
    [HTML_T_IFRAME] = {"iframe", F_RAW | F_HIDDEN},
    [HTML_T_OBJECT] = {"object", F_HIDDEN},
    [HTML_T_EMBED] = {"embed", F_VOID | F_HIDDEN},
    [HTML_T_SOURCE] = {"source", F_VOID | F_HIDDEN},
    [HTML_T_PARAM] = {"param", F_VOID | F_HIDDEN},
    [HTML_T_TRACK] = {"track", F_VOID | F_HIDDEN},
    [HTML_T_CANVAS] = {"canvas", F_HIDDEN},
    [HTML_T_SVG] = {"svg", F_HIDDEN},
    [HTML_T_AUDIO] = {"audio", F_HIDDEN},
    [HTML_T_VIDEO] = {"video", F_HIDDEN},
};

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static uint32_t str_len(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

/* name (n bytes, any case) equals the lower case NUL-terminated b */
static int name_eq(const char *a, uint32_t n, const char *b) {
    uint32_t i = 0;
    for (; i < n; ++i)
        if (!b[i] || lower(a[i]) != b[i]) return 0;
    return b[i] == 0;
}

static uint8_t find_tag(const char *name, uint32_t n) {
    for (uint32_t t = 1; t < HTML_T_COUNT; ++t)
        if (name_eq(name, n, TAGS[t].name)) return (uint8_t)t;
    return HTML_T_UNKNOWN;
}

/* ---------------------------------------------------------------- UTF-8 and entities */

static void utf8_put(char *out, uint32_t *n, uint32_t cp) {
    if (cp < 0x80) {
        out[(*n)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*n)++] = (char)(0xC0 | (cp >> 6));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[(*n)++] = (char)(0xE0 | (cp >> 12));
        out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*n)++] = (char)(0xF0 | (cp >> 18));
        out[(*n)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    }
}

/* Decodes the code point at s[*i] and advances *i. Bad bytes come back as themselves (Latin-1). */
static uint32_t next_cp(const char *s, uint32_t n, uint32_t *i) {
    uint32_t c = (uint8_t)s[*i], need, cp;
    ++*i;
    if (c < 0x80) return c;
    if (c >= 0xC2 && c < 0xE0) need = 1, cp = c & 0x1F;
    else if (c >= 0xE0 && c < 0xF0) need = 2, cp = c & 0x0F;
    else if (c >= 0xF0 && c < 0xF5) need = 3, cp = c & 0x07;
    else return c;
    if (*i + need > n) return c;
    for (uint32_t k = 0; k < need; ++k) {
        uint32_t b = (uint8_t)s[*i + k];
        if ((b & 0xC0) != 0x80) return c;
        cp = (cp << 6) | (b & 0x3F);
    }
    *i += need;
    return cp;
}

/* U+00A0..U+00FF */
static const char *const LATIN1[96] = {
    "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf", "laquo", "not", "shy",
    "reg", "macr", "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot", "cedil", "sup1", "ordm",
    "raquo", "frac14", "frac12", "frac34", "iquest", "Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig",
    "Ccedil", "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml", "ETH", "Ntilde", "Ograve",
    "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN",
    "szlig", "agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig", "ccedil", "egrave", "eacute", "ecirc",
    "euml", "igrave", "iacute", "icirc", "iuml", "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml",
    "divide", "oslash", "ugrave", "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml"};

typedef struct {
    const char *name;
    uint32_t cp;
} entity;

static const entity ENTITIES[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"hellip", 0x2026}, {"mdash", 0x2014},
    {"ndash", 0x2013}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"sbquo", 0x201A},
    {"bdquo", 0x201E}, {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"bull", 0x2022}, {"trade", 0x2122}, {"euro", 0x20AC},
    {"larr", 0x2190}, {"uarr", 0x2191}, {"rarr", 0x2192}, {"darr", 0x2193}, {"harr", 0x2194}, {"hearts", 0x2665},
    {"spades", 0x2660}, {"clubs", 0x2663}, {"diams", 0x2666}, {"infin", 0x221E}, {"ne", 0x2260}, {"le", 0x2264},
    {"ge", 0x2265}, {"asymp", 0x2248}, {"minus", 0x2212}, {"radic", 0x221A}, {"sum", 0x2211}, {"prod", 0x220F},
    {"thinsp", 0x2009}, {"ensp", 0x2002}, {"emsp", 0x2003}, {"zwnj", 0x200C}, {"zwj", 0x200D}, {"dagger", 0x2020},
    {"permil", 0x2030}, {"prime", 0x2032}, {"Prime", 0x2033}, {"oline", 0x203E}, {"loz", 0x25CA}, {"lang", 0x2329},
    {"rang", 0x232A}, {"alpha", 0x3B1}, {"beta", 0x3B2}, {"gamma", 0x3B3}, {"delta", 0x3B4}, {"pi", 0x3C0},
    {"sigma", 0x3C3}, {"omega", 0x3C9}, {"Omega", 0x3A9}, {"mu", 0x3BC}, {"lambda", 0x3BB},
};

/* s[i] is '&'. Writes the replacement to out and returns the source bytes consumed, or 0 if it is not a
 * character reference (the '&' is then literal). */
static uint32_t decode_ref(const char *s, uint32_t n, uint32_t i, char *out, uint32_t *olen) {
    uint32_t j = i + 1, cp = 0;
    if (j >= n) return 0;
    if (s[j] == '#') {
        uint32_t base = 10, digits = 0;
        ++j;
        if (j < n && (s[j] == 'x' || s[j] == 'X')) base = 16, ++j;
        while (j < n) {
            char c = s[j];
            uint32_t v;
            if (c >= '0' && c <= '9') v = (uint32_t)(c - '0');
            else if (base == 16 && lower(c) >= 'a' && lower(c) <= 'f') v = (uint32_t)(lower(c) - 'a' + 10);
            else break;
            if (cp < 0x110000u) cp = cp * base + v;
            ++digits, ++j;
        }
        if (!digits) return 0;
        if (j < n && s[j] == ';') ++j;
        if (cp == 0 || cp >= 0x110000u || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
        if (cp >= 0x80 && cp < 0xA0) { /* windows-1252 habits */
            static const uint16_t W[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030,
                                           0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C,
                                           0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D,
                                           0x17E, 0x178};
            cp = W[cp - 0x80];
        }
        utf8_put(out, olen, cp);
        return j - i;
    }
    uint32_t k = j;
    while (k < n && k - j < 10 && ((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z') || (s[k] >= '0' && s[k] <= '9'))) ++k;
    uint32_t len = k - j;
    if (!len) return 0;
    int found = 0;
    for (uint32_t e = 0; e < sizeof ENTITIES / sizeof ENTITIES[0] && !found; ++e) {
        const char *nm = ENTITIES[e].name;
        uint32_t m = 0;
        while (nm[m] && m < len && nm[m] == s[j + m]) ++m;
        if (!nm[m] && m == len) cp = ENTITIES[e].cp, found = 1;
    }
    for (uint32_t e = 0; e < 96 && !found; ++e) {
        const char *nm = LATIN1[e];
        uint32_t m = 0;
        while (nm[m] && m < len && nm[m] == s[j + m]) ++m;
        if (!nm[m] && m == len) cp = 0xA0 + e, found = 1;
    }
    if (!found) return 0;
    if (k < n && s[k] == ';') ++k;
    if (cp == 0xAD) return k - i; /* soft hyphen: nothing */
    utf8_put(out, olen, cp);
    return k - i;
}

/* ---------------------------------------------------------------- the tree */

#define MAX_DEPTH 48

static uint32_t node_new(html_doc *d, uint8_t type, uint8_t tag) {
    if (d->nnodes >= d->ncap) {
        d->overflow = 1;
        return HTML_NONE;
    }
    uint32_t id = d->nnodes++;
    html_node *n = &d->nodes[id];
    n->type = type, n->tag = tag, n->nattr = 0;
    n->parent = n->first = n->last = n->next = HTML_NONE;
    n->attr = d->nattrs;
    n->text = n->len = 0;
    return id;
}

static void append_child(html_doc *d, uint32_t parent, uint32_t child) {
    html_node *p = &d->nodes[parent];
    d->nodes[child].parent = parent;
    if (p->last == HTML_NONE) p->first = child;
    else d->nodes[p->last].next = child;
    p->last = child;
}

/* Copies/decodes src[0..n) into the pool as a NUL-terminated string; *off gets its offset. */
static int pool_text(html_doc *d, const char *src, uint32_t n, int decode, uint32_t *off, uint32_t *len) {
    if (d->ntext + n + 1 > d->tcap) {
        d->overflow = 1;
        return 0;
    }
    char *out = d->text + d->ntext;
    uint32_t o = 0, i = 0;
    while (i < n) {
        if (src[i] == '&' && decode) {
            uint32_t used = decode_ref(src, n, i, out, &o);
            if (used) {
                i += used;
                continue;
            }
        }
        if (src[i] == '\r' && decode) { /* CR LF and CR are newlines */
            out[o++] = '\n';
            i += (i + 1 < n && src[i + 1] == '\n') ? 2 : 1;
            continue;
        }
        out[o++] = src[i++];
    }
    out[o] = 0;
    *off = d->ntext, *len = o;
    d->ntext += o + 1;
    return 1;
}

static void tree_text(html_doc *d, uint32_t parent, const char *s, uint32_t n, int decode) {
    if (!n) return;
    uint32_t off, len;
    uint32_t last = d->nodes[parent].last;
    if (!pool_text(d, s, n, decode, &off, &len)) return;
    if (last != HTML_NONE && d->nodes[last].type == HTML_N_TEXT && d->nodes[last].text + d->nodes[last].len + 1 == off) {
        /* adjacent to the previous text node (e.g. after a skipped comment): merge by dropping its NUL */
        html_node *t = &d->nodes[last];
        d->text[t->text + t->len] = 0;
        for (uint32_t k = 0; k <= len; ++k) d->text[t->text + t->len + k] = d->text[off + k];
        t->len += len;
        d->ntext = t->text + t->len + 1;
        return;
    }
    uint32_t id = node_new(d, HTML_N_TEXT, 0);
    if (id == HTML_NONE) return;
    d->nodes[id].text = off, d->nodes[id].len = len;
    append_child(d, parent, id);
}

typedef struct {
    html_doc *d;
    uint32_t stack[MAX_DEPTH];
    uint32_t sp; /* stack[0] is the document */
} parser;

static uint32_t top(const parser *p) { return p->stack[p->sp - 1]; }
static uint8_t tag_at(const parser *p, uint32_t k) { return p->d->nodes[p->stack[k]].tag; }

/* the nearest open element with this tag at or above a scope barrier, or -1 */
static int32_t find_open(const parser *p, uint8_t tag, int barrier_mask) {
    for (int32_t k = (int32_t)p->sp - 1; k >= 1; --k) {
        uint8_t t = tag_at(p, (uint32_t)k);
        if (t == tag) return k;
        if ((barrier_mask & 1) && (t == HTML_T_TABLE || t == HTML_T_TD || t == HTML_T_TH || t == HTML_T_CAPTION)) return -1;
        if ((barrier_mask & 2) && (t == HTML_T_UL || t == HTML_T_OL)) return -1;
        if ((barrier_mask & 4) && t == HTML_T_DL) return -1;
        if ((barrier_mask & 8) && (t == HTML_T_TABLE)) return -1;
        if ((barrier_mask & 16) && (t == HTML_T_TR || t == HTML_T_TABLE)) return -1;
        if ((barrier_mask & 32) && t == HTML_T_SELECT) return -1;
    }
    return -1;
}

static void pop_to(parser *p, int32_t k) { /* closes stack[k] and everything above it */
    if (k >= 1) p->sp = (uint32_t)k;
}

static void implied_close(parser *p, uint8_t tag) {
    int32_t k;
    uint8_t flags = TAGS[tag].flags;
    if (tag != HTML_T_HEAD && tag != HTML_T_TITLE && !(TAGS[tag].flags & F_HIDDEN) && (k = find_open(p, HTML_T_HEAD, 0)) >= 0)
        pop_to(p, k); /* body content ends the head */
    if (tag == HTML_T_BODY && (k = find_open(p, HTML_T_HEAD, 0)) >= 0) pop_to(p, k);
    if (flags & F_CLOSEP) {
        if ((k = find_open(p, HTML_T_P, 1)) >= 0) pop_to(p, k);
    }
    switch (tag) {
    case HTML_T_LI:
        if ((k = find_open(p, HTML_T_LI, 2 | 1)) >= 0) pop_to(p, k);
        break;
    case HTML_T_DT:
    case HTML_T_DD:
        if ((k = find_open(p, HTML_T_DT, 4 | 1)) >= 0) pop_to(p, k);
        else if ((k = find_open(p, HTML_T_DD, 4 | 1)) >= 0) pop_to(p, k);
        break;
    case HTML_T_THEAD:
    case HTML_T_TBODY:
    case HTML_T_TFOOT:
    case HTML_T_TR:
    case HTML_T_TD:
    case HTML_T_TH:
        if (tag == HTML_T_TD || tag == HTML_T_TH) {
            if ((k = find_open(p, HTML_T_TD, 16)) >= 0) pop_to(p, k);
            else if ((k = find_open(p, HTML_T_TH, 16)) >= 0) pop_to(p, k);
        } else {
            if ((k = find_open(p, HTML_T_TD, 8)) >= 0) pop_to(p, k);
            if ((k = find_open(p, HTML_T_TH, 8)) >= 0) pop_to(p, k);
            if ((k = find_open(p, HTML_T_TR, 8)) >= 0) pop_to(p, k);
            if (tag != HTML_T_TR) {
                if ((k = find_open(p, HTML_T_THEAD, 8)) >= 0) pop_to(p, k);
                if ((k = find_open(p, HTML_T_TBODY, 8)) >= 0) pop_to(p, k);
                if ((k = find_open(p, HTML_T_TFOOT, 8)) >= 0) pop_to(p, k);
            }
        }
        break;
    case HTML_T_OPTION:
        if ((k = find_open(p, HTML_T_OPTION, 32)) >= 0) pop_to(p, k);
        break;
    case HTML_T_A:
        if ((k = find_open(p, HTML_T_A, 1)) >= 0) pop_to(p, k);
        break;
    default:
        break;
    }
}

static void end_tag(parser *p, uint8_t tag, const char *name, uint32_t nlen) {
    if (tag == HTML_T_UNKNOWN) { /* a custom element: match by name */
        for (int32_t k = (int32_t)p->sp - 1; k >= 1; --k) {
            const html_node *nd = &p->d->nodes[p->stack[k]];
            if (nd->tag == HTML_T_TABLE || nd->tag == HTML_T_TD || nd->tag == HTML_T_TH) return;
            if (nd->tag == HTML_T_UNKNOWN && nd->len == nlen && name_eq(name, nlen, p->d->text + nd->text)) {
                pop_to(p, k);
                return;
            }
        }
        return;
    }
    if (tag == HTML_T_HTML || tag == HTML_T_BODY) return;
    int mask = 1;
    if (tag == HTML_T_TABLE) mask = 0;
    else if (tag == HTML_T_TD || tag == HTML_T_TH || tag == HTML_T_TR || tag == HTML_T_THEAD || tag == HTML_T_TBODY ||
             tag == HTML_T_TFOOT || tag == HTML_T_CAPTION) mask = 8;
    int32_t k = find_open(p, tag, mask);
    if (k >= 0) pop_to(p, k);
}

static int attr_name_char(char c) { return !is_ws(c) && c != '=' && c != '>' && c != '/'; }

/* i is just after '<' and s[i] is a letter. Returns the index after the tag's '>'. */
static uint32_t start_tag(parser *p, const char *s, uint32_t n, uint32_t i) {
    html_doc *d = p->d;
    uint32_t b = i;
    while (i < n && !is_ws(s[i]) && s[i] != '>' && s[i] != '/') ++i;
    uint8_t tag = find_tag(s + b, i - b);
    uint32_t name_b = b, name_n = i - b;
    implied_close(p, tag);
    uint32_t id = node_new(d, HTML_N_ELEMENT, tag);
    if (id != HTML_NONE) {
        if (tag == HTML_T_UNKNOWN && pool_text(d, s + name_b, name_n, 0, &d->nodes[id].text, &d->nodes[id].len)) {
            char *t = d->text + d->nodes[id].text;
            for (uint32_t k = 0; k < name_n; ++k) t[k] = lower(t[k]);
        }
        append_child(d, top(p), id);
    }
    int self_close = 0;
    for (;;) { /* attributes */
        while (i < n && (is_ws(s[i]) || s[i] == '/')) {
            if (s[i] == '/' && i + 1 < n && s[i + 1] == '>') self_close = 1;
            ++i;
        }
        if (i >= n) break;
        if (s[i] == '>') {
            ++i;
            break;
        }
        uint32_t ab = i;
        while (i < n && attr_name_char(s[i])) ++i;
        if (i == ab) { /* stray '=' */
            ++i;
            continue;
        }
        uint32_t an = i - ab, vb = 0, vn = 0;
        while (i < n && is_ws(s[i])) ++i;
        if (i < n && s[i] == '=') {
            ++i;
            while (i < n && is_ws(s[i])) ++i;
            if (i < n && (s[i] == '"' || s[i] == '\'')) {
                char q = s[i++];
                vb = i;
                while (i < n && s[i] != q) ++i;
                vn = i - vb;
                if (i < n) ++i;
            } else {
                vb = i;
                while (i < n && !is_ws(s[i]) && s[i] != '>') ++i;
                vn = i - vb;
            }
        }
        if (id == HTML_NONE) continue;
        if (d->nattrs >= d->acap) {
            d->overflow = 1;
            continue;
        }
        html_attr *a = &d->attrs[d->nattrs];
        if (!pool_text(d, s + ab, an, 0, &a->name, &a->nlen)) continue;
        for (uint32_t k = 0; k < a->nlen; ++k) d->text[a->name + k] = lower(d->text[a->name + k]);
        if (!pool_text(d, s + vb, vn, 1, &a->val, &a->vlen)) continue;
        ++d->nattrs;
        ++d->nodes[id].nattr;
    }
    if (id == HTML_NONE) return i;
    uint8_t flags = TAGS[tag].flags;
    if (tag == HTML_T_UNKNOWN && self_close) flags |= F_VOID;
    if (flags & F_RAW) { /* the content runs to the matching end tag */
        uint32_t k = i;
        const char *nm = TAGS[tag].name;
        uint32_t nl = str_len(nm);
        while (k < n) {
            if (s[k] == '<' && k + 1 < n && s[k + 1] == '/' && k + 2 + nl <= n && name_eq(s + k + 2, nl, nm) &&
                (k + 2 + nl >= n || is_ws(s[k + 2 + nl]) || s[k + 2 + nl] == '>' || s[k + 2 + nl] == '/'))
                break;
            ++k;
        }
        int decode = tag == HTML_T_TITLE || tag == HTML_T_TEXTAREA;
        uint32_t cb = i;
        if (tag == HTML_T_TEXTAREA && cb < k && s[cb] == '\n') ++cb;
        tree_text(d, id, s + cb, k - cb, decode);
        while (k < n && s[k] != '>') ++k;
        return k < n ? k + 1 : n;
    }
    if (!(flags & F_VOID) && p->sp < MAX_DEPTH) p->stack[p->sp++] = id;
    return i;
}

static int32_t init_doc(html_doc *d, void *mem, uint32_t size) {
    if (!d || !mem || size < 1024) return -1;
    uint32_t nodes = (size / 10 * 3) / (uint32_t)sizeof(html_node), attrs = (size / 10 * 2) / (uint32_t)sizeof(html_attr);
    char *base = (char *)mem;
    d->nodes = (html_node *)base;
    d->attrs = (html_attr *)(base + nodes * sizeof(html_node));
    d->text = base + nodes * sizeof(html_node) + attrs * sizeof(html_attr);
    d->ncap = nodes, d->acap = attrs;
    d->tcap = size - (uint32_t)(d->text - base);
    d->nnodes = d->nattrs = d->ntext = 0;
    d->overflow = 0;
    node_new(d, HTML_N_DOC, 0);
    return 0;
}

int32_t html_parse_text(html_doc *d, void *mem, uint32_t size, const char *src, uint32_t len) {
    if (init_doc(d, mem, size) < 0 || (!src && len)) return -1;
    uint32_t pre = node_new(d, HTML_N_ELEMENT, HTML_T_PRE);
    if (pre == HTML_NONE) return (int32_t)d->nnodes;
    append_child(d, 0, pre);
    tree_text(d, pre, src, len, 0);
    return (int32_t)d->nnodes;
}

int32_t html_parse(html_doc *d, void *mem, uint32_t size, const char *src, uint32_t len) {
    if (init_doc(d, mem, size) < 0 || (!src && len)) return -1;
    parser p;
    p.d = d;
    p.sp = 1;
    p.stack[0] = 0;
    uint32_t i = 0;
    if (len >= 3 && (uint8_t)src[0] == 0xEF && (uint8_t)src[1] == 0xBB && (uint8_t)src[2] == 0xBF) i = 3;
    while (i < len) {
        if (src[i] == '<' && i + 1 < len) {
            char c = src[i + 1];
            if (c == '!' || c == '?') {
                if (i + 3 < len && src[i + 1] == '!' && src[i + 2] == '-' && src[i + 3] == '-') {
                    uint32_t k = i + 4;
                    while (k + 2 < len && !(src[k] == '-' && src[k + 1] == '-' && src[k + 2] == '>')) ++k;
                    i = k + 2 < len ? k + 3 : len;
                } else {
                    while (i < len && src[i] != '>') ++i;
                    if (i < len) ++i;
                }
                continue;
            }
            if (c == '/' && i + 2 < len && is_alpha(src[i + 2])) {
                uint32_t k = i + 2, b = k;
                while (k < len && !is_ws(src[k]) && src[k] != '>' && src[k] != '/') ++k;
                end_tag(&p, find_tag(src + b, k - b), src + b, k - b);
                while (k < len && src[k] != '>') ++k;
                i = k < len ? k + 1 : len;
                continue;
            }
            if (is_alpha(c)) {
                i = start_tag(&p, src, len, i + 1);
                continue;
            }
        }
        uint32_t k = i + 1;
        while (k < len && !(src[k] == '<' && k + 1 < len && (is_alpha(src[k + 1]) || src[k + 1] == '/' || src[k + 1] == '!' || src[k + 1] == '?'))) ++k;
        tree_text(d, top(&p), src + i, k - i, 1);
        i = k;
    }
    return (int32_t)d->nnodes;
}

const char *html_attr_get(const html_doc *d, uint32_t node, const char *name) {
    if (node >= d->nnodes) return 0;
    const html_node *n = &d->nodes[node];
    for (uint32_t k = 0; k < n->nattr; ++k) {
        const html_attr *a = &d->attrs[n->attr + k];
        uint32_t m = 0;
        while (name[m] && m < a->nlen && d->text[a->name + m] == name[m]) ++m;
        if (!name[m] && m == a->nlen) return d->text + a->val;
    }
    return 0;
}

static int32_t attr_int(const html_doc *d, uint32_t node, const char *name, int32_t def) {
    const char *v = html_attr_get(d, node, name);
    if (!v) return def;
    while (is_ws(*v)) ++v;
    if (*v < '0' || *v > '9') return def;
    int32_t x = 0;
    while (*v >= '0' && *v <= '9' && x < 100000) x = x * 10 + (*v++ - '0');
    return x;
}

static int attr_is(const html_doc *d, uint32_t node, const char *name, const char *value) {
    const char *v = html_attr_get(d, node, name);
    return v && name_eq(v, str_len(v), value);
}

static uint32_t find_first(const html_doc *d, uint32_t n, uint8_t tag) {
    if (d->nodes[n].type == HTML_N_ELEMENT && d->nodes[n].tag == tag) return n;
    for (uint32_t c = d->nodes[n].first; c != HTML_NONE; c = d->nodes[c].next) {
        uint32_t r = find_first(d, c, tag);
        if (r != HTML_NONE) return r;
    }
    return HTML_NONE;
}

uint32_t html_title(const html_doc *d, char *out, uint32_t cap) {
    uint32_t o = 0, t = d->nnodes ? find_first(d, 0, HTML_T_TITLE) : HTML_NONE;
    if (!cap) return 0;
    int space = 0;
    if (t != HTML_NONE)
        for (uint32_t c = d->nodes[t].first; c != HTML_NONE; c = d->nodes[c].next) {
            if (d->nodes[c].type != HTML_N_TEXT) continue;
            const char *s = d->text + d->nodes[c].text;
            for (uint32_t k = 0; k < d->nodes[c].len; ++k) {
                if (is_ws(s[k])) {
                    space = o > 0;
                    continue;
                }
                if (space && o + 1 < cap) out[o++] = ' ';
                space = 0;
                if (o + 1 < cap) out[o++] = s[k];
            }
        }
    out[o] = 0;
    return o;
}

static void dump_node(const html_doc *d, uint32_t n, char *out, uint32_t cap, uint32_t *o) {
#define PUT(ch) ((void)((*o + 1 < cap ? (out[*o] = (ch)) : 0), ++*o))
    const html_node *nd = &d->nodes[n];
    if (nd->type == HTML_N_TEXT) {
        PUT('"');
        for (uint32_t k = 0; k < nd->len; ++k) {
            char c = d->text[nd->text + k];
            if (c == '\n') PUT('\\'), PUT('n');
            else PUT(c);
        }
        PUT('"');
        return;
    }
    if (nd->type == HTML_N_ELEMENT) {
        const char *nm = nd->tag == HTML_T_UNKNOWN ? d->text + nd->text : TAGS[nd->tag].name;
        for (; *nm; ++nm) PUT(*nm);
        if (nd->first == HTML_NONE) return;
        PUT('(');
    }
    for (uint32_t c = nd->first; c != HTML_NONE; c = d->nodes[c].next) {
        dump_node(d, c, out, cap, o);
        if (d->nodes[c].next != HTML_NONE) PUT(',');
    }
    if (nd->type == HTML_N_ELEMENT) PUT(')');
#undef PUT
}

uint32_t html_dump(const html_doc *d, char *out, uint32_t cap) {
    uint32_t o = 0;
    if (!cap) return 0;
    if (d->nnodes) dump_node(d, 0, out, cap, &o);
    out[o < cap ? o : cap - 1] = 0;
    return o < cap ? o : cap - 1;
}

/* ---------------------------------------------------------------- layout */

#define MAX_COLS 24
#define LIST_DEPTH 8

typedef struct {
    uint8_t bold, italic, under, strike, mono, pre, align, font, color; /* align: 0 left, 1 center, 2 right */
    uint32_t link;
} style;

typedef struct {
    const html_doc *d;
    html_metrics m;
    html_layout *o;
    int32_t x0, w, y, pend;
    int32_t line_x, col;
    uint32_t line_first, cur;
    uint8_t line_has, pend_space, pre_first;
    char marker[16];
    uint8_t marker_len;
    int32_t ol[LIST_DEPTH];
    uint8_t list;
    uint8_t cw_space;
    style st;
} lay;

static const html_font *fnt(const lay *l) { return &l->m.font[l->st.font]; }

static int32_t cp_adv(const html_font *f, uint32_t cp) { return cp < 256 ? f->adv[cp] : f->wide; }

static int32_t text_w(const html_font *f, const char *s, uint32_t n) {
    int32_t w = 0;
    for (uint32_t i = 0; i < n;) w += cp_adv(f, next_cp(s, n, &i));
    return w;
}

static int is_wide(uint32_t cp) {
    return (cp >= 0x2E80 && cp < 0xA000) || (cp >= 0xAC00 && cp < 0xD7B0) || (cp >= 0xF900 && cp < 0xFB00) ||
           (cp >= 0xFF00 && cp < 0xFFF0) || (cp >= 0x20000 && cp < 0x40000);
}

/* characters that must not start a line */
static int no_line_start(uint32_t cp) {
    switch (cp) {
    case 0x3001: case 0x3002: case 0xFF0C: case 0xFF0E: case 0x30FB: case 0xFF1A: case 0xFF1B: case 0xFF01:
    case 0xFF1F: case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011: case 0xFF09: case 0xFF3D:
    case 0xFF5D: case 0x30FC: case 0x2026: case 0x3005: case 0x309B: case 0x309C: case 0x3041: case 0x3043:
    case 0x3045: case 0x3047: case 0x3049: case 0x3063: case 0x3083: case 0x3085: case 0x3087: case 0x30A1:
    case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9: case 0x30C3: case 0x30E3: case 0x30E5: case 0x30E7:
        return 1;
    default:
        return 0;
    }
}

static int is_space_cp(uint32_t cp) { return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f'; }

static html_item *item_new(lay *l, uint8_t kind) {
    html_layout *o = l->o;
    if (o->nitems >= o->cap) {
        o->overflow = 1;
        return 0;
    }
    html_item *it = &o->items[o->nitems++];
    it->kind = kind, it->color = 0, it->style = 0, it->font = 0;
    it->x = it->y = it->w = it->h = it->base = 0;
    it->text = it->len = 0;
    it->link = HTML_NONE;
    return it;
}

static uint8_t style_bits(const lay *l) {
    return (uint8_t)((l->st.bold ? HTML_S_BOLD : 0) | (l->st.italic ? HTML_S_ITALIC : 0) |
                     ((l->st.under || l->st.link != HTML_NONE) ? HTML_S_UNDER : 0) | (l->st.strike ? HTML_S_STRIKE : 0) |
                     (l->st.mono ? HTML_S_MONO : 0));
}

static int pool_put(lay *l, const char *s, uint32_t n, uint32_t *off) {
    html_layout *o = l->o;
    if (o->ntext + n > o->textcap) {
        o->overflow = 1;
        return 0;
    }
    if (off) *off = o->ntext;
    for (uint32_t i = 0; i < n; ++i) o->text[o->ntext + i] = s[i];
    o->ntext += n;
    return 1;
}

static void flush_line(lay *l) {
    if (!l->line_has) return;
    html_layout *o = l->o;
    int32_t asc = 0, desc = 0;
    for (uint32_t k = l->line_first; k < o->nitems; ++k) {
        const html_item *it = &o->items[k];
        if (it->base > asc) asc = it->base;
        if (it->h - it->base > desc) desc = it->h - it->base;
    }
    int32_t shift = 0;
    if (l->st.align == 1) shift = (l->w - l->line_x) / 2;
    else if (l->st.align == 2) shift = l->w - l->line_x;
    if (shift < 0) shift = 0;
    for (uint32_t k = l->line_first; k < o->nitems; ++k) {
        html_item *it = &o->items[k];
        it->x += l->x0 + shift;
        it->y = l->y + asc - it->base;
    }
    if (l->x0 + l->line_x > o->content_w) o->content_w = l->x0 + l->line_x;
    l->y += asc + desc;
    l->line_has = 0, l->pend_space = 0, l->line_x = 0, l->col = 0, l->cur = HTML_NONE;
}

static void begin_line(lay *l) {
    l->y += l->pend;
    l->pend = 0;
    l->line_has = 1;
    l->line_first = l->o->nitems;
    l->line_x = 0, l->col = 0;
    l->cur = HTML_NONE;
    if (l->marker_len) { /* the list marker hangs to the left of the first line */
        const html_font *f = &l->m.font[0];
        int32_t w = text_w(f, l->marker, l->marker_len);
        html_item *it = item_new(l, HTML_K_TEXT);
        uint32_t off;
        if (it && pool_put(l, l->marker, l->marker_len, &off)) {
            it->text = off, it->len = l->marker_len, it->w = w, it->h = f->line_h, it->base = f->ascent;
            it->x = -(w + 6);
            it->color = HTML_C_TEXT;
        } else if (it) {
            l->o->nitems--;
        }
        l->marker_len = 0;
    }
}

static void block_begin(lay *l, int32_t margin) {
    flush_line(l);
    l->pend_space = 0;
    if (margin > l->pend) l->pend = margin;
}

static void newline(lay *l) {
    if (l->line_has) {
        flush_line(l);
        return;
    }
    l->y += l->pend;
    l->pend = 0;
    l->y += fnt(l)->line_h;
}

/* one unbreakable piece of text (a word or a single wide character) of width w */
static void put_piece(lay *l, const char *s, uint32_t n, int32_t w, int nostart, int force) {
    const html_font *f = fnt(l);
    int space = l->pend_space && l->line_has;
    int32_t sp = space ? f->adv[' '] : 0;
    if (l->line_has && !force && !nostart && l->line_x + sp + w > l->w) {
        flush_line(l);
        space = 0, sp = 0;
    }
    if (!l->line_has) {
        begin_line(l);
        space = 0, sp = 0;
    }
    l->pend_space = 0;
    uint8_t bits = style_bits(l);
    uint8_t color = l->st.link != HTML_NONE ? HTML_C_LINK : (l->st.mono ? HTML_C_CODE : HTML_C_TEXT);
    html_layout *o = l->o;
    if (l->cur != HTML_NONE && l->cur == o->nitems - 1) {
        html_item *c = &o->items[l->cur];
        if (c->style == bits && c->font == l->st.font && c->color == color && c->link == l->st.link &&
            c->text + c->len == o->ntext && o->ntext + 1 + n <= o->textcap) {
            if (space) o->text[o->ntext++] = ' ', c->len++;
            pool_put(l, s, n, 0);
            c->len += n;
            c->w += sp + w;
            l->line_x += sp + w;
            return;
        }
    }
    html_item *it = item_new(l, HTML_K_TEXT);
    if (!it) return;
    uint32_t off;
    if (!pool_put(l, s, n, &off)) {
        o->nitems--;
        return;
    }
    it->text = off, it->len = n;
    it->style = bits, it->font = l->st.font, it->color = color, it->link = l->st.link;
    it->x = l->line_x + sp, it->w = w, it->h = f->line_h, it->base = f->ascent;
    l->line_x += sp + w;
    l->cur = o->nitems - 1;
}

static void put_word(lay *l, const char *s, uint32_t n, int32_t w) {
    if (w > l->w) { /* longer than a line: break between characters */
        if (l->line_has) flush_line(l);
        for (uint32_t i = 0; i < n;) {
            uint32_t b = i, cp = next_cp(s, n, &i);
            put_piece(l, s + b, i - b, cp_adv(fnt(l), cp), 0, 0);
        }
        return;
    }
    put_piece(l, s, n, w, 0, 0);
}

static void add_text_normal(lay *l, const char *s, uint32_t n) {
    const html_font *f = fnt(l);
    uint32_t i = 0;
    while (i < n) {
        uint32_t st = i, j = i, cp = next_cp(s, n, &j);
        if (is_space_cp(cp)) {
            l->pend_space = 1;
            i = j;
            continue;
        }
        if (is_wide(cp)) {
            put_piece(l, s + st, j - st, cp_adv(f, cp), no_line_start(cp), 0);
            i = j;
            continue;
        }
        int32_t w = 0;
        uint32_t k = st;
        while (k < n) {
            uint32_t m = k, c = next_cp(s, n, &m);
            if (is_space_cp(c) || is_wide(c)) break;
            w += cp_adv(f, c);
            k = m;
        }
        put_word(l, s + st, k - st, w);
        i = k;
    }
}

static void add_text_pre(lay *l, const char *s, uint32_t n) {
    const html_font *f = fnt(l);
    uint32_t i = 0;
    if (l->pre_first) {
        l->pre_first = 0;
        if (n && s[0] == '\n') i = 1;
    }
    while (i < n) {
        if (s[i] == '\n') {
            if (l->line_has) flush_line(l);
            else newline(l);
            ++i;
            continue;
        }
        if (s[i] == '\t') {
            int32_t cols = 8 - l->col % 8;
            static const char spaces[8] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
            put_piece(l, spaces, (uint32_t)cols, cols * f->adv[' '], 0, 1);
            l->col += cols;
            ++i;
            continue;
        }
        uint32_t b = i;
        int32_t w = 0;
        while (i < n && s[i] != '\n' && s[i] != '\t') {
            uint32_t cp = next_cp(s, n, &i);
            w += cp_adv(f, cp);
            ++l->col;
        }
        put_piece(l, s + b, i - b, w, 0, 1);
    }
}

static void add_text(lay *l, const char *s, uint32_t n) {
    if (l->st.pre) add_text_pre(l, s, n);
    else add_text_normal(l, s, n);
}

/* an inline box (control or image placeholder) with a label */
static void put_box(lay *l, int32_t w, int32_t h, const char *label, uint32_t n, uint8_t color) {
    const html_font *f = fnt(l);
    int32_t sp = (l->pend_space && l->line_has) ? f->adv[' '] : 0;
    if (l->line_has && l->line_x + sp + w > l->w) {
        flush_line(l);
        sp = 0;
    }
    if (!l->line_has) {
        begin_line(l);
        sp = 0;
    }
    l->pend_space = 0;
    html_item *it = item_new(l, HTML_K_BOX);
    if (!it) return;
    uint32_t off = 0;
    if (n && !pool_put(l, label, n, &off)) n = 0;
    it->text = off, it->len = n, it->font = l->st.font, it->color = color, it->link = l->st.link;
    it->style = style_bits(l);
    it->x = l->line_x + sp, it->w = w, it->h = h, it->base = h - 3;
    l->line_x += sp + w;
    l->cur = HTML_NONE;
}

static void node_text(const html_doc *d, uint32_t n, char *buf, uint32_t cap, uint32_t *o) {
    for (uint32_t c = d->nodes[n].first; c != HTML_NONE; c = d->nodes[c].next) {
        const html_node *nd = &d->nodes[c];
        if (nd->type == HTML_N_TEXT) {
            const char *s = d->text + nd->text;
            for (uint32_t k = 0; k < nd->len; ++k) {
                char ch = s[k];
                if (is_ws(ch)) {
                    if (*o && buf[*o - 1] != ' ' && *o + 1 < cap) buf[(*o)++] = ' ';
                } else if (*o + 1 < cap) {
                    buf[(*o)++] = ch;
                }
            }
        } else if (nd->type == HTML_N_ELEMENT && !(TAGS[nd->tag].flags & F_HIDDEN)) {
            node_text(d, c, buf, cap, o);
        }
    }
}

static void walk(lay *l, uint32_t n, int depth);

static void walk_children(lay *l, uint32_t n, int depth) {
    for (uint32_t c = l->d->nodes[n].first; c != HTML_NONE; c = l->d->nodes[c].next) walk(l, c, depth + 1);
}

/* ---- tables ---- */

static int is_cell(const html_doc *d, uint32_t n) {
    return d->nodes[n].type == HTML_N_ELEMENT && (d->nodes[n].tag == HTML_T_TD || d->nodes[n].tag == HTML_T_TH);
}

static int is_section(uint8_t tag) { return tag == HTML_T_THEAD || tag == HTML_T_TBODY || tag == HTML_T_TFOOT; }

/* The width the text of a subtree wants on one line (max over lines). */
static void cw_walk(lay *l, uint32_t n, int32_t *line, int32_t *best, int depth) {
    const html_doc *d = l->d;
    const html_font *f = &l->m.font[0];
    if (depth > 24) return;
    for (uint32_t c = d->nodes[n].first; c != HTML_NONE; c = d->nodes[c].next) {
        const html_node *nd = &d->nodes[c];
        if (nd->type == HTML_N_TEXT) {
            const char *s = d->text + nd->text;
            for (uint32_t i = 0; i < nd->len;) {
                uint32_t cp = next_cp(s, nd->len, &i);
                if (is_space_cp(cp)) {
                    if (*line > 0 && !l->cw_space) *line += f->adv[' '];
                    l->cw_space = 1;
                } else {
                    *line += cp_adv(f, cp);
                    l->cw_space = 0;
                }
            }
        } else if (nd->type == HTML_N_ELEMENT) {
            uint8_t fl = TAGS[nd->tag].flags;
            if (fl & F_HIDDEN) continue;
            if (nd->tag == HTML_T_BR || ((fl & F_BLOCK) && nd->tag != HTML_T_LI)) {
                if (*line > *best) *best = *line;
                *line = 0;
                l->cw_space = 1;
            }
            if (nd->tag == HTML_T_INPUT || nd->tag == HTML_T_IMG) *line += 12 * f->adv['0'];
            if (nd->tag == HTML_T_LI) *line += 2 * f->adv['0'];
            cw_walk(l, c, line, best, depth + 1);
            if ((fl & F_BLOCK) && nd->tag != HTML_T_LI) {
                if (*line > *best) *best = *line;
                *line = 0;
                l->cw_space = 1;
            }
        }
    }
}

typedef struct {
    int32_t ncols, pad, spacing, border;
    int32_t nat[MAX_COLS], colw[MAX_COLS], colx[MAX_COLS];
    int32_t tx; /* table left edge */
} tbl;

static int32_t colspan_of(const html_doc *d, uint32_t cell) {
    int32_t s = attr_int(d, cell, "colspan", 1);
    return s < 1 ? 1 : (s > MAX_COLS ? MAX_COLS : s);
}

static void each_row(lay *l, uint32_t n, tbl *t, int mode, int depth) {
    const html_doc *d = l->d;
    for (uint32_t c = d->nodes[n].first; c != HTML_NONE; c = d->nodes[c].next) {
        const html_node *nd = &d->nodes[c];
        if (nd->type != HTML_N_ELEMENT) continue;
        if (is_section(nd->tag)) {
            each_row(l, c, t, mode, depth);
            continue;
        }
        if (nd->tag != HTML_T_TR) continue;
        if (mode == 0) { /* measure */
            int32_t col = 0;
            for (uint32_t k = d->nodes[c].first; k != HTML_NONE; k = d->nodes[k].next) {
                if (!is_cell(d, k)) continue;
                int32_t span = colspan_of(d, k), line = 0, best = 0;
                l->cw_space = 1;
                cw_walk(l, k, &line, &best, 0);
                if (line > best) best = line;
                best += 2 * (t->pad + t->border);
                for (int32_t q = 0; q < span && col + q < MAX_COLS; ++q) {
                    int32_t share = best / span;
                    if (share > t->nat[col + q]) t->nat[col + q] = share;
                }
                col += span;
                if (col > MAX_COLS) col = MAX_COLS;
            }
            if (col > t->ncols) t->ncols = col;
        } else { /* lay out one row */
            int32_t row_y = l->y, row_h = 0, col = 0;
            int32_t cx[MAX_COLS], cwid[MAX_COLS], n_cells = 0;
            style saved = l->st;
            int32_t sx0 = l->x0, sw = l->w;
            for (uint32_t k = d->nodes[c].first; k != HTML_NONE; k = d->nodes[k].next) {
                if (!is_cell(d, k) || col >= t->ncols) continue;
                int32_t span = colspan_of(d, k), width = 0;
                if (col + span > t->ncols) span = t->ncols - col;
                for (int32_t q = 0; q < span; ++q) width += t->colw[col + q];
                width += (span - 1) * t->spacing;
                l->st = saved;
                l->st.link = HTML_NONE;
                if (d->nodes[k].tag == HTML_T_TH) l->st.bold = 1, l->st.align = 1;
                if (attr_is(d, k, "align", "center")) l->st.align = 1;
                else if (attr_is(d, k, "align", "right")) l->st.align = 2;
                else if (attr_is(d, k, "align", "left")) l->st.align = 0;
                l->x0 = t->tx + t->colx[col] + t->pad + t->border;
                l->w = width - 2 * (t->pad + t->border);
                if (l->w < 1) l->w = 1;
                l->y = row_y + t->pad + t->border;
                l->pend = 0;
                walk_children(l, k, depth + 2);
                flush_line(l);
                int32_t h = l->y - row_y + t->pad + t->border;
                if (h > row_h) row_h = h;
                if (n_cells < MAX_COLS) cx[n_cells] = t->tx + t->colx[col], cwid[n_cells++] = width;
                col += span;
            }
            l->st = saved;
            l->x0 = sx0, l->w = sw;
            if (t->border)
                for (int32_t q = 0; q < n_cells; ++q) {
                    html_item *it = item_new(l, HTML_K_FRAME);
                    if (it) it->x = cx[q], it->y = row_y, it->w = cwid[q], it->h = row_h, it->color = HTML_C_MUTED;
                }
            if (row_h == 0) row_h = t->pad * 2;
            l->y = row_y + row_h + t->spacing;
        }
    }
}

static void layout_table(lay *l, uint32_t n, int depth) {
    const html_doc *d = l->d;
    tbl t;
    t.ncols = 0;
    t.border = attr_int(d, n, "border", 0) > 0 ? 1 : 0;
    t.pad = attr_int(d, n, "cellpadding", 2);
    t.spacing = attr_int(d, n, "cellspacing", t.border ? 0 : 2);
    if (t.pad > 20) t.pad = 20;
    if (t.spacing > 20) t.spacing = 20;
    for (int k = 0; k < MAX_COLS; ++k) t.nat[k] = 0;
    block_begin(l, 8);
    /* caption above the table */
    for (uint32_t c = d->nodes[n].first; c != HTML_NONE; c = d->nodes[c].next)
        if (d->nodes[c].type == HTML_N_ELEMENT && d->nodes[c].tag == HTML_T_CAPTION) {
            style saved = l->st;
            l->st.align = 1;
            block_begin(l, 4);
            walk_children(l, c, depth + 1);
            block_begin(l, 4);
            l->st = saved;
        }
    each_row(l, n, &t, 0, depth);
    if (t.ncols == 0) return;
    int32_t avail = l->w, sum = 0;
    for (int32_t k = 0; k < t.ncols; ++k) sum += t.nat[k];
    int32_t chrome = t.spacing * (t.ncols + 1);
    int32_t target = sum + chrome;
    const char *wa = html_attr_get(d, n, "width");
    if (wa) {
        int32_t v = attr_int(d, n, "width", 0), len = (int32_t)str_len(wa);
        if (len && wa[len - 1] == '%') v = avail * (v > 100 ? 100 : v) / 100;
        if (v > 0) target = v;
    }
    if (target > avail) target = avail;
    int32_t room = target - chrome, minw = 3 * l->m.font[0].adv['0'] + 2 * (t.pad + t.border);
    if (room < t.ncols * minw) room = t.ncols * minw;
    int32_t x = t.spacing;
    for (int32_t k = 0; k < t.ncols; ++k) {
        int32_t cw = sum > 0 ? (int32_t)((int64_t)room * t.nat[k] / sum) : room / t.ncols;
        if (cw < minw) cw = minw;
        t.colw[k] = cw;
        t.colx[k] = x;
        x += cw + t.spacing;
    }
    t.tx = l->x0;
    if (l->st.align == 1 || attr_is(d, n, "align", "center")) {
        int32_t tw = x;
        if (tw < avail) t.tx = l->x0 + (avail - tw) / 2;
    }
    l->y += l->pend;
    l->pend = 0;
    l->y += t.spacing;
    style saved = l->st;
    each_row(l, n, &t, 1, depth);
    l->st = saved;
    if (x > l->o->content_w) l->o->content_w = t.tx + x;
    l->pend = 8;
}

/* ---- the walk ---- */

static void set_marker(lay *l, const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n && i < sizeof l->marker; ++i) l->marker[i] = s[i];
    l->marker_len = (uint8_t)(n < sizeof l->marker ? n : sizeof l->marker);
}

static void walk(lay *l, uint32_t n, int depth) {
    const html_doc *d = l->d;
    const html_node *nd = &d->nodes[n];
    if (depth > 60) return;
    if (nd->type == HTML_N_TEXT) {
        add_text(l, d->text + nd->text, nd->len);
        return;
    }
    if (nd->type != HTML_N_ELEMENT) {
        walk_children(l, n, depth);
        return;
    }
    uint8_t tag = nd->tag;
    uint8_t fl = TAGS[tag].flags;
    if (fl & F_HIDDEN) return;
    style saved = l->st;
    int32_t sx0 = l->x0, sw = l->w;
    switch (tag) {
    case HTML_T_BR:
        newline(l);
        return;
    case HTML_T_WBR:
        return;
    case HTML_T_HR: {
        block_begin(l, 8);
        l->y += l->pend;
        l->pend = 0;
        html_item *it = item_new(l, HTML_K_RECT);
        if (it) it->x = l->x0, it->y = l->y, it->w = l->w, it->h = 2, it->color = HTML_C_MUTED;
        l->y += 2;
        l->pend = 8;
        return;
    }
    case HTML_T_IMG: {
        const char *alt = html_attr_get(d, n, "alt");
        char label[96];
        uint32_t k = 0;
        label[k++] = '[';
        if (alt && *alt) {
            for (const char *a = alt; *a && k < sizeof label - 2; ++a) label[k++] = *a;
        } else {
            const char *w = "image";
            for (; *w; ++w) label[k++] = *w;
        }
        label[k++] = ']';
        const html_font *f = fnt(l);
        put_box(l, text_w(f, label, k) + 8, f->line_h + 2, label, k, HTML_C_MUTED);
        return;
    }
    case HTML_T_INPUT: {
        const html_font *f = fnt(l);
        const char *type = html_attr_get(d, n, "type");
        const char *value = html_attr_get(d, n, "value");
        if (type && name_eq(type, str_len(type), "hidden")) return;
        if (type && (name_eq(type, str_len(type), "checkbox") || name_eq(type, str_len(type), "radio"))) {
            put_box(l, f->line_h - 2, f->line_h - 2, "x", html_attr_get(d, n, "checked") ? 1 : 0, HTML_C_TEXT);
            return;
        }
        if (type && (name_eq(type, str_len(type), "submit") || name_eq(type, str_len(type), "button") ||
                     name_eq(type, str_len(type), "reset"))) {
            const char *lab = value ? value : (name_eq(type, str_len(type), "reset") ? "Reset" : "Submit");
            put_box(l, text_w(f, lab, str_len(lab)) + 16, f->line_h + 6, lab, str_len(lab), HTML_C_TEXT);
            return;
        }
        int32_t size = attr_int(d, n, "size", 20);
        if (size < 2) size = 2;
        if (size > 60) size = 60;
        char shown[64];
        uint32_t k = 0;
        if (value) {
            int pw = type && name_eq(type, str_len(type), "password");
            for (const char *v = value; *v && k < sizeof shown - 1; ++v) shown[k++] = pw ? '*' : *v;
        }
        put_box(l, size * f->adv['0'] + 8, f->line_h + 6, shown, k, HTML_C_TEXT);
        return;
    }
    case HTML_T_TEXTAREA: {
        const html_font *f = fnt(l);
        int32_t cols = attr_int(d, n, "cols", 30), rows = attr_int(d, n, "rows", 3);
        if (cols > 80) cols = 80;
        if (rows > 12) rows = 12;
        char shown[96];
        uint32_t k = 0;
        node_text(d, n, shown, sizeof shown, &k);
        put_box(l, cols * f->adv['0'] + 8, rows * f->line_h + 6, shown, k, HTML_C_TEXT);
        return;
    }
    case HTML_T_SELECT: {
        const html_font *f = fnt(l);
        uint32_t opt = find_first(d, n, HTML_T_OPTION);
        char shown[64];
        uint32_t k = 0;
        if (opt != HTML_NONE) node_text(d, opt, shown, sizeof shown - 4, &k);
        shown[k++] = ' ';
        shown[k++] = 'v';
        put_box(l, text_w(f, shown, k) + 16, f->line_h + 6, shown, k, HTML_C_TEXT);
        return;
    }
    case HTML_T_BUTTON: {
        const html_font *f = fnt(l);
        char shown[64];
        uint32_t k = 0;
        node_text(d, n, shown, sizeof shown, &k);
        put_box(l, text_w(f, shown, k) + 16, f->line_h + 6, shown, k, HTML_C_TEXT);
        return;
    }
    case HTML_T_TABLE:
        layout_table(l, n, depth);
        l->st = saved;
        return;
    case HTML_T_P: case HTML_T_DIV: case HTML_T_SECTION: case HTML_T_ARTICLE: case HTML_T_NAV: case HTML_T_HEADER:
    case HTML_T_FOOTER: case HTML_T_MAIN: case HTML_T_ASIDE: case HTML_T_FIGURE: case HTML_T_FIGCAPTION:
    case HTML_T_ADDRESS: case HTML_T_FORM: case HTML_T_FIELDSET: case HTML_T_LEGEND: case HTML_T_DETAILS:
    case HTML_T_SUMMARY: case HTML_T_CENTER: {
        int32_t m = (tag == HTML_T_P || tag == HTML_T_ADDRESS) ? 10 : (tag == HTML_T_FIGURE ? 10 : 0);
        if (tag == HTML_T_CENTER) l->st.align = 1;
        if (attr_is(d, n, "align", "center")) l->st.align = 1;
        else if (attr_is(d, n, "align", "right")) l->st.align = 2;
        else if (attr_is(d, n, "align", "left")) l->st.align = 0;
        if (tag == HTML_T_ADDRESS) l->st.italic = 1;
        if (tag == HTML_T_SUMMARY || tag == HTML_T_LEGEND) l->st.bold = 1;
        block_begin(l, m);
        walk_children(l, n, depth);
        block_begin(l, m);
        break;
    }
    case HTML_T_H1: case HTML_T_H2: case HTML_T_H3: case HTML_T_H4: case HTML_T_H5: case HTML_T_H6: {
        l->st.bold = 1;
        l->st.font = tag == HTML_T_H1 ? 2 : (tag <= HTML_T_H3 ? 1 : 0);
        if (attr_is(d, n, "align", "center")) l->st.align = 1;
        else if (attr_is(d, n, "align", "right")) l->st.align = 2;
        block_begin(l, 14);
        walk_children(l, n, depth);
        block_begin(l, 12);
        break;
    }
    case HTML_T_UL: case HTML_T_OL: {
        int top_level = l->list == 0;
        if (l->marker_len) begin_line(l);
        block_begin(l, top_level ? 10 : 2);
        if (l->list < LIST_DEPTH) l->ol[l->list] = tag == HTML_T_OL ? attr_int(d, n, "start", 1) : -(int32_t)l->list - 1;
        ++l->list;
        l->x0 += 28, l->w -= 28;
        if (l->w < 16) l->w = 16;
        walk_children(l, n, depth);
        block_begin(l, top_level ? 10 : 2);
        --l->list;
        break;
    }
    case HTML_T_LI: {
        block_begin(l, 3);
        int32_t v = l->list && l->list <= LIST_DEPTH ? l->ol[l->list - 1] : -1;
        if (v >= 0) { /* ordered: the counter is the value, then step it */
            char num[16];
            uint32_t k = 0, digits = 0;
            int32_t t = v;
            char rev[12];
            do { rev[digits++] = (char)('0' + t % 10); t /= 10; } while (t && digits < 11);
            while (digits) num[k++] = rev[--digits];
            num[k++] = '.';
            set_marker(l, num, k);
            if (l->list <= LIST_DEPTH) l->ol[l->list - 1] = v + 1;
        } else {
            static const char *const BUL[3] = {"\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA"};
            uint32_t depth_bul = l->list > 0 ? (l->list - 1) % 3 : 0;
            set_marker(l, BUL[depth_bul], 3);
        }
        walk_children(l, n, depth);
        if (l->marker_len) { /* an empty item still shows its marker */
            begin_line(l);
        }
        block_begin(l, 3);
        l->marker_len = 0;
        break;
    }
    case HTML_T_DL:
        block_begin(l, 8);
        walk_children(l, n, depth);
        block_begin(l, 8);
        break;
    case HTML_T_DT:
        l->st.bold = 1;
        block_begin(l, 4);
        walk_children(l, n, depth);
        block_begin(l, 0);
        break;
    case HTML_T_DD:
        l->x0 += 32, l->w -= 32;
        if (l->w < 16) l->w = 16;
        block_begin(l, 2);
        walk_children(l, n, depth);
        block_begin(l, 4);
        break;
    case HTML_T_BLOCKQUOTE: {
        block_begin(l, 10);
        int32_t yb = l->y + l->pend, bar_x = l->x0 + 8;
        l->x0 += 28, l->w -= 28;
        if (l->w < 16) l->w = 16;
        walk_children(l, n, depth);
        flush_line(l);
        if (l->y > yb) {
            html_item *it = item_new(l, HTML_K_RECT);
            if (it) it->x = bar_x, it->y = yb, it->w = 3, it->h = l->y - yb, it->color = HTML_C_MUTED;
        }
        block_begin(l, 10);
        break;
    }
    case HTML_T_PRE:
        block_begin(l, 10);
        l->st.pre = 1, l->st.mono = 1;
        l->pre_first = 1;
        walk_children(l, n, depth);
        block_begin(l, 10);
        break;
    case HTML_T_CAPTION: case HTML_T_THEAD: case HTML_T_TBODY: case HTML_T_TFOOT: case HTML_T_TR: case HTML_T_TD:
    case HTML_T_TH:
        block_begin(l, 0); /* table parts outside a table */
        walk_children(l, n, depth);
        block_begin(l, 0);
        break;
    case HTML_T_A:
        if (html_attr_get(d, n, "href")) l->st.link = n;
        walk_children(l, n, depth);
        break;
    case HTML_T_B: case HTML_T_STRONG:
        l->st.bold = 1;
        walk_children(l, n, depth);
        break;
    case HTML_T_I: case HTML_T_EM: case HTML_T_VAR: case HTML_T_CITE: case HTML_T_DFN:
        l->st.italic = 1;
        walk_children(l, n, depth);
        break;
    case HTML_T_U: case HTML_T_INS:
        l->st.under = 1;
        walk_children(l, n, depth);
        break;
    case HTML_T_S: case HTML_T_STRIKE: case HTML_T_DEL:
        l->st.strike = 1;
        walk_children(l, n, depth);
        break;
    case HTML_T_CODE: case HTML_T_TT: case HTML_T_KBD: case HTML_T_SAMP:
        l->st.mono = 1;
        walk_children(l, n, depth);
        break;
    case HTML_T_Q:
        add_text(l, "\xE2\x80\x9C", 3);
        walk_children(l, n, depth);
        add_text(l, "\xE2\x80\x9D", 3);
        break;
    default:
        walk_children(l, n, depth);
        break;
    }
    l->st = saved;
    l->x0 = sx0, l->w = sw;
}

int32_t html_layout_page(const html_doc *d, const html_metrics *m, int32_t width, html_layout *out) {
    lay l;
    uint32_t i;
    for (i = 0; i < 3; ++i) l.m.font[i] = m->font[i].line_h ? m->font[i] : m->font[0];
    l.d = d, l.o = out;
    out->nitems = out->ntext = 0;
    out->overflow = 0;
    out->width = width, out->height = 0, out->content_w = 0;
    if (width < 64) width = 64;
    l.x0 = 8, l.w = width - 16, l.y = 8, l.pend = 0;
    l.line_x = l.col = 0, l.line_first = 0, l.cur = HTML_NONE;
    l.line_has = l.pend_space = l.pre_first = 0, l.marker_len = 0, l.list = 0, l.cw_space = 1;
    for (i = 0; i < LIST_DEPTH; ++i) l.ol[i] = 0;
    l.st.bold = l.st.italic = l.st.under = l.st.strike = l.st.mono = l.st.pre = l.st.align = l.st.font = l.st.color = 0;
    l.st.link = HTML_NONE;
    if (d->nnodes) walk(&l, 0, 0);
    flush_line(&l);
    out->height = l.y + 8;
    if (out->content_w < width) out->content_w = width;
    return out->height;
}

uint32_t html_hit(const html_layout *lay_, int32_t x, int32_t y) {
    for (uint32_t i = lay_->nitems; i-- > 0;) {
        const html_item *it = &lay_->items[i];
        if (it->link == HTML_NONE || it->kind == HTML_K_RECT || it->kind == HTML_K_FRAME) continue;
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) return it->link;
    }
    return HTML_NONE;
}

uint32_t html_emit(const html_layout *o, const html_metrics *m, const uint8_t *pal, int32_t scroll_y, int32_t view_h,
                   gui_cmd *cmds, uint32_t max_cmds, char *text, uint32_t text_cap, uint32_t *next) {
    uint32_t nc = 0, nt = 0, i = *next;
    for (; i < o->nitems; ++i) {
        const html_item *it = &o->items[i];
        int32_t y = it->y - scroll_y;
        if (y + it->h <= 0 || y >= view_h) continue;
        uint32_t need = 1, tl = it->len > 250 ? 250 : it->len;
        int32_t base_font = it->font < 3 && m->font[it->font].line_h ? it->font : 0;
        uint8_t gf = m->font[base_font].gui_font;
        if (it->kind == HTML_K_TEXT) {
            if (it->style & HTML_S_BOLD) ++need;
            if (it->style & HTML_S_UNDER) ++need;
            if (it->style & HTML_S_STRIKE) ++need;
        } else if (it->kind == HTML_K_BOX && tl) {
            ++need;
        }
        uint32_t ttl = (it->kind == HTML_K_TEXT || it->kind == HTML_K_BOX) ? tl : 0;
        if (nc + need > max_cmds || nt + ttl > text_cap) {
            if (nc == 0) continue; /* cannot ever fit: skip it */
            break;
        }
        uint8_t color = pal[it->color < HTML_C_COUNT ? it->color : 0];
        gui_cmd c;
        if (it->kind == HTML_K_RECT || it->kind == HTML_K_FRAME || it->kind == HTML_K_BOX) {
            c.op = it->kind == HTML_K_RECT ? GUI_OP_RECT : GUI_OP_FRAME;
            c.color = it->kind == HTML_K_BOX ? pal[HTML_C_MUTED] : color;
            c.reserved0 = c.reserved1 = 0;
            c.x = (int16_t)it->x, c.y = (int16_t)y, c.w = (int16_t)it->w, c.h = (int16_t)it->h;
            c.text_off = c.text_len = 0;
            cmds[nc++] = c;
        }
        if ((it->kind == HTML_K_TEXT || it->kind == HTML_K_BOX) && tl) {
            uint32_t off = nt;
            for (uint32_t k = 0; k < tl; ++k) text[nt++] = o->text[it->text + k];
            int32_t tx = it->x + (it->kind == HTML_K_BOX ? 4 : 0), ty = y + (it->kind == HTML_K_BOX ? 3 : 0);
            c.op = GUI_OP_TEXT, c.color = color, c.reserved0 = gf, c.reserved1 = 0;
            c.x = (int16_t)tx, c.y = (int16_t)ty, c.w = (int16_t)it->w, c.h = (int16_t)it->h;
            c.text_off = (uint16_t)off, c.text_len = (uint16_t)tl;
            cmds[nc++] = c;
            if (it->kind == HTML_K_TEXT && (it->style & HTML_S_BOLD)) {
                c.x = (int16_t)(tx + 1);
                cmds[nc++] = c;
            }
            int32_t asc = m->font[base_font].ascent;
            if (it->kind == HTML_K_TEXT && (it->style & HTML_S_UNDER)) {
                gui_cmd u = {GUI_OP_RECT, color, 0, 0, (int16_t)it->x, (int16_t)(y + asc + 1), (int16_t)it->w, 1, 0, 0};
                cmds[nc++] = u;
            }
            if (it->kind == HTML_K_TEXT && (it->style & HTML_S_STRIKE)) {
                gui_cmd u = {GUI_OP_RECT, color, 0, 0, (int16_t)it->x, (int16_t)(y + asc / 2 + 1), (int16_t)it->w, 1, 0, 0};
                cmds[nc++] = u;
            }
        }
    }
    *next = i;
    return nc;
}
