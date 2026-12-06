/* A small "About" window for the desktop. */
#include <foundation/guisrv.h>

#include "cmd.h"

static gui_ctx ctx;
static gui_input in;
static int closing;

static void ui(void) {
    gui_begin(&ctx, &in);
    gui_layout(&ctx, 12, 12, GUI_VERTICAL);
    gui_label(&ctx, "Foundation desktop");
    gui_label(&ctx, "gui server + libgui");
    if (gui_button(&ctx, "  OK  ")) closing = 1;
    gui_end(&ctx);
}

static int32_t about_main(uint32_t argc) {
    (void)argc;
    fnd_handle g;
    uint32_t id;
    if (guis_connect(&g) != FND_OK) return cmd_report("about", "gui", FND_E_NOT_FOUND);
    const gui_theme theme = GUIS_THEME_DEFAULT;
    gui_init(&ctx, 200, 100, &theme, 0);
    guis_use_font(g, &ctx, GUIS_FONT_UI);
    if (guis_create(g, 260, 180, 200, 100, "About", &id) != FND_OK) return cmd_report("about", "gui", FND_E_NO_MEDIA);
    ui();
    gui_rect all = {0, 0, 200, 100};
    guis_present(g, id, &ctx, &all);
    while (!closing) {
        guis_event ev;
        if (guis_next_event(g, FND_FOREVER, &ev) != FND_OK || ev.type == GUIS_EV_CLOSE) break;
        guis_input_apply(&in, &ev);
        if (gui_wants_frame(&ctx, &in)) {
            ui();
            gui_rect d[GUI_MAX_DAMAGE];
            uint32_t n = gui_damage(&ctx, d, GUI_MAX_DAMAGE);
            for (uint32_t i = 0; i < n; ++i) guis_present(g, id, &ctx, &d[i]);
        }
        guis_input_frame_done(&in);
    }
    guis_destroy(g, id);
    return 0;
}

CMD_MAIN(about_main)
