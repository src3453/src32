/* A calculator window for the desktop (a libgui application): integers, + - * /, the keyboard digits. */
#include <foundation/guisrv.h>

#include "cmd.h"

#define WIN_W 184
#define WIN_H 148

static gui_ctx ctx;
static gui_input in;
static int32_t acc, cur, fresh = 1, error;
static char op;

static void apply(void) {
    if (!op) acc = cur;
    else if (op == '+') acc += cur;
    else if (op == '-') acc -= cur;
    else if (op == '*') acc *= cur;
    else if (cur == 0) error = 1;
    else acc /= cur;
    cur = acc;
}

static void press(char k) {
    if (k >= '0' && k <= '9') {
        if (error) return;
        if (fresh) cur = 0;
        fresh = 0;
        if (cur < 99999999) cur = cur * 10 + (k - '0');
    } else if (k == 'C') {
        acc = cur = 0;
        op = 0;
        fresh = 1;
        error = 0;
    } else if (!error) {
        if (!fresh || op == 0) apply();
        op = k == '=' ? 0 : k;
        fresh = 1;
    }
}

static void number(char *out, int32_t v) {
    char t[12];
    uint32_t n = 0, neg = v < 0, u = neg ? 0u - (uint32_t)v : (uint32_t)v, k = 0;
    do t[n++] = (char)('0' + u % 10u); while ((u /= 10u) != 0);
    if (neg) out[k++] = '-';
    while (n) out[k++] = t[--n];
    out[k] = 0;
}

static char key_char(uint32_t usage) {
    if (usage >= 0x1E && usage <= 0x26) return (char)('1' + (usage - 0x1E));
    if (usage == 0x27) return '0';
    if (usage == 0x28) return '=';
    if (usage == 0x29) return 'C';
    return 0;
}

static void ui(void) {
    static const char rows[4][5] = {"789/", "456*", "123-", "C0=+"};
    char text[16];
    gui_begin(&ctx, &in);
    if (error) {
        text[0] = 'E', text[1] = 'r', text[2] = 'r', text[3] = 0;
    } else {
        number(text, cur);
    }
    gui_layout(&ctx, 8, 8, GUI_VERTICAL);
    gui_label(&ctx, text);
    for (uint32_t r = 0; r < 4; ++r) {
        gui_layout(&ctx, 8, 32 + (int32_t)r * 28, GUI_HORIZONTAL);
        gui_set_spacing(&ctx, 2);
        for (uint32_t k = 0; k < 4; ++k) {
            char label[4] = {' ', rows[r][k], ' ', 0};
            if (gui_button(&ctx, label)) press(rows[r][k]);
        }
    }
    gui_end(&ctx);
}

static int32_t calc_main(uint32_t argc) {
    (void)argc;
    fnd_handle g;
    uint32_t id;
    if (guis_connect(&g) != FND_OK) return cmd_report("calc", "gui", FND_E_NOT_FOUND);
    const gui_theme theme = GUIS_THEME_DEFAULT;
    gui_init(&ctx, WIN_W, WIN_H, &theme, 0);
    if (guis_create(g, 200, 120, WIN_W, WIN_H, "Calculator", &id) != FND_OK) return cmd_report("calc", "gui", FND_E_NO_MEDIA);
    ui();
    gui_rect all = {0, 0, WIN_W, WIN_H};
    guis_present(g, id, &ctx, &all);
    for (;;) {
        guis_event ev;
        if (guis_next_event(g, FND_FOREVER, &ev) != FND_OK) break;
        if (ev.type == GUIS_EV_CLOSE) break;
        guis_input_apply(&in, &ev);
        if (ev.type == GUIS_EV_KEY_DOWN && key_char(ev.a)) {
            press(key_char(ev.a));
            gui_invalidate(&ctx);
        }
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

CMD_MAIN(calc_main)
