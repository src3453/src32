#ifndef FOUNDATION_LIBHTML_H
#define FOUNDATION_LIBHTML_H
#include <stdint.h>
#include <foundation/libgui.h>

/* libhtml: an HTML parser and a layout engine (doc/spec_Foundation_html.md).
 *
 * Pure computation like libgui: no devices, no allocation (the caller gives the memory), no static
 * state. Input is UTF-8 (the HTTP bridge converts every text body to UTF-8, doc/spec_NET_http.md).
 *
 *   html_parse   bytes -> html_doc, a tree of elements and text nodes in the caller's arena
 *   html_layout  html_doc + font metrics + width -> html_layout, a display list in page coordinates
 *   html_emit    display list -> gui_cmd (libgui) for the part of the page in view
 *   html_hit     page position -> the <a> element under it
 *
 * Version 1 reads HTML only: no CSS, scripts, images or forms that submit. The page is laid out with
 * built-in defaults for the usual elements (headings, paragraphs, lists, tables, pre, blockquote, hr,
 * links); attributes such as align, border, colspan and width on a table are honoured. */

#define HTML_NONE 0xFFFFFFFFu

/* html_node.type */
#define HTML_N_DOC 0u
#define HTML_N_ELEMENT 1u
#define HTML_N_TEXT 2u

/* html_node.tag */
enum {
    HTML_T_UNKNOWN, HTML_T_HTML, HTML_T_HEAD, HTML_T_TITLE, HTML_T_META, HTML_T_LINK, HTML_T_BASE, HTML_T_STYLE,
    HTML_T_SCRIPT, HTML_T_NOSCRIPT, HTML_T_TEMPLATE, HTML_T_BODY, HTML_T_P, HTML_T_DIV, HTML_T_SECTION,
    HTML_T_ARTICLE, HTML_T_NAV, HTML_T_HEADER, HTML_T_FOOTER, HTML_T_MAIN, HTML_T_ASIDE, HTML_T_FIGURE,
    HTML_T_FIGCAPTION, HTML_T_ADDRESS, HTML_T_FORM, HTML_T_FIELDSET, HTML_T_LEGEND, HTML_T_DETAILS,
    HTML_T_SUMMARY, HTML_T_CENTER, HTML_T_H1, HTML_T_H2, HTML_T_H3, HTML_T_H4, HTML_T_H5, HTML_T_H6,
    HTML_T_UL, HTML_T_OL, HTML_T_DL, HTML_T_PRE, HTML_T_BLOCKQUOTE, HTML_T_HR, HTML_T_TABLE, HTML_T_CAPTION,
    HTML_T_THEAD, HTML_T_TBODY, HTML_T_TFOOT, HTML_T_TR, HTML_T_TD, HTML_T_TH, HTML_T_LI, HTML_T_DT,
    HTML_T_DD, HTML_T_BR, HTML_T_IMG, HTML_T_INPUT, HTML_T_WBR, HTML_T_A, HTML_T_B, HTML_T_STRONG, HTML_T_I,
    HTML_T_EM, HTML_T_U, HTML_T_S, HTML_T_STRIKE, HTML_T_DEL, HTML_T_INS, HTML_T_CODE, HTML_T_TT, HTML_T_KBD,
    HTML_T_SAMP, HTML_T_VAR, HTML_T_CITE, HTML_T_DFN, HTML_T_Q, HTML_T_MARK, HTML_T_SMALL, HTML_T_BIG,
    HTML_T_SUB, HTML_T_SUP, HTML_T_SPAN, HTML_T_FONT, HTML_T_LABEL, HTML_T_ABBR, HTML_T_BUTTON,
    HTML_T_TEXTAREA, HTML_T_SELECT, HTML_T_OPTION, HTML_T_IFRAME, HTML_T_OBJECT, HTML_T_EMBED, HTML_T_SOURCE,
    HTML_T_PARAM, HTML_T_TRACK, HTML_T_CANVAS, HTML_T_SVG, HTML_T_AUDIO, HTML_T_VIDEO, HTML_T_COUNT
};

typedef struct html_node {
    uint8_t type, tag;
    uint16_t nattr;
    uint32_t parent, first, last, next; /* node indices, HTML_NONE when absent; node 0 is the document */
    uint32_t attr;                      /* index of the first attribute */
    uint32_t text, len;                 /* text node: its text; unknown element: its tag name (NUL terminated) */
} html_node;

typedef struct html_attr {
    uint32_t name, nlen, val, vlen; /* offsets into html_doc.text; both strings are NUL terminated */
} html_attr;

