/* libhtml on the host: parser tree shapes, entities, layout geometry, hit testing and html_emit. */
#include <foundation/libhtml.h>
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static uint32_t arena[1 << 16];
static html_item items[4096];
static char ltext[1 << 16];
static html_metrics metrics;

static void init_metrics(void) {
    memset(&metrics, 0, sizeof metrics);
    for (int f = 0; f < 3; ++f) {
        metrics.font[f].line_h = (int16_t)(16 + 8 * f);
        metrics.font[f].ascent = (int16_t)(13 + 6 * f);
        metrics.font[f].wide = (int16_t)(16 + 8 * f);
        metrics.font[f].gui_font = (uint8_t)f;
        for (int c = 0; c < 256; ++c) metrics.font[f].adv[c] = (uint8_t)(8 + 4 * f);
    }
}

static html_doc doc;
static html_layout lay;

static void parse(const char *src) {
    CHECK(html_parse(&doc, arena, sizeof arena, src, (uint32_t)strlen(src)) >= 1);
}

static const char *dump(void) {
    static char buf[4096];
    html_dump(&doc, buf, sizeof buf);
    return buf;
}

static void layout(const char *src, int32_t width) {
    parse(src);
    lay.items = items, lay.cap = 4096, lay.text = ltext, lay.textcap = sizeof ltext;
    html_layout_page(&doc, &metrics, width, &lay);
}

static int tree(const char *src, const char *want) {
    parse(src);
    const char *got = dump();
    if (strcmp(got, want)) {
        printf("tree of %s\n  want %s\n  got  %s\n", src, want, got);
        ++failures;
        return 0;
    }
    return 1;
}

static const html_item *find_text(const char *needle) {
    for (uint32_t i = 0; i < lay.nitems; ++i) {
        const html_item *it = &lay.items[i];
        if (it->kind != HTML_K_TEXT) continue;
        uint32_t n = (uint32_t)strlen(needle);
        for (uint32_t k = 0; k + n <= it->len; ++k)
            if (!memcmp(lay.text + it->text + k, needle, n)) return it;
    }
    return 0;
}

static void test_parser(void) {
    tree("<p>hello", "p(\"hello\")");
    tree("<p>a<p>b", "p(\"a\"),p(\"b\")");
    tree("<div><p>a<div>b</div></div>", "div(p(\"a\"),div(\"b\"))");
    tree("<ul><li>a<li>b<ul><li>c</ul><li>d</ul>", "ul(li(\"a\"),li(\"b\",ul(li(\"c\"))),li(\"d\"))");
    tree("<dl><dt>t<dd>d<dt>u<dd>e</dl>", "dl(dt(\"t\"),dd(\"d\"),dt(\"u\"),dd(\"e\"))");
    tree("<table><tr><td>a<td>b<tr><td>c</table>", "table(tr(td(\"a\"),td(\"b\")),tr(td(\"c\")))");
    tree("<table><thead><tr><th>h<tbody><tr><td>x</table>", "table(thead(tr(th(\"h\"))),tbody(tr(td(\"x\"))))");
    tree("<b>bold <i>both</b> italic</i>", "b(\"bold \",i(\"both\")),\" italic\"");
    tree("a<br>b<hr>c<img src=x>d", "\"a\",br,\"b\",hr,\"c\",img,\"d\"");
    tree("<!doctype html><!-- c --><p>x<!--y-->z</p>", "p(\"xz\")");
    tree("<p class=a id='b' data-x=\"1 2\">t", "p(\"t\")");
    tree("<a href=\"x\">1<a href=\"y\">2</a>", "a(\"1\"),a(\"2\")");
    tree("</div></foo>text", "\"text\"");
    tree("<foo-bar x=1>t</foo-bar><baz/>u", "foo-bar(\"t\"),baz,\"u\"");
    tree("<head><title>T &amp; U</title><style>p{}</style></head><body>x", "head(title(\"T & U\"),style(\"p{}\")),body(\"x\")");
    tree("<script>if (a<b && c>d) {}</script>after", "script(\"if (a<b && c>d) {}\"),\"after\"");
    tree("<select><option>a<option>b</select>", "select(option(\"a\"),option(\"b\"))");
    tree("1 < 2 & 3 > 2 &bogus; &amp", "\"1 < 2 & 3 > 2 &bogus; &\"");
    tree("<textarea>\nline &lt;1&gt;</textarea>", "textarea(\"line <1>\")");
}

