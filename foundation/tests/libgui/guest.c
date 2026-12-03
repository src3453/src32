/* libgui through the WAL "gui" in Foundation: the UI is built and rendered by the WAL into
 * a RAM surface, and the damaged rectangles reach /dev/fb0 (INDEX8 640x480) with FB_BLIT.
 * Argument "h" ends hovering the button, "a" ends with the button held down; both keep the
 * screen so the host can read pixels. */
#include <foundation/fb.h>
#include <foundation/libgui.h>
#include <foundation/sys.h>
#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)

#define OX 100 /* the UI's origin on the screen */
#define OY 100
#define UW 256
#define UH 96

static gui_ctx ctx;
static uint8_t font[256 * GUI_FONT_H];
static uint8_t pixels[UW * UH];
static gui_surface surf = {pixels, UW, UH, UW};
static const gui_theme theme = {0, 1, 2, 3, 4, 5, 6, 0};
/* bg black, panel grey, fg white, border yellow, hot blue, active orange, accent green */
static const uint8_t palette[7 * 3] = {0, 0, 0, 80, 80, 80, 255, 255, 255, 200, 200, 0, 0, 128, 255, 255, 128, 0, 0, 255, 0};
static int32_t flag, clicks;
static fnd_handle fb;

static void ui(const gui_input *in) {
    gui_begin(&ctx, in);
    gui_layout(&ctx, 10, 10, GUI_VERTICAL);
    gui_label(&ctx, "Hello");
    if (gui_button(&ctx, "OK")) clicks++;
    gui_checkbox(&ctx, "Enable", &flag);
    gui_end(&ctx);
}

/* Renders the rectangle into the RAM surface and sends it to the screen, a few rows at a time. */
static void present(const gui_rect *r) {
    gui_render(&ctx, &surf, r);
    for (int32_t y = r->y; y < r->y + r->h; y += 8) {
        int32_t rows = r->y + r->h - y < 8 ? r->y + r->h - y : 8;
        uint8_t strip[8 * UW];
        for (int32_t j = 0; j < rows; ++j)
            for (int32_t x = 0; x < r->w; ++x) strip[j * r->w + x] = pixels[(y + j) * UW + r->x + x];
        fnd_fb_blit b = {FND_FB_BLIT_DATA, 0, FND_FB_ROP_COPY, 0, 0, OX + r->x, OY + y, r->w, rows, 0, 0};
        CHECK(fnd_fb_blit_op(fb, &b, strip, 0) == FND_OK);
    }
}

static gui_input mouse(int mx, int my, int down, int pressed, int released) {
    gui_input in = {(int16_t)mx, (int16_t)my, (uint8_t)down, (uint8_t)pressed, (uint8_t)released, 0, 0};
    return in;
}

static int32_t rect_eq(const gui_rect *a, int x, int y, int w, int h) {
    return a->x == x && a->y == y && a->w == w && a->h == h;
}

int main(void) {
    fnd_init();
    const char *arg = fnd_argc() > 1 ? fnd_argv(1) : "";
    for (int cp = 33; cp < 256; cp++)
        for (int row = 0; row < GUI_FONT_H; row++) font[cp * GUI_FONT_H + row] = (uint8_t)(row & 1 ? 0xFF : 0x7E);
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &fb) == FND_OK);
    CHECK(fnd_fb_set_format(fb, FND_FB_INDEX8_640) == FND_OK);
    CHECK(fnd_fb_clut_write(fb, 0, 7, palette) == FND_OK);
    fnd_fb_blit clear = {FND_FB_BLIT_FILL, 0, FND_FB_ROP_COPY, 0, 0, 0, 0, 640, 480, 0, 0};
    CHECK(fnd_fb_blit_op(fb, &clear, 0, 0) == FND_OK);

    gui_init(&ctx, UW, UH, &theme, font);
    gui_rect d[GUI_MAX_DAMAGE];
    gui_input idle = mouse(250, 90, 0, 0, 0);
    CHECK(gui_wants_frame(&ctx, &idle));
    ui(&idle);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(&d[0], 0, 0, UW, UH));
    present(&d[0]);
    CHECK(!gui_wants_frame(&ctx, &idle));
    CHECK(gui_text_width("OK") == 16);
    gui_rect nr;
    gui_layout(&ctx, 3, 4, GUI_HORIZONTAL);
    gui_next_rect(&ctx, 10, 5, &nr);
    CHECK(rect_eq(&nr, 3, 4, 10, 5));
    gui_next_rect(&ctx, 6, 5, &nr);
    CHECK(rect_eq(&nr, 17, 4, 6, 5));

    /* Hover the button: only its rectangle is damaged and redrawn. */
    gui_input over = mouse(20, 40, 0, 0, 0);
    CHECK(gui_wants_frame(&ctx, &over));
    ui(&over);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(&d[0], 10, 30, 32, 24));
    present(&d[0]);
    if (arg[0] == 'h') for (;;) fnd_sys_sleep(10);

    gui_input press = mouse(20, 40, 1, 1, 0);
    ui(&press);
    CHECK(clicks == 0);
    CHECK(gui_damage(&ctx, d, GUI_MAX_DAMAGE) == 1 && rect_eq(&d[0], 10, 30, 32, 24));
    present(&d[0]);
    if (arg[0] == 'a') for (;;) fnd_sys_sleep(10);

    gui_input release = mouse(20, 40, 0, 0, 1);
    ui(&release);
    CHECK(clicks == 1);
    gui_input cb_press = mouse(12, 60, 1, 1, 0), cb_release = mouse(12, 60, 0, 0, 1);
    ui(&cb_press);
    ui(&cb_release);
    CHECK(flag == 1);
    gui_invalidate(&ctx);
    ui(&cb_release);
    gui_rect all = {0, 0, UW, UH};
    present(&all);
    CHECK(fnd_close(fb) == FND_OK); /* the console text written while fb0 is open is lost on close */
    fnd_con_write("libgui passed\n");
    return 0;
}
