/* The desktop shell (doc/spec_Foundation_gui.md §7): a client of the display server "gui" made of three
 * kinds of bare windows -- a background with the application icons, a taskbar (Start button and one button
 * per window) and the Start menu popup. Applications are programs in /bin started with fnd_proc_exec;
 * the window list comes from the server (GUIS_LIST, refreshed on GUIS_EV_WINDOWS). */
#include <foundation/guisrv.h>

#include "cmd.h"

#define SCREEN_W 640
#define SCREEN_H 480
#define MENU_W 132
#define NAPPS 4
#define MAX_PROCS 8

typedef struct panel {
    gui_ctx ctx;
    gui_input in;
    uint32_t id; /* 0: not open */
    int16_t w, h;
} panel;

static panel desk, bar, menu;
static fnd_handle g;
static guis_winfo wins[GUIS_MAX_WINFO];
static int32_t nwins;
static fnd_handle procs[MAX_PROCS];
static uint32_t nprocs;
static int want_menu, want_quit, want_launch = -1, want_activate;
static int32_t tb_h = 28;      /* the taskbar: a button (line height + 8) and 2 pixels around it */
static int32_t ui_line = 16;   /* the line height of the font the panels use */

/* The Unifont buttons get their width from padding spaces; a TrueType font from a minimum width (gui_set_button_style),
 * as spaces are narrow there. */
static const char *app_label(const gui_ctx *c, uint32_t i) {
    static const char *const padded[NAPPS] = {"Terminal     ", "Files        ", "Calculator   ", "About        "};
    static const char *const plain[NAPPS] = {"Terminal", "Files", "Calculator", "About"};
    return (c->ttf ? plain : padded)[i];
}

static const char *app_path(uint32_t i) {
    switch (i) {
    case 0: return "/bin/terminal.wax";
    case 1: return "/bin/files.wax";
    case 2: return "/bin/calc.wax";
    default: return "/bin/about.wax";
    }
}

static void launch(uint32_t i) {
    const char *argv[1] = {app_path(i)};
    fnd_exec_t ex = {1u, argv, "/", 0, 0, 0, 0, 0};
    fnd_handle p;
    if (fnd_proc_exec(argv[0], &ex, &p) != FND_OK) return;
    if (nprocs < MAX_PROCS) procs[nprocs++] = p;
}

static void reap(void) {
    for (uint32_t i = 0; i < nprocs;) {
        int32_t code;
        if (fnd_sys_wait(procs[i], 0, &code) == FND_OK) {
            fnd_sys_handle_close(procs[i]);
            procs[i] = procs[--nprocs];
        } else {
            ++i;
        }
    }
}

static void decimal(uint32_t v, char *out) {
    char t[11];
    uint32_t n = 0;
    do t[n++] = (char)('0' + v % 10u); while ((v /= 10u) != 0);
    for (uint32_t i = 0; i < n; ++i) out[i] = t[n - 1 - i];
    out[n] = 0;
}

/* ---- the panels ---- */

static void open_panel(panel *p, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t flags, const char *title,
                       uint8_t bg) {
    gui_theme t = GUIS_THEME_DEFAULT;
    t.bg = bg;
    p->w = (int16_t)w;
    p->h = (int16_t)h;
    gui_init(&p->ctx, (int32_t)w, (int32_t)h, &t, 0);
    guis_use_font(g, &p->ctx, GUIS_FONT_UI); /* the Unifont when the server has no TrueType font */
    if (p->ctx.ttf) gui_set_button_style(&p->ctx, 96, 1);
    p->in = (gui_input){0};
    if (guis_create_ex(g, x, y, w, h, flags, title, &p->id) != FND_OK) p->id = 0;
}

static void close_panel(panel *p) {
    if (p->id) guis_destroy(g, p->id);
    p->id = 0;
}

static void desk_ui(panel *p) {
    gui_ctx *c = &p->ctx;
    gui_begin(c, &p->in);
    gui_layout(c, 16, 16, GUI_VERTICAL);
    gui_set_spacing(c, 8);
    for (uint32_t i = 0; i < NAPPS; ++i)
        if (gui_button(c, app_label(c, i))) want_launch = (int)i;
    gui_end(c);
}

static void bar_ui(panel *p) {
    gui_ctx *c = &p->ctx;
    gui_begin(c, &p->in);
    gui_layout(c, 2, 2, GUI_HORIZONTAL);
    gui_set_spacing(c, 2);
    if (gui_button(c, menu.id ? " Start " : " Start>")) want_menu = 1;
    for (int32_t i = 0; i < nwins; ++i) {
        char id[12], label[16];
        decimal(wins[i].id, id);
        uint32_t n = 0, k = 0;
        if (wins[i].focused) label[n++] = '[';
        while (wins[i].title[k] && k < 10) label[n++] = wins[i].title[k++];
        if (wins[i].focused) label[n++] = ']';
        label[n] = 0;
        gui_push_id(c, id);
        if (gui_button(c, label)) want_activate = (int)wins[i].id;
        gui_pop_id(c);
    }
    gui_end(c);
}