static void test_entities(void) {
    tree("&lt;&gt;&amp;&quot;&nbsp;&copy;&eacute;&#65;&#x41;&#x3042;&hellip;&#128512;", "\"<>&\"\xC2\xA0\xC2\xA9\xC3\xA9" "AA\xE3\x81\x82\xE2\x80\xA6\xF0\x9F\x98\x80\"");
    parse("<a href=\"?a=1&amp;b=2&c=3\">x</a>");
    const char *h = html_attr_get(&doc, 1, "href");
    CHECK(h && !strcmp(h, "?a=1&b=2&c=3"));
    CHECK(html_attr_get(&doc, 1, "nope") == 0);
    parse("<A HREF=x TARGET=_top>");
    CHECK(html_attr_get(&doc, 1, "href") && !strcmp(html_attr_get(&doc, 1, "href"), "x"));
}

static void test_plain_text(void) {
    const char *src = "a <b> &amp;\n  c\n";
    CHECK(html_parse_text(&doc, arena, sizeof arena, src, (uint32_t)strlen(src)) == 3);
    CHECK(!strcmp(dump(), "pre(\"a <b> &amp;\\n  c\\n\")"));
    lay.items = items, lay.cap = 4096, lay.text = ltext, lay.textcap = sizeof ltext;
    html_layout_page(&doc, &metrics, 320, &lay);
    CHECK(find_text("a <b> &amp;") != 0 && find_text("  c") != 0);
}

static void test_title_and_overflow(void) {
    char t[64];
    parse("<title>  A\n  title \t</title><p>x");
    CHECK(html_title(&doc, t, sizeof t) == 7 && !strcmp(t, "A title"));
    parse("<p>no title");
    CHECK(html_title(&doc, t, sizeof t) == 0);
    static char big[100000];
    for (int i = 0; i < 20000; ++i) memcpy(big + i * 5, "<b>x ", 5);
    html_parse(&doc, arena, 4096, big, 100000);
    CHECK(doc.overflow);
    CHECK(doc.nnodes >= 1);
    html_layout_page(&doc, &metrics, 200, &(html_layout){items, ltext, 4096, sizeof ltext, 0, 0, 0, 0, 0, 0});
}

static void test_layout_basic(void) {
    layout("<p>Hello world</p>", 320);
    const html_item *it = find_text("Hello world");
    CHECK(it && it->x == 8 && it->w == 11 * 8 && it->h == 16);
    CHECK(it && it->y >= 8 && it->y <= 20);
    CHECK(lay.height > 8 + 16);

    /* wrapping: 320 - 16 = 304 px = 38 cells */
    layout("<p>aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj</p>", 320);
    const html_item *a = find_text("aaaa"), *j = find_text("jjjj");
    CHECK(a && j && j->y > a->y);
    for (uint32_t i = 0; i < lay.nitems; ++i)
        CHECK(lay.items[i].x + lay.items[i].w <= 320 - 8 + 0);

    /* spaces collapse and trim */
    layout("<p>   a \n\t b   </p>", 320);
    it = find_text("a b");
    CHECK(it && it->len == 3 && it->x == 8);

    /* a word longer than a line breaks between characters */
    layout("<p>0123456789012345678901234567890123456789012345678901234567890123456789</p>", 200);
    CHECK(lay.nitems >= 3);
    for (uint32_t i = 0; i < lay.nitems; ++i) CHECK(lay.items[i].x + lay.items[i].w <= 200 - 8);

    /* br */
    layout("a<br>b", 320);
    CHECK(find_text("b")->y > find_text("a")->y);
    layout("<p>a</p><p>b</p>", 320);
    CHECK(find_text("b")->y - find_text("a")->y == 16 + 10);
}

