/* browse [URL]
 *
 * A WWW browser window for the desktop (doc/spec_Foundation_browser.md). Pages come through the CNET HTTP
 * bridge (doc/spec_NET_http.md, libhttp), are parsed and laid out by libhtml (linked in: it is pure
 * computation) and drawn as display server commands. The window is drawn by hand with gui_cmd records, so
 * the program imports only fnd and l3p.
 *
 * Keys: type a URL and press Enter; Ctrl+L focuses the address bar; Up/Down/PageUp/PageDown/Home/End/Space
 * scroll; Backspace (page focus) or Alt+Left goes back, Alt+Right forward, F5 reloads. Click a link to follow it. */
#include <foundation/guisrv.h>
#include <foundation/libhtml.h>
#include <foundation/libhttp.h>

#include "cmd.h"

#define WIN_W 600
#define WIN_H 420
#define TOOL_H 30
#define SB_W 12
#define MAX_URL 512
#define HISTORY 16
#define BODY_MAX (96u * 1024u)
#define ARENA_SIZE (160u * 1024u)
#define MAX_ITEMS 2400u
#define LAYOUT_TEXT (48u * 1024u)
#define LOAD_TICKS 60000u

#define COL_BLACK GUIS_PAL_BLACK
#define COL_WHITE GUIS_PAL_WHITE
#define COL_FACE GUIS_PAL_FACE
#define COL_SHADOW GUIS_PAL_SHADOW
#define COL_LINK GUIS_PAL_TITLE
#define COL_HOT GUIS_PAL_HOT

static fnd_handle g;
static uint32_t win;
static http_conn conn;
static html_metrics metrics;
static html_doc doc;
static html_layout lay;
static uint8_t *body, *arena;
static uint32_t body_len;
static int32_t ui_font, ui_line = 16, ui_ascent = 13;
static uint8_t ui_adv[256];
static int32_t ui_wide = 16;

static char url[MAX_URL];       /* the page shown (after redirects) */
static char addr[MAX_URL];      /* the address bar */
static uint32_t addr_len, addr_pos;
static int addr_focus = 1;
static char status[160];
static char hover[MAX_URL];
static char hist[HISTORY][MAX_URL];
static int32_t hist_scroll[HISTORY];
static int32_t hist_n, hist_at = -1;
static int32_t scroll, page_h, view_h = WIN_H - TOOL_H - 20;
static int shift, ctrl, alt, dragging_sb;
static uint32_t palette_ready;

/* ---- strings ---- */