typedef struct html_doc {
    html_node *nodes;
    html_attr *attrs;
    char *text;
    uint32_t nnodes, ncap, nattrs, acap, ntext, tcap;
    uint8_t overflow; /* the arena was too small: the tree is cut off */
} html_doc;

/* Parses len bytes of UTF-8 HTML into doc. mem (4-byte aligned, size bytes) holds the whole tree; 1 byte
 * of source needs about 2 bytes of arena for text and a node per tag or text run. Returns the node count
 * (>= 1) or a negative value for bad arguments. A full arena sets doc->overflow and keeps what fits. */
int32_t html_parse(html_doc *doc, void *mem, uint32_t size, const char *src, uint32_t len);

/* Makes a document of one <pre> holding the bytes as they are (text/plain). Same arena rules as html_parse. */
int32_t html_parse_text(html_doc *doc, void *mem, uint32_t size, const char *src, uint32_t len);

/* The value of attribute name (lower case) of element node, a NUL-terminated string in the arena, or 0. */
const char *html_attr_get(const html_doc *doc, uint32_t node, const char *name);
/* The text of the first <title>, whitespace collapsed, NUL terminated, into out (cap >= 1). Returns its length. */
uint32_t html_title(const html_doc *doc, char *out, uint32_t cap);
/* The tree as text for tests and debugging: tag(child,child,"text"). Returns the length written. */
uint32_t html_dump(const html_doc *doc, char *out, uint32_t cap);

/* ---- layout ---- */

/* One font size: advances in pixels of U+0000..U+00FF, `wide` for every other code point (an em; CJK text
 * breaks between any two characters). gui_font is the display server's font id (gui_cmd.reserved0). */
typedef struct html_font {
    int16_t line_h, ascent, wide;
    uint8_t gui_font, reserved;
    uint8_t adv[256];
} html_font;

/* font[0] is the body text, font[1] the large (h2, h3) and font[2] the huge (h1) heading text. A font whose
 * line_h is 0 falls back to font[0]. */
typedef struct html_metrics {
    html_font font[3];
} html_metrics;

/* html_item.kind */
#define HTML_K_TEXT 1  /* text at (x, y), w x h is its extent */
#define HTML_K_RECT 2  /* a filled rectangle (rules, quote bars) */
#define HTML_K_FRAME 3 /* a 1 pixel outline (table borders) */
#define HTML_K_BOX 4   /* a framed control or image placeholder with its label inside */

/* html_item.color */
#define HTML_C_TEXT 0
#define HTML_C_LINK 1
#define HTML_C_MUTED 2 /* rules, borders, quote bars */
#define HTML_C_CODE 3
#define HTML_C_COUNT 4

/* html_item.style bits */
#define HTML_S_BOLD 1
#define HTML_S_ITALIC 2
#define HTML_S_UNDER 4
#define HTML_S_STRIKE 8
#define HTML_S_MONO 16

typedef struct html_item {
    uint8_t kind, color, style, font; /* font indexes html_metrics.font */
    int32_t x, y, w, h;               /* page coordinates in pixels */
    int32_t base;                     /* distance from y to the text baseline */
    uint32_t text, len;               /* into html_layout.text, UTF-8, no NUL */
    uint32_t link;                    /* the <a> element the item belongs to, or HTML_NONE */
} html_item;

/* The caller sets items/cap and text/textcap (the buffers); html_layout fills the rest. */
typedef struct html_layout {
    html_item *items;
    char *text;
    uint32_t cap, textcap;
    uint32_t nitems, ntext;
    int32_t width, height;  /* the page: width as given, height of the content */
    int32_t content_w;      /* widest content (a <pre> or a table can exceed width) */
    uint8_t overflow;       /* the buffers were too small: the page is cut off */
} html_layout;

/* Lays the document out for a viewport width in pixels. Always returns the page height (also in out->height). */
int32_t html_layout_page(const html_doc *doc, const html_metrics *metrics, int32_t width, html_layout *out);

/* The <a> element at page position (x, y), or HTML_NONE. */
uint32_t html_hit(const html_layout *lay, int32_t x, int32_t y);

/* Turns the items from *next on that touch the rows scroll_y .. scroll_y + view_h into libgui commands
 * (positions relative to the view). palette maps HTML_C_* to CLUT indices. Stops when cmds or text is
 * full; *next then says where to go on. Returns the number of commands written. */
uint32_t html_emit(const html_layout *lay, const html_metrics *metrics, const uint8_t *palette, int32_t scroll_y,
                   int32_t view_h, gui_cmd *cmds, uint32_t max_cmds, char *text, uint32_t text_cap, uint32_t *next);

#endif
