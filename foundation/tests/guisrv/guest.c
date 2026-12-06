/* A client of the display server "gui": two overlapping windows drawn with libgui (the WAL "gui"),
 * whose commands the server renders. Argument "v" or "d" keeps the screen for the host to read pixels
 * ("d": the host drags window two by its title bar); "e" handles events until the close box of window
 * two is clicked, checks what arrived, ends the session and prints. */
#include <foundation/guisrv.h>
#include <foundation/sys.h>
#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)

static gui_ctx ca, cb, cm;
static gui_input idle;

static void ui(gui_ctx *c, const char *label) {
    gui_begin(c, &idle);
    gui_layout(c, 10, 10, GUI_VERTICAL);
    gui_button(c, "OK");
    gui_label(c, label);
    gui_end(c);
}

int main(void) {
    fnd_init();
    const char *arg = fnd_argc() > 1 ? fnd_argv(1) : "";
    fnd_handle g;
    CHECK(guis_connect(&g) == FND_OK);
    const gui_theme theme_a = GUIS_THEME_DEFAULT;
    gui_theme theme_b = GUIS_THEME_DEFAULT;
    theme_b.bg = GUIS_PAL_WHITE;
    gui_init(&ca, 200, 120, &theme_a, 0);
    gui_init(&cb, 200, 120, &theme_b, 0);
    uint32_t a, b;
    CHECK(guis_create(g, 100, 100, 200, 120, "One", &a) == FND_OK && a > 0);
    ui(&ca, "first");
    gui_rect all = {0, 0, 200, 120};
    CHECK(guis_present(g, a, &ca, &all) == FND_OK);
    CHECK(guis_create(g, 180, 140, 200, 120, "Two", &b) == FND_OK && b != a);
    ui(&cb, "second");
    CHECK(guis_present(g, b, &cb, &all) == FND_OK);
    /* Bad requests. */
    CHECK(guis_create(g, 0, 0, 0, 10, "x", &a) == FND_E_BAD_ARG);
    CHECK(guis_create(g, 0, 0, 641, 10, "x", &a) == FND_E_BAD_ARG);
    CHECK(guis_destroy(g, 0x7777) == FND_E_BAD_HANDLE);
    guis_event ev;
    CHECK(guis_next_event(g, 0, &ev) == FND_OK && ev.type == GUIS_EV_FOCUS); /* window one gained the focus */
    if (arg[0] == 'm') {
        /* Many glyphs in one request (10 labels of 20 letters = 200 glyphs, 800 SGC words (the FIFO holds 256)): none may be lost. */
        gui_init(&cm, 200, 250, &theme_a, 0);
        uint32_t m;
        CHECK(guis_create(g, 400, 20, 200, 250, "Many", &m) == FND_OK);
        gui_begin(&cm, &idle);
        gui_layout(&cm, 0, 0, GUI_VERTICAL);
        for (int i = 0; i < 10; ++i) {
            char id[2] = {(char)('a' + i), 0};
            gui_push_id(&cm, id);
            gui_label(&cm, "iiiiiiiiiiiiiiiiiiii");
            gui_pop_id(&cm);
        }
        gui_end(&cm);
        gui_rect big = {0, 0, 200, 250};
        CHECK(guis_present(g, m, &cm, &big) == FND_OK);
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 'f') {
        /* TrueType (/etc/gui.conf: font 1): metrics, then a label drawn in it with a glyph outside ASCII (JIT). */
        uint32_t w0, w1, w2, line, ascent;
        CHECK(guis_text_metrics(g, 0, "ab", &w0, &line, &ascent) == FND_OK && w0 == 16 && line == 16);
        CHECK(guis_text_metrics(g, 1, "A", &w1, &line, &ascent) == FND_OK && w1 > 0 && line > 0 && ascent > 0);
        CHECK(guis_text_metrics(g, 1, "AA", &w2, 0, 0) == FND_OK && w2 == 2 * w1);
        CHECK(guis_text_metrics(g, 1, "\xC3\xA9", &w2, 0, 0) == FND_OK && w2 > 0); /* U+00E9, not cached yet */
        CHECK(guis_text_metrics(g, 4, "A", &w1, 0, 0) == FND_E_BAD_ARG);
        gui_init(&cm, 200, 120, &theme_a, 0);
        CHECK(guis_use_font(g, &cm, GUIS_FONT_UI) == FND_OK && cm.ttf == 1 && cm.line_h == (int16_t)line);
        CHECK(gui_text_width_c(&cm, "AA") == (int32_t)(2 * w1)); /* libgui measures with the server's advances */
        CHECK(gui_text_width_c(&cm, "A\xC3\xA9") == (int32_t)(w1 + w2));
        uint32_t m;
        CHECK(guis_create(g, 300, 300, 200, 120, "Font", &m) == FND_OK);
        gui_begin(&cm, &idle);
        gui_layout(&cm, 10, 10, GUI_VERTICAL);
        gui_label(&cm, "A\xC3\xA9" "A");
        gui_end(&cm);
        CHECK(cm.cmds[0].op == GUI_OP_TEXT && cm.cmds[0].reserved0 == 1); /* the label's command names the font */
        gui_rect box = {0, 0, 200, 120};
        CHECK(guis_present(g, m, &cm, &box) == FND_OK);
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 'v' || arg[0] == 'd') for (;;) fnd_sys_sleep(10);

    uint32_t got = 0;
    for (;;) {
        CHECK(guis_next_event(g, FND_FOREVER, &ev) == FND_OK);
        if (ev.type == GUIS_EV_MOUSE_DOWN && ev.window == b && ev.x == 70 && ev.y == 60) got |= 1;
        if (ev.type == GUIS_EV_MOUSE_UP && ev.window == b && ev.x == 70 && ev.y == 60) got |= 2;
        if (ev.type == GUIS_EV_KEY_DOWN && ev.window == b && ev.a == 4) got |= 4;
        if (ev.type == GUIS_EV_KEY_UP && ev.window == b && ev.a == 4) got |= 8;
        if (ev.type == GUIS_EV_CLOSE && ev.window == b) break;
    }
    CHECK(got == 15);
    CHECK(guis_destroy(g, b) == FND_OK);
    CHECK(guis_destroy(g, b) == FND_E_BAD_HANDLE);
    CHECK(guis_destroy(g, a) == FND_OK); /* the last window: the console comes back */
    CHECK(fnd_close(g) == FND_OK);
    fnd_con_write("guisrv passed\n");
    return 0;
}