static void menu_ui(panel *p) {
    gui_ctx *c = &p->ctx;
    gui_begin(c, &p->in);
    gui_layout(c, 2, 2, GUI_VERTICAL);
    gui_set_spacing(c, 2);
    for (uint32_t i = 0; i < NAPPS; ++i)
        if (gui_button(c, app_label(c, i))) want_launch = (int)i;
    if (gui_button(c, "Quit desktop")) want_quit = 1;
    gui_end(c);
}

static void present_all(panel *p) {
    gui_rect all = {0, 0, p->w, p->h};
    guis_present(g, p->id, &p->ctx, &all);
}

static void present_damage(panel *p) {
    gui_rect d[GUI_MAX_DAMAGE];
    uint32_t n = gui_damage(&p->ctx, d, GUI_MAX_DAMAGE);
    for (uint32_t i = 0; i < n; ++i) guis_present(g, p->id, &p->ctx, &d[i]);
}

static void step(panel *p, void (*ui)(panel *)) {
    if (!p->id) return;
    if (gui_wants_frame(&p->ctx, &p->in)) {
        ui(p);
        present_damage(p);
    }
    guis_input_frame_done(&p->in);
}

static void refresh_windows(void) {
    nwins = guis_list(g, wins, GUIS_MAX_WINFO);
    if (nwins < 0) nwins = 0;
    gui_request_frame(&bar.ctx);
}

static void toggle_menu(void) {
    if (menu.id) {
        close_panel(&menu);
    } else {
        int32_t h = 2 + (NAPPS + 1) * (ui_line + 10);
        open_panel(&menu, 0, SCREEN_H - tb_h - h, MENU_W, h, GUIS_WF_BARE | GUIS_WF_TOP, "menu", GUIS_PAL_FACE);
        if (menu.id) {
            menu_ui(&menu);
            present_all(&menu);
        }
    }
    gui_request_frame(&bar.ctx);
}

static int32_t desktop_main(uint32_t argc) {
    (void)argc;
    if (guis_connect(&g) != FND_OK) return cmd_report("desktop", "gui", FND_E_NOT_FOUND);
    {   /* the taskbar's and the menu's sizes depend on the font */
        static gui_ctx probe;
        const gui_theme theme = GUIS_THEME_DEFAULT;
        gui_init(&probe, 1, 1, &theme, 0);
        guis_use_font(g, &probe, GUIS_FONT_UI);
        ui_line = probe.line_h;
        tb_h = ui_line + 12;
    }
    open_panel(&desk, 0, 0, SCREEN_W, SCREEN_H - tb_h, GUIS_WF_BARE | GUIS_WF_BACK, "desktop", GUIS_PAL_DESKTOP);
    open_panel(&bar, 0, SCREEN_H - tb_h, SCREEN_W, tb_h, GUIS_WF_BARE | GUIS_WF_TOP, "taskbar", GUIS_PAL_FACE);
    if (bar.ctx.ttf) gui_set_button_style(&bar.ctx, 0, 0); /* taskbar buttons fit their text */
    if (!desk.id || !bar.id) return cmd_report("desktop", "gui", FND_E_NO_MEDIA);
    guis_watch(g, 1);
    nwins = guis_list(g, wins, GUIS_MAX_WINFO);
    if (nwins < 0) nwins = 0;
    desk_ui(&desk);
    present_all(&desk);
    bar_ui(&bar);
    present_all(&bar);
    for (;;) {
        guis_event ev;
        if (guis_next_event(g, FND_FOREVER, &ev) != FND_OK) break;
        reap();
        panel *target = ev.window == desk.id ? &desk : ev.window == bar.id ? &bar : ev.window == menu.id ? &menu : 0;
        if (ev.type == GUIS_EV_WINDOWS) refresh_windows();
        if (target) {
            if (ev.type == GUIS_EV_MOUSE_DOWN && target == &desk && menu.id) toggle_menu(); /* a click elsewhere */
            guis_input_apply(&target->in, &ev);
        }
        step(&desk, desk_ui);
        step(&bar, bar_ui);
        step(&menu, menu_ui);
        if (want_activate) {
            guis_activate(g, (uint32_t)want_activate);
            want_activate = 0;
        }
        if (want_menu) {
            want_menu = 0;
            toggle_menu();
        }
        if (want_launch >= 0) {
            launch((uint32_t)want_launch);
            want_launch = -1;
            if (menu.id) toggle_menu();
        }
        if (want_quit) break;
    }
    close_panel(&menu);
    close_panel(&bar);
    close_panel(&desk);
    for (uint32_t i = 0; i < nprocs; ++i) fnd_proc_kill(procs[i]);
    return 0;
}

CMD_MAIN(desktop_main)