static void test_layout_japanese(void) {
    /* 20 hiragana: 20 * 16 = 320 px in a 160 - 16 = 144 px line = 9 characters */
    layout("<p>\xE3\x81\x82\xE3\x81\x84\xE3\x81\x86\xE3\x81\x88\xE3\x81\x8A\xE3\x81\x8B\xE3\x81\x8D\xE3\x81\x8F\xE3\x81\x91"
           "\xE3\x81\x93\xE3\x81\x95\xE3\x81\x97\xE3\x81\x99\xE3\x81\x9B\xE3\x81\x9D\xE3\x81\x9F\xE3\x81\xA1\xE3\x81\xA4"
           "\xE3\x81\xA6\xE3\x81\xA8</p>", 160);
    CHECK(lay.nitems >= 3);
    int32_t first = lay.items[0].y;
    CHECK(lay.items[0].len == 27); /* 9 characters on the first line */
    CHECK(lay.items[1].y > first);

    /* kinsoku: a full stop does not start a line */
    layout("<p>\xE3\x81\x82\xE3\x81\x84\xE3\x81\x86\xE3\x81\x88\xE3\x81\x8A\xE3\x81\x8B\xE3\x81\x8D\xE3\x81\x8F\xE3\x81\x91"
           "\xE3\x80\x82\xE3\x81\x93</p>", 160);
    CHECK(lay.nitems == 2);
    CHECK(lay.items[0].len == 30); /* 9 characters and the full stop (1 px over, kept together) */
}

static void test_layout_blocks(void) {
    layout("<h1>Title</h1><p>x</p>", 320);
    const html_item *h = find_text("Title");
    CHECK(h && h->font == 2 && (h->style & HTML_S_BOLD) && h->h == 32 && h->w == 5 * 16);

    layout("<ul><li>one<li>two</ul>", 320);
    const html_item *o = find_text("one"), *t = find_text("two");
    CHECK(o && t && o->x == 8 + 28 && t->y > o->y);
    CHECK(find_text("\xE2\x80\xA2") != 0); /* bullet */

    layout("<ol start=3><li>a<li>b</ol>", 320);
    CHECK(find_text("3.") && find_text("4."));

    layout("<blockquote>quoted</blockquote>", 320);
    CHECK(find_text("quoted")->x == 8 + 28);
    int bars = 0;
    for (uint32_t i = 0; i < lay.nitems; ++i) bars += lay.items[i].kind == HTML_K_RECT;
    CHECK(bars == 1);

    layout("<hr>", 320);
    CHECK(lay.nitems == 1 && lay.items[0].kind == HTML_K_RECT && lay.items[0].w == 304);

    layout("<pre>a  b\n  c\n</pre>", 320);
    CHECK(find_text("a  b") != 0 && find_text("  c") != 0);
    CHECK(find_text("  c")->y > find_text("a  b")->y);
    CHECK(find_text("a  b")->style & HTML_S_MONO);

    layout("<center>mid</center>", 320);
    CHECK(find_text("mid")->x == 8 + (304 - 24) / 2);
    layout("<p align=right>r</p>", 320);
    CHECK(find_text("r")->x == 320 - 8 - 8);

    layout("<p>Hidden<script>var x;</script><style>p{}</style> shown</p>", 320);
    CHECK(find_text("var") == 0 && find_text("p{}") == 0 && find_text("Hidden shown") != 0);
}

static void test_layout_inline(void) {
    layout("<p>plain <b>bold</b> <a href=\"/x\">link</a> <code>mono</code> end</p>", 640);
    const html_item *b = find_text("bold"), *a = find_text("link"), *c = find_text("mono");
    CHECK(b && (b->style & HTML_S_BOLD));
    CHECK(a && a->color == HTML_C_LINK && (a->style & HTML_S_UNDER) && a->link != HTML_NONE);
    CHECK(c && c->color == HTML_C_CODE && (c->style & HTML_S_MONO));
    const char *href = html_attr_get(&doc, a->link, "href");
    CHECK(href && !strcmp(href, "/x"));
    CHECK(html_hit(&lay, a->x + 2, a->y + 2) == a->link);
    CHECK(html_hit(&lay, b->x + 2, b->y + 2) == HTML_NONE);
    CHECK(html_hit(&lay, 600, 600) == HTML_NONE);
    /* adjacent words of the same style are one item */
    layout("<p>one two three</p>", 640);
    CHECK(lay.nitems == 1);
    /* a link wrapping onto a second line stays a link on both */
    layout("<p><a href=\"u\">aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk</a></p>", 200);
    CHECK(lay.nitems >= 2);
    for (uint32_t i = 0; i < lay.nitems; ++i) CHECK(lay.items[i].link != HTML_NONE);

    layout("<img src=a alt=\"a cat\"> <input type=text value=hi> <input type=submit> <input type=hidden>", 640);
    int boxes = 0;
    for (uint32_t i = 0; i < lay.nitems; ++i) boxes += lay.items[i].kind == HTML_K_BOX;
    CHECK(boxes == 3);
}

