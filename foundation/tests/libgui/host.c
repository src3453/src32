/* Host test of the libgui core (no Foundation needed). */
#include <foundation/libgui.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static const gui_theme theme = {0, 1, 2, 3, 4, 5, 6, 0};
static uint8_t font[256 * GUI_FONT_H];
static gui_ctx ctx;
static uint8_t pixels[320 * 240];
static gui_surface surf = {pixels, 320, 240, 320};

static int32_t flag;
static int32_t clicks;
static const char *label_text = "Hello";
static int32_t show_extra;

static void ui(const gui_input *in) {
    gui_begin(&ctx, in);
    gui_layout(&ctx, 10, 10, GUI_VERTICAL);
    gui_label(&ctx, label_text);
    if (gui_button(&ctx, "OK")) clicks++;
    gui_checkbox(&ctx, "Enable", &flag);
    if (show_extra) gui_label(&ctx, "Extra");
    gui_end(&ctx);
}

static gui_input mouse(int mx, int my, int down, int pressed, int released) {
    gui_input in = {(int16_t)mx, (int16_t)my, (uint8_t)down, (uint8_t)pressed, (uint8_t)released, 0, 0};
    return in;
}

static int rect_eq(gui_rect a, int x, int y, int w, int h) { return a.x == x && a.y == y && a.w == w && a.h == h; }

int main(void) {
    for (int cp = 33; cp < 256; cp++)
        for (int row = 0; row < GUI_FONT_H; row++) font[cp * GUI_FONT_H + row] = 0xFF;
    gui_init(&ctx, 320, 240, &theme, font);

    gui_input idle = mouse(300, 200, 0, 0, 0);
    gui_rect d[GUI_MAX_DAMAGE];

    /* first frame: whole screen */
    CHECK(gui_wants_frame(&ctx, &idle));
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(d[0], 0, 0, 320, 240));
    CHECK(!gui_wants_frame(&ctx, &idle));

    /* layout: label (10,10,40,16); button y=10+16+4=30 h=24 w=16+16; checkbox y=58 */
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 0); /* identical frame: no damage */

    /* hover the button: only the button is damaged */
    gui_input over = mouse(20, 40, 0, 0, 0);
    CHECK(gui_wants_frame(&ctx, &over));
    ui(&over);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1);
    CHECK(rect_eq(d[0], 10, 30, 32, 24));
    gui_render(&ctx, &surf, 0);
    CHECK(pixels[35 * 320 + 14] == theme.hot);
    CHECK(pixels[0] == theme.bg);

    /* press then release over the button: one click */
    gui_input press = mouse(20, 40, 1, 1, 0);
    ui(&press);
    CHECK(clicks == 0);
    gui_render(&ctx, &surf, 0);
    CHECK(pixels[35 * 320 + 14] == theme.active);
    gui_input release = mouse(20, 40, 0, 0, 1);
    ui(&release);
    CHECK(clicks == 1);
    ui(&over);
    CHECK(clicks == 1);

    /* press on the button, release elsewhere: no click */
    ui(&press);
    gui_input away = mouse(200, 200, 0, 0, 1);
    ui(&away);
    CHECK(clicks == 1);

    /* checkbox toggles on click */
    gui_input cb_press = mouse(12, 60, 1, 1, 0), cb_release = mouse(12, 60, 0, 0, 1);
    ui(&cb_press);
    ui(&cb_release);
    CHECK(flag == 1);
    gui_render(&ctx, &surf, 0);
    CHECK(pixels[(58 + 2 + 5) * 320 + 10 + 5] == theme.accent);

    /* text change: damage covers old and new extents */
    ui(&idle);
    label_text = "Hello, world";
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1);
    CHECK(rect_eq(d[0], 10, 10, 12 * 8, 16));
    label_text = "Hi";
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1);
    CHECK(rect_eq(d[0], 10, 10, 12 * 8, 16)); /* old (wider) extent is repainted */

    /* added widget, then removed widget */
    show_extra = 1;
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1);
    CHECK(rect_eq(d[0], 10, 78, 40, 16));
    show_extra = 0;
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1);
    CHECK(rect_eq(d[0], 10, 78, 40, 16));

    /* partial render touches only the clip */
    memset(pixels, 0xEE, sizeof pixels);
    gui_rect clip = {10, 30, 32, 24};
    gui_render(&ctx, &surf, &clip);
    CHECK(pixels[30 * 320 + 9] == 0xEE);
    CHECK(pixels[29 * 320 + 10] == 0xEE);
    CHECK(pixels[30 * 320 + 10] == theme.border);
    CHECK(pixels[54 * 320 + 10] == 0xEE);

    /* request_frame and invalidate */
    CHECK(!gui_wants_frame(&ctx, &idle));
    gui_request_frame(&ctx);
    CHECK(gui_wants_frame(&ctx, &idle));
    ui(&idle);
    CHECK(!gui_wants_frame(&ctx, &idle));
    gui_invalidate(&ctx);
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(d[0], 0, 0, 320, 240));

    /* UTF-8 width: 'a' is one cell, U+3042 two, invalid byte one replacement (2 cells) */
    CHECK(gui_text_width("a") == 8);
    CHECK(gui_text_width("\xE3\x81\x82") == 16);
    CHECK(gui_text_width("\xE3\x81") == 16);

    /* too many widgets: no crash, whole screen damaged */
    gui_begin(&ctx, &idle);
    for (int i = 0; i < GUI_MAX_GROUPS + 10; i++) gui_label(&ctx, "x");
    gui_end(&ctx);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(d[0], 0, 0, 320, 240));

    /* push_id separates equal labels */
    gui_begin(&ctx, &idle);
    gui_push_id(&ctx, "a"); gui_button(&ctx, "Go"); gui_pop_id(&ctx);
    gui_push_id(&ctx, "b"); gui_button(&ctx, "Go"); gui_pop_id(&ctx);
    CHECK(ctx.groups[ctx.cur][0].id != ctx.groups[ctx.cur][1].id);
    gui_end(&ctx);

    printf("libgui host passed\n");
    return 0;
}