static uint32_t slen(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static void scopy(char *dst, uint32_t cap, const char *src) {
    uint32_t i = 0;
    while (src[i] && i + 1u < cap) dst[i] = src[i], ++i;
    dst[i] = 0;
}

static uint32_t sappend(char *dst, uint32_t cap, const char *src) {
    uint32_t n = slen(dst), i = 0;
    while (src[i] && n + 1u < cap) dst[n++] = src[i++];
    dst[n] = 0;
    return n;
}

static int starts(const char *s, const char *p) {
    while (*p) {
        char a = *s++, b = *p++;
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (a != b) return 0;
    }
    return 1;
}

static void num_text(char *out, uint32_t v) {
    char t[11];
    uint32_t n = 0, k = 0;
    do t[n++] = (char)('0' + v % 10u); while ((v /= 10u) != 0);
    while (n) out[k++] = t[--n];
    out[k] = 0;
}

/* ---- URLs ---- */

static int has_scheme(const char *s) {
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
    for (++s; *s; ++s) {
        if (*s == ':') return 1;
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.'))
            return 0;
    }
    return 0;
}

/* Removes "." and ".." segments from the path p (starts with '/', no query). */
static void normalize(char *p) {
    char *w = p;
    const char *r = p;
    while (*r) {
        if (r[0] == '/' && r[1] == '.' && (r[2] == '/' || !r[2])) {
            r += 2;
            if (!*r) *w++ = '/';
            continue;
        }
        if (r[0] == '/' && r[1] == '.' && r[2] == '.' && (r[3] == '/' || !r[3])) {
            r += 3;
            if (w > p) {
                --w;
                while (w > p && *w != '/') --w;
            }
            if (!*r) *w++ = '/';
            continue;
        }
        *w++ = *r++;
    }
    *w = 0;
}

/* ref relative to base, without a fragment, into out. */
static void resolve(const char *base, const char *ref, char *out, uint32_t cap) {
    static char tmp[MAX_URL];
    uint32_t i = 0;
    while (ref[i] && ref[i] != '#' && i + 1u < sizeof tmp) tmp[i] = ref[i], ++i;
    tmp[i] = 0;
    while (i && (tmp[i - 1] == ' ' || tmp[i - 1] == '\t')) tmp[--i] = 0;
    const char *r = tmp;
    while (*r == ' ' || *r == '\t' || *r == '\n') ++r;
    if (!*r) { /* only a fragment: the same page */
        scopy(out, cap, base);
        for (uint32_t k = 0; out[k]; ++k)
            if (out[k] == '#') out[k] = 0;
        return;
    }
    if (has_scheme(r)) {
        scopy(out, cap, r);
        return;
    }
    uint32_t sch = 0; /* end of "scheme://" */
    while (base[sch] && !(base[sch] == ':' && base[sch + 1] == '/' && base[sch + 2] == '/')) ++sch;
    if (!base[sch]) {
        scopy(out, cap, r);
        return;
    }
    sch += 3u;
    uint32_t auth = sch;
    while (base[auth] && base[auth] != '/' && base[auth] != '?' && base[auth] != '#') ++auth;
    if (r[0] == '/' && r[1] == '/') {
        out[0] = 0;
        for (uint32_t k = 0; k < sch - 2u && k + 1u < cap; ++k) out[k] = base[k], out[k + 1] = 0;
        sappend(out, cap, r);
        return;
    }
    out[0] = 0;
    for (uint32_t k = 0; k < auth && k + 1u < cap; ++k) out[k] = base[k], out[k + 1] = 0;
    uint32_t origin = slen(out);
    if (r[0] == '/') {
        sappend(out, cap, r);
    } else if (r[0] == '?') {
        uint32_t pe = auth;
        while (base[pe] && base[pe] != '?' && base[pe] != '#') ++pe;
        for (uint32_t k = auth; k < pe && slen(out) + 1u < cap; ++k) {
            char c[2] = {base[k], 0};
            sappend(out, cap, c);
        }
        if (pe == auth) sappend(out, cap, "/");
        sappend(out, cap, r);
    } else {
        uint32_t pe = auth, last = auth;
        while (base[pe] && base[pe] != '?' && base[pe] != '#') {
            if (base[pe] == '/') last = pe;
            ++pe;
        }
        if (pe == auth) { /* no path */
            sappend(out, cap, "/");
        } else {
            for (uint32_t k = auth; k <= last && slen(out) + 1u < cap; ++k) {
                char c[2] = {base[k], 0};
                sappend(out, cap, c);
            }
        }
        sappend(out, cap, r);
    }
    /* normalize the path part only */
    char *path = out + origin;
    char *q = path;
    while (*q && *q != '?') ++q;
    char keep[MAX_URL];
    scopy(keep, sizeof keep, q);
    *q = 0;
    normalize(path);
    sappend(out, cap, keep);
}

/* ---- text metrics ---- */

static int32_t text_w(const char *s, uint32_t n) {
    int32_t w = 0;
    for (uint32_t i = 0; i < n;) {
        uint8_t c = (uint8_t)s[i];
        uint32_t step = c < 0x80 ? 1u : c < 0xE0 ? 2u : c < 0xF0 ? 3u : 4u;
        w += c < 256 && step == 1 ? ui_adv[c] : ui_wide;
        i += step;
    }
    return w;
}

/* ---- drawing ---- */

typedef struct {
    gui_cmd cmds[48];
    char text[1024];
    uint32_t nc, nt;
} frame_buf;

static frame_buf fb;

static void fb_clear(void) { fb.nc = fb.nt = 0; }

static void fb_rect(uint8_t op, uint8_t color, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (fb.nc >= 48u || w <= 0 || h <= 0) return;
    gui_cmd c = {op, color, 0, 0, (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, 0, 0};
    fb.cmds[fb.nc++] = c;
}

/* text clipped to max_w pixels (cut at a character boundary) */
static void fb_text(uint8_t color, int32_t x, int32_t y, const char *s, int32_t max_w) {
    uint32_t n = slen(s);
    while (n && text_w(s, n) > max_w) {
        --n;
        while (n && ((uint8_t)s[n] & 0xC0) == 0x80) --n;
    }
    if (!n || fb.nc >= 48u || fb.nt + n > sizeof fb.text) return;
    for (uint32_t i = 0; i < n; ++i) fb.text[fb.nt + i] = s[i];
    gui_cmd c = {GUI_OP_TEXT, color, (uint8_t)ui_font, 0, (int16_t)x, (int16_t)y, (int16_t)text_w(s, n),
                 (int16_t)ui_line, (uint16_t)fb.nt, (uint16_t)n};
    fb.nt += n;
    fb.cmds[fb.nc++] = c;
}

static fnd_status send_cmds(const gui_rect *clip, uint32_t flags, uint8_t bg, const gui_cmd *cmds, uint32_t nc,
                            const char *text, uint32_t nt) {
    static uint8_t msg[FND_IPC_MAX_DATA];
    uint32_t used = (uint32_t)sizeof(guis_exec_header);
    guis_exec_header hd = {(uint16_t)nc, (uint16_t)nt};
    for (uint32_t b = 0; b < sizeof hd; ++b) msg[b] = ((const uint8_t *)&hd)[b];
    for (uint32_t i = 0; i < nc * (uint32_t)sizeof(gui_cmd); ++i) msg[used + i] = ((const uint8_t *)cmds)[i];
    used += nc * (uint32_t)sizeof(gui_cmd);
    for (uint32_t i = 0; i < nt; ++i) msg[used + i] = (uint8_t)text[i];
    used += nt;
    uint32_t args[4] = {win, ((uint32_t)(uint16_t)clip->x << 16) | (uint16_t)clip->y,
                        ((uint32_t)(uint16_t)clip->w << 16) | (uint16_t)clip->h, flags | ((uint32_t)bg << 8)};
    return fnd_call(g, GUIS_EXEC, args, msg, used, 0, 0, 0);
}

static void flush_fb(const gui_rect *clip, uint32_t flags, uint8_t bg) {
    send_cmds(clip, flags, bg, fb.cmds, fb.nc, fb.text, fb.nt);
    fb_clear();
}

static int32_t page_x(void) { return 0; }
static int32_t page_y(void) { return TOOL_H; }
static int32_t page_w(void) { return WIN_W - SB_W; }

static int32_t max_scroll(void) {
    int32_t m = page_h - view_h;
    return m > 0 ? m : 0;
}

static int32_t addr_x(void) { return 3 * (ui_line + 6) + 8; }
static int32_t addr_w(void) { return WIN_W - addr_x() - 8; }

static void button(int32_t x, const char *label, int enabled) {
    int32_t w = ui_line + 4;
    fb_rect(GUI_OP_RECT, COL_FACE, x, 4, w, TOOL_H - 8);
    fb_rect(GUI_OP_FRAME, enabled ? COL_BLACK : COL_SHADOW, x, 4, w, TOOL_H - 8);
    fb_text(enabled ? COL_BLACK : COL_SHADOW, x + (w - text_w(label, slen(label))) / 2, 4 + (TOOL_H - 8 - ui_line) / 2, label, w);
}

static void draw_toolbar(void) {
    gui_rect clip = {0, 0, WIN_W, TOOL_H};
    fb_clear();
    button(4, "<", hist_at > 0);
    button(4 + ui_line + 6, ">", hist_at + 1 < hist_n);
    button(4 + 2 * (ui_line + 6), "R", url[0] != 0);
    int32_t ax = addr_x(), aw = addr_w();
    fb_rect(GUI_OP_RECT, COL_WHITE, ax, 4, aw, TOOL_H - 8);
    fb_rect(GUI_OP_FRAME, addr_focus ? COL_BLACK : COL_SHADOW, ax, 4, aw, TOOL_H - 8);
    int32_t ty = 4 + (TOOL_H - 8 - ui_line) / 2;
    fb_text(COL_BLACK, ax + 4, ty, addr, aw - 8);
    if (addr_focus) fb_rect(GUI_OP_RECT, COL_BLACK, ax + 4 + text_w(addr, addr_pos), ty, 1, ui_line);
    flush_fb(&clip, GUIS_EXEC_CLEAR, COL_FACE);
}

static void draw_status(void) {
    gui_rect clip = {0, WIN_H - 20, WIN_W, 20};
    fb_clear();
    fb_text(COL_BLACK, 4, WIN_H - 20 + (20 - ui_line) / 2, hover[0] ? hover : status, WIN_W - 8);
    flush_fb(&clip, GUIS_EXEC_CLEAR, COL_FACE);
}

static void draw_scrollbar(void) {
    gui_rect clip = {WIN_W - SB_W, TOOL_H, SB_W, view_h};
    fb_clear();
    fb_rect(GUI_OP_RECT, COL_FACE, WIN_W - SB_W, TOOL_H, SB_W, view_h);
    int32_t total = page_h > view_h ? page_h : view_h;
    int32_t th = (int32_t)((int64_t)view_h * view_h / total);
    if (th < 16) th = 16;
    int32_t ty = max_scroll() ? (int32_t)((int64_t)scroll * (view_h - th) / max_scroll()) : 0;
    fb_rect(GUI_OP_RECT, COL_SHADOW, WIN_W - SB_W + 2, TOOL_H + ty, SB_W - 4, th);
    flush_fb(&clip, GUIS_EXEC_CLEAR, COL_FACE);
}

static void draw_page(void) {
    static gui_cmd cmds[64];
    static char text[2048];
    static const uint8_t pal[HTML_C_COUNT] = {COL_BLACK, COL_LINK, COL_SHADOW, COL_BLACK};
    gui_rect clip = {page_x(), page_y(), page_w(), view_h};
    uint32_t next = 0, first = GUIS_EXEC_CLEAR;
    for (;;) {
        uint32_t n = html_emit(&lay, &metrics, pal, scroll - page_y(), page_y() + view_h, cmds, 64, text, sizeof text, &next);
        uint32_t nt = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (cmds[i].text_len && cmds[i].text_off + cmds[i].text_len > nt) nt = cmds[i].text_off + cmds[i].text_len;
        if (n || first) send_cmds(&clip, first, COL_WHITE, cmds, n, text, nt);
        first = 0;
        if (!n || next >= lay.nitems) break;
    }
}

static void redraw_all(void) {
    draw_toolbar();
    draw_page();
    draw_scrollbar();
    draw_status();
}

/* ---- pages ---- */

static void set_status(const char *s) { scopy(status, sizeof status, s); }

static void show_html(const char *src) {
    html_parse(&doc, arena, ARENA_SIZE, src, slen(src));
    html_layout_page(&doc, &metrics, page_w(), &lay);
    page_h = lay.height;
    scroll = 0;
}

static void show_message(const char *title, const char *detail) {
    static char page[1024];
    scopy(page, sizeof page, "<h2>");
    sappend(page, sizeof page, title);
    sappend(page, sizeof page, "</h2><p>");
    for (uint32_t i = 0; detail[i] && slen(page) + 8u < sizeof page; ++i) { /* escape */
        char c[2] = {detail[i], 0};
        if (detail[i] == '<') sappend(page, sizeof page, "&lt;");
        else if (detail[i] == '&') sappend(page, sizeof page, "&amp;");
        else sappend(page, sizeof page, c);
    }
    sappend(page, sizeof page, "</p>");
    show_html(page);
}

static int is_html_type(const char *t) { return starts(t, "text/html") || starts(t, "application/xhtml"); }

/* Fetches target and shows it. */
static int load(const char *target) {
    char shown[MAX_URL];
    scopy(shown, sizeof shown, "Loading ");
    sappend(shown, sizeof shown, target);
    set_status(shown);
    hover[0] = 0;
    draw_status();
    uint32_t bridge = HTTP_DEFAULT_NODE, sock = HTTP_DEFAULT_SOCKET;
    http_response r;
    int32_t st = http_begin(&conn, bridge, sock, "GET", target,
                            "Accept: text/html, text/plain\r\nAccept-Language: ja, en\r\nUser-Agent: Foundation-Browse/1\r\n", 0, 0);
    if (st == FND_OK) st = http_head(&conn, &r, LOAD_TICKS);
    if (st != FND_OK) {
        http_end(&conn);
        show_message("Cannot load the page", fnd_strerror(st));
        set_status("Failed");
        scopy(url, sizeof url, target);
        return 0;
    }
    body_len = 0;
    int truncated = r.truncated;
    for (;;) {
        uint32_t got = 0;
        if (body_len >= BODY_MAX) {
            truncated = 1;
            break;
        }
        st = http_read(&conn, body + body_len, BODY_MAX - body_len, &got, 0);
        if (st != FND_OK) break;
        body_len += got;
    }
    http_end(&conn);
    scopy(url, sizeof url, r.location[0] ? r.location : target);
    if (is_html_type(r.content_type)) {
        html_parse(&doc, arena, ARENA_SIZE, (const char *)body, body_len);
    } else if (starts(r.content_type, "text/")) {
        html_parse_text(&doc, arena, ARENA_SIZE, (const char *)body, body_len);
    } else {
        char detail[160];
        scopy(detail, sizeof detail, r.content_type);
        sappend(detail, sizeof detail, " cannot be shown (");
        char n[12];
        num_text(n, body_len);
        sappend(detail, sizeof detail, n);
        sappend(detail, sizeof detail, " bytes).");
        show_message("Unsupported content", detail);
        set_status("Done");
        return 1;
    }
    html_layout_page(&doc, &metrics, page_w(), &lay);
    page_h = lay.height;
    scroll = 0;
    char t[96], line[160];
    html_title(&doc, t, sizeof t);
    char code[12];
    num_text(code, (uint32_t)r.status);
    scopy(line, sizeof line, code);
    sappend(line, sizeof line, " ");
    sappend(line, sizeof line, t[0] ? t : url);
    if (truncated) sappend(line, sizeof line, " (cut off)");
    if (doc.overflow || lay.overflow) sappend(line, sizeof line, " (too large to show whole)");
    set_status(line);
    return 1;
}

static void set_address(const char *s) {
    scopy(addr, sizeof addr, s);
    addr_len = addr_pos = slen(addr);
}

static void navigate(const char *target, int push) {
    char full[MAX_URL];
    if (hist_at >= 0) hist_scroll[hist_at] = scroll;
    if (has_scheme(target)) scopy(full, sizeof full, target);
    else {
        scopy(full, sizeof full, "https://");
        sappend(full, sizeof full, target);
    }
    load(full);
    set_address(url);
    if (push) {
        if (hist_at + 1 < HISTORY) {
            ++hist_at;
        } else { /* drop the oldest */
            for (int32_t i = 1; i < HISTORY; ++i) {
                scopy(hist[i - 1], MAX_URL, hist[i]);
                hist_scroll[i - 1] = hist_scroll[i];
            }
        }
        hist_n = hist_at + 1;
        scopy(hist[hist_at], MAX_URL, url);
    }
    addr_focus = 0;
    redraw_all();
}

static void go_history(int32_t to) {
    if (to < 0 || to >= hist_n) return;
    if (hist_at >= 0) hist_scroll[hist_at] = scroll;
    hist_at = to;
    int32_t keep = hist_scroll[to];
    char target[MAX_URL];
    scopy(target, sizeof target, hist[to]);
    load(target);
    scopy(hist[to], MAX_URL, url);
    set_address(url);
    scroll = keep > max_scroll() ? max_scroll() : keep;
    addr_focus = 0;
    redraw_all();
}

static void set_scroll(int32_t s) {
    if (s > max_scroll()) s = max_scroll();
    if (s < 0) s = 0;
    if (s == scroll) return;
    scroll = s;
    draw_page();
    draw_scrollbar();
}

/* ---- input ---- */

static char key_char(uint32_t u) {
    static const char plain[] = "-=[]\\#;'`,./", shifted[] = "_+{}|~:\"~<>?", digits[] = "!@#$%^&*()";
    if (u >= 0x04 && u <= 0x1D) return (char)((shift ? 'A' : 'a') + (u - 4));
    if (u >= 0x1E && u <= 0x27) return shift ? digits[u - 0x1E] : (u == 0x27 ? '0' : (char)('1' + (u - 0x1E)));
    if (u >= 0x2D && u <= 0x38) return shift ? shifted[u - 0x2D] : plain[u - 0x2D];
    if (u == 0x2C) return ' ';
    return 0;
}

static int on_key(uint32_t u) { /* returns 1 to quit */
    if (u == 0xE1 || u == 0xE5) return shift = 1, 0;
    if (u == 0xE0 || u == 0xE4) return ctrl = 1, 0;
    if (u == 0xE2 || u == 0xE6) return alt = 1, 0;
    if (ctrl && u == 0x0F) { /* Ctrl+L */
        addr_focus = 1;
        addr_pos = addr_len;
        draw_toolbar();
        return 0;
    }
    if (u == 0x3E) { /* F5 */
        if (hist_at >= 0) go_history(hist_at);
        return 0;
    }
    if (alt && u == 0x50) return go_history(hist_at - 1), 0;
    if (alt && u == 0x4F) return go_history(hist_at + 1), 0;
    if (addr_focus) {
        if (u == 0x28) {
            if (addr_len) navigate(addr, 1);
        } else if (u == 0x29) {
            addr_focus = 0;
            set_address(url);
            draw_toolbar();
        } else if (u == 0x2A) {
            if (addr_pos) {
                for (uint32_t i = addr_pos; i <= addr_len; ++i) addr[i - 1] = addr[i];
                --addr_pos, --addr_len;
                draw_toolbar();
            }
        } else if (u == 0x4C) {
            if (addr_pos < addr_len) {
                for (uint32_t i = addr_pos + 1u; i <= addr_len; ++i) addr[i - 1] = addr[i];
                --addr_len;
                draw_toolbar();
            }
        } else if (u == 0x50) {
            if (addr_pos) --addr_pos, draw_toolbar();
        } else if (u == 0x4F) {
            if (addr_pos < addr_len) ++addr_pos, draw_toolbar();
        } else if (u == 0x4A) {
            addr_pos = 0, draw_toolbar();
        } else if (u == 0x4D) {
            addr_pos = addr_len, draw_toolbar();
        } else {
            char c = key_char(u);
            if (c && addr_len + 2u < sizeof addr) {
                for (uint32_t i = addr_len + 1u; i > addr_pos; --i) addr[i] = addr[i - 1];
                addr[addr_pos++] = c;
                ++addr_len;
                draw_toolbar();
            }
        }
        return 0;
    }
    switch (u) {
    case 0x52: set_scroll(scroll - ui_line * 2); break;           /* Up */
    case 0x51: set_scroll(scroll + ui_line * 2); break;           /* Down */
    case 0x4B: set_scroll(scroll - view_h + ui_line); break;      /* PageUp */
    case 0x4E: case 0x2C: set_scroll(scroll + view_h - ui_line); break; /* PageDown, Space */
    case 0x4A: set_scroll(0); break;
    case 0x4D: set_scroll(max_scroll()); break;
    case 0x2A: go_history(hist_at - 1); break;                    /* Backspace */
    default: break;
    }
    return 0;
}

static const char *link_at(int32_t x, int32_t y) {
    if (x < page_x() || x >= page_x() + page_w() || y < page_y() || y >= page_y() + view_h) return 0;
    uint32_t a = html_hit(&lay, x - page_x(), y - page_y() + scroll);
    return a == HTML_NONE ? 0 : html_attr_get(&doc, a, "href");
}

static void on_mouse(const guis_event *ev) {
    if (ev->type == GUIS_EV_MOUSE_MOVE) {
        if (dragging_sb && max_scroll()) {
            int32_t th = (int32_t)((int64_t)view_h * view_h / (page_h > view_h ? page_h : view_h));
            if (th < 16) th = 16;
            int32_t pos = ev->y - page_y() - th / 2;
            set_scroll(view_h > th ? (int32_t)((int64_t)pos * max_scroll() / (view_h - th)) : 0);
            return;
        }
        const char *href = link_at(ev->x, ev->y);
        char next[MAX_URL];
        next[0] = 0;
        if (href) resolve(url, href, next, sizeof next);
        int same = 1;
        for (uint32_t i = 0; i < MAX_URL; ++i) {
            if (next[i] != hover[i]) same = 0;
            if (!next[i] || !hover[i]) break;
        }
        if (!same) {
            scopy(hover, sizeof hover, next);
            draw_status();
        }
        return;
    }
    if (ev->type == GUIS_EV_MOUSE_UP) {
        dragging_sb = 0;
        return;
    }
    if (ev->type != GUIS_EV_MOUSE_DOWN) return;
    int32_t x = ev->x, y = ev->y;
    if (y < TOOL_H) {
        int32_t bw = ui_line + 6;
        if (x >= 4 && x < 4 + bw) go_history(hist_at - 1);
        else if (x >= 4 + bw && x < 4 + 2 * bw) go_history(hist_at + 1);
        else if (x >= 4 + 2 * bw && x < 4 + 3 * bw) {
            if (hist_at >= 0) go_history(hist_at);
        } else if (x >= addr_x()) {
            addr_focus = 1;
            int32_t rel = x - addr_x() - 4;
            uint32_t p = 0;
            while (p < addr_len && text_w(addr, p + 1u) <= rel + 2) ++p;
            addr_pos = p;
            draw_toolbar();
        }
        return;
    }
    if (x >= WIN_W - SB_W && y < TOOL_H + view_h) {
        dragging_sb = 1;
        int32_t th = (int32_t)((int64_t)view_h * view_h / (page_h > view_h ? page_h : view_h));
        if (th < 16) th = 16;
        int32_t pos = y - page_y() - th / 2;
        set_scroll(view_h > th && max_scroll() ? (int32_t)((int64_t)pos * max_scroll() / (view_h - th)) : 0);
        return;
    }
    const char *href = link_at(x, y);
    if (href) {
        char target[MAX_URL];
        resolve(url, href, target, sizeof target);
        if (starts(target, "http://") || starts(target, "https://")) navigate(target, 1);
        else {
            set_status("Unsupported link");
            draw_status();
        }
    } else if (addr_focus) {
        addr_focus = 0;
        draw_toolbar();
    }
}

/* ---- main ---- */

static void init_fonts(void) {
    uint32_t args[4] = {GUIS_FONT_UI, 0, 0, 0};
    fnd_msg rep;
    uint8_t adv[256];
    for (uint32_t i = 0; i < 256; ++i) adv[i] = 8;
    if (fnd_call(g, GUIS_FONT_INFO, args, 0, 0, adv, sizeof adv, &rep) == FND_OK && rep.len == sizeof adv) {
        ui_font = (int32_t)rep.a0, ui_line = (int32_t)rep.a1, ui_ascent = (int32_t)rep.a2, ui_wide = (int32_t)rep.a3;
        for (uint32_t i = 0; i < 256; ++i) ui_adv[i] = adv[i];
    } else {
        ui_font = 0, ui_line = 16, ui_ascent = 13, ui_wide = 16;
        for (uint32_t i = 0; i < 256; ++i) ui_adv[i] = 8;
    }
    if (ui_wide <= 0) ui_wide = ui_line;
    html_font *f = &metrics.font[0];
    f->line_h = (int16_t)ui_line, f->ascent = (int16_t)ui_ascent, f->wide = (int16_t)ui_wide;
    f->gui_font = (uint8_t)ui_font;
    for (uint32_t i = 0; i < 256; ++i) f->adv[i] = ui_adv[i];
    view_h = WIN_H - TOOL_H - 20;
}

static int32_t browse_main(uint32_t argc) {
    if (guis_connect(&g) != FND_OK) return cmd_report("browse", "gui", FND_E_NOT_FOUND);
    init_fonts();
    body = fnd_mem_alloc(BODY_MAX);
    arena = fnd_mem_alloc(ARENA_SIZE);
    lay.items = fnd_mem_alloc(MAX_ITEMS * (uint32_t)sizeof(html_item));
    lay.text = fnd_mem_alloc(LAYOUT_TEXT);
    lay.cap = MAX_ITEMS, lay.textcap = LAYOUT_TEXT;
    if (!body || !arena || !lay.items || !lay.text) return cmd_report("browse", "memory", FND_E_NO_MEMORY);
    if (guis_create(g, 20, 30, WIN_W, WIN_H, "Browser", &win) != FND_OK) return cmd_report("browse", "gui", FND_E_NO_MEDIA);
    show_message("Foundation browser", "Type an address and press Enter. Pages come through the CNET HTTP bridge (node FF04).");
    set_status("Ready");
    redraw_all();
    if (argc > 1) navigate(fnd_argv(1), 1);
    for (;;) {
        guis_event ev;
        if (guis_next_event(g, FND_FOREVER, &ev) != FND_OK || ev.type == GUIS_EV_CLOSE) break;
        if (ev.type == GUIS_EV_KEY_DOWN) {
            if (on_key(ev.a)) break;
        } else if (ev.type == GUIS_EV_KEY_UP) {
            if (ev.a == 0xE1 || ev.a == 0xE5) shift = 0;
            if (ev.a == 0xE0 || ev.a == 0xE4) ctrl = 0;
            if (ev.a == 0xE2 || ev.a == 0xE6) alt = 0;
        } else if (ev.type == GUIS_EV_MOUSE_MOVE || ev.type == GUIS_EV_MOUSE_DOWN || ev.type == GUIS_EV_MOUSE_UP) {
            on_mouse(&ev);
        }
    }
    guis_destroy(g, win);
    return 0;
}

CMD_MAIN(browse_main)