static void test_layout_table(void) {
    layout("<table border=1><tr><td>aa<td>bb</tr><tr><td>cc<td>dd</tr></table>", 320);
    const html_item *a = find_text("aa"), *b = find_text("bb"), *c = find_text("cc");
    CHECK(a && b && c);
    CHECK(b->x > a->x + a->w);
    CHECK(c->y > a->y && c->x == a->x);
    int frames = 0;
    for (uint32_t i = 0; i < lay.nitems; ++i) frames += lay.items[i].kind == HTML_K_FRAME;
    CHECK(frames == 4);

    /* wide content shrinks the columns to the page width */
    layout("<table><tr><td>aaaa bbbb cccc dddd eeee ffff gggg hhhh<td>aaaa bbbb cccc dddd eeee ffff gggg hhhh</table>", 320);
    for (uint32_t i = 0; i < lay.nitems; ++i) CHECK(lay.items[i].x + lay.items[i].w <= 320);
    CHECK(lay.height > 16 * 4);

    /* colspan and th */
    layout("<table><tr><th colspan=2>head<tr><td>l<td>r</table>", 320);
    CHECK(find_text("head")->style & HTML_S_BOLD);
    CHECK(find_text("r")->x > find_text("l")->x);
    CHECK(find_text("l")->y > find_text("head")->y);

    /* nested table inside a cell */
    layout("<table><tr><td><table><tr><td>in</table><td>out</table>", 320);
    CHECK(find_text("in") && find_text("out") && find_text("out")->x > find_text("in")->x);
}

static void test_emit(void) {
    layout("<p>Hello <b>bold</b> <a href=\"x\">link</a></p><hr><p>below</p>", 320);
    gui_cmd cmds[64];
    char text[512];
    uint8_t pal[HTML_C_COUNT] = {1, 9, 4, 3};
    uint32_t next = 0;
    uint32_t n = html_emit(&lay, &metrics, pal, 0, 480, cmds, 64, text, sizeof text, &next);
    CHECK(n >= 6 && next == lay.nitems);
    int texts = 0, rects = 0;
    for (uint32_t i = 0; i < n; ++i) {
        texts += cmds[i].op == GUI_OP_TEXT;
        rects += cmds[i].op == GUI_OP_RECT;
        if (cmds[i].op == GUI_OP_TEXT) CHECK(cmds[i].text_off + cmds[i].text_len <= sizeof text);
    }
    CHECK(texts >= 5 && rects >= 2); /* hr and the link underline */
    /* scrolled past everything: nothing */
    next = 0;
    CHECK(html_emit(&lay, &metrics, pal, 1000, 480, cmds, 64, text, sizeof text, &next) == 0);
    /* a small buffer is filled in rounds */
    next = 0;
    uint32_t total = 0;
    for (int round = 0; round < 50 && next < lay.nitems; ++round) total += html_emit(&lay, &metrics, pal, 0, 480, cmds, 3, text, sizeof text, &next);
    CHECK(next == lay.nitems && total >= 6);
}

int main(void) {
    init_metrics();
    test_parser();
    test_entities();
    test_plain_text();
    test_title_and_overflow();
    test_layout_basic();
    test_layout_japanese();
    test_layout_blocks();
    test_layout_inline();
    test_layout_table();
    test_emit();
    if (failures) {
        printf("libhtml host: %d failure(s)\n", failures);
        return 1;
    }
    printf("libhtml host passed\n");
    return 0;
}
