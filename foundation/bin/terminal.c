/* A terminal window for the desktop: a line editor and a text screen (64x20, ASCII, a few ANSI
 * sequences) that runs the programs in /bin on a pty. The Foundation shell
 * itself reads the console, so this is a small command runner of its own: built-ins cd, clear,
 * exit, help; anything else is started as /bin/<name>.wax (or the given path) with the words of
 * the line (double quotes group). Each program gets a pty (/dev/ptmx, API §9.10): its terminal edits
 * and echoes what is typed while it runs, and its console is the pty slave. Ctrl+C kills it. A reader
 * thread moves the master's output into a ring that the window loop drains, because a master read
 * cannot be waited on together with window events. */
#include <foundation/api.h>
#include <foundation/guisrv.h>

#include "cmd.h"

#define TCOLS 64
#define TROWS 20
#define WIN_W 520
#define WIN_H 324
#define MARGIN_Y 2
#define RING 2048u
#define MAX_ARGS 16

static gui_ctx ctx;
static gui_input in;
static fnd_handle g;
static uint32_t win;
static int32_t win_h = WIN_H; /* TROWS lines of the UI font when there is one */

static char scr[TROWS][TCOLS + 1];
static uint32_t crow, ccol, esc_state, esc_arg;
static char inbuf[128];
static uint32_t inlen;
static int shift, ctrl, running, finished;

static volatile uint8_t ring[RING];
static volatile uint32_t rhead, rtail;
static volatile uint32_t rd_done;
static fnd_handle out_r, in_w, child;
static uint32_t rstack[1024] __attribute__((aligned(8)));

/* ---- the text screen ---- */

static void clear_row(uint32_t r) {
    for (uint32_t i = 0; i < TCOLS; ++i) scr[r][i] = ' ';
    scr[r][TCOLS] = 0;
}

static void clear_screen(void) {
    for (uint32_t r = 0; r < TROWS; ++r) clear_row(r);
    crow = ccol = 0;
}

static void newline(void) {
    ccol = 0;
    if (crow + 1 < TROWS) {
        ++crow;
    } else {
        for (uint32_t r = 0; r + 1 < TROWS; ++r)
            for (uint32_t i = 0; i <= TCOLS; ++i) scr[r][i] = scr[r + 1][i];
    }
    clear_row(crow);
}

static void put(char c) {
    if (esc_state == 1) {
        esc_state = c == '[' ? 2u : 0u;
        esc_arg = 0;
        return;
    }
    if (esc_state == 2) {
        if (c >= '0' && c <= '9') {
            esc_arg = esc_arg * 10u + (uint32_t)(c - '0');
        } else if (c >= 0x40 && c <= 0x7E) {
            esc_state = 0;
            if (c == 'J' && esc_arg >= 2u) clear_screen();
            else if (c == 'H') crow = ccol = 0;
        }
        return;
    }
    if (c == 27) esc_state = 1;
    else if (c == '\n') newline();
    else if (c == '\r') ccol = 0;
    else if (c == '\b') { if (ccol) --ccol; }
    else if (c == '\t') { do put(' '); while (ccol % 8u); }
    else if (c >= 32 && c < 127) {
        if (ccol == TCOLS) newline();
        scr[crow][ccol++] = c;
    } else if ((uint8_t)c >= 0x80) {
        if (((uint8_t)c & 0xC0u) != 0x80u) put('?'); /* one mark per UTF-8 sequence */
    }
}

static void put_str(const char *s) {
    while (*s) put(*s++);
}

static void prompt(void) {
    char cwd[64];
    uint32_t len = 0;
    if (fnd_cwd_get(cwd, sizeof cwd, &len) != FND_OK) cwd[0] = 0;
    if (ccol) put('\n');
    put_str(cwd);
    put_str("> ");
    inlen = 0;
}

/* ---- the window ---- */

static void ui(void) {
    gui_begin(&ctx, &in);
    gui_layout(&ctx, 4, 2, GUI_VERTICAL);
    gui_set_spacing(&ctx, 0);
    for (uint32_t r = 0; r < TROWS; ++r) {
        char id[4] = {(char)('a' + r), 0, 0, 0}, line[TCOLS + 2];
        uint32_t n = TCOLS;
        while (n && scr[r][n - 1] == ' ') --n;
        for (uint32_t i = 0; i < n; ++i) line[i] = scr[r][i];
        if (r == crow && !finished) {
            while (n < ccol) line[n++] = ' ';
            if (n == ccol) line[n++] = '_';
        }
        if (!n) line[n++] = ' ';
        line[n] = 0;
        gui_push_id(&ctx, id);
        if (ctx.ttf) {
            /* A proportional font: every word starts at its character column, so columns still line up. */
            int32_t cell = ctx.adv['0'] ? ctx.adv['0'] : 8, col = 0, endx = 0;
            for (uint32_t i = 0; line[i];) {
                if (line[i] == ' ') { ++i; ++col; continue; }
                char word[TCOLS + 2];
                uint32_t k = 0;
                int32_t start = col;
                while (line[i] && line[i] != ' ') { word[k++] = line[i++]; ++col; }
                word[k] = 0;
                int32_t x = 4 + start * cell;
                if (x < endx) x = endx;
                char wid[4] = {(char)('a' + (start & 15)), (char)('a' + (start >> 4)), 0, 0};
                gui_layout(&ctx, x, MARGIN_Y + (int32_t)r * ctx.line_h, GUI_HORIZONTAL);
                gui_push_id(&ctx, wid);
                gui_label(&ctx, word);
                gui_pop_id(&ctx);
                endx = x + gui_text_width_c(&ctx, word) + ctx.adv[' '];
            }
        } else {
            gui_label(&ctx, line);
        }
        gui_pop_id(&ctx);
    }
    gui_end(&ctx);
}

static void frame(void) {
    gui_request_frame(&ctx);
    ui();
    gui_rect d[GUI_MAX_DAMAGE];
    uint32_t n = gui_damage(&ctx, d, GUI_MAX_DAMAGE);
    for (uint32_t i = 0; i < n; ++i) guis_present(g, win, &ctx, &d[i]);
}

/* ---- running programs ---- */

/* A pty pair (doc/spec_Foundation_API.md §9.10): the master is ours, the slave goes to the program. */
static int pty_pair(fnd_handle *master, fnd_handle *slave) {
    fnd_handle m;
    fnd_msg rep;
    if (fnd_file_open("/dev/ptmx", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &m) != FND_OK) return 0;
    uint32_t size[4] = {TCOLS, TROWS, 0, 0};
    char path[16] = "/dev/pty0";
    if (fnd_call(m, FND_PTY_SET_SIZE, size, 0, 0, 0, 0, 0) != FND_OK ||
        fnd_call(m, FND_PTY_GET_INFO, 0, 0, 0, 0, 0, &rep) != FND_OK || rep.a0 > 9u) {
        fnd_close(m);
        return 0;
    }
    path[8] = (char)('0' + rep.a0);
    if (fnd_file_open(path, FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, slave) != FND_OK) {
        fnd_close(m);
        return 0;
    }
    *master = m;
    return 1;
}

static void reader(void) {
    uint8_t buf[256];
    for (;;) {
        uint32_t got = 0;
        if (fnd_read(out_r, buf, sizeof buf, &got) != FND_OK || got == 0) break;
        for (uint32_t i = 0; i < got; ++i) {
            while (((rhead + 1u) % RING) == rtail) fnd_sys_sleep(1);
            ring[rhead] = buf[i];
            rhead = (rhead + 1u) % RING;
        }
    }
    rd_done = 1;
    fnd_sys_thread_exit(0);
}

static uint32_t drain(void) {
    uint32_t n = 0;
    while (rtail != rhead) {
        put((char)ring[rtail]);
        rtail = (rtail + 1u) % RING;
        ++n;
    }
    return n;
}

static int has_wax(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n >= 4 && s[n - 4] == '.' && s[n - 3] == 'w' && s[n - 2] == 'a' && s[n - 1] == 'x';
}

static void run_program(uint32_t argc, char **argv) {
    static char path[96];
    uint32_t n = 0;
    const char *name = argv[0];
    int slash = 0;
    for (const char *p = name; *p; ++p) slash |= *p == '/';
    if (!slash) {
        const char *pre = "/bin/";
        while (*pre) path[n++] = *pre++;
    }
    for (const char *p = name; *p && n < 90; ++p) path[n++] = *p;
    if (!has_wax(path)) {
        const char *suf = ".wax";
        while (*suf) path[n++] = *suf++;
    }
    path[n] = 0;
    fnd_stat_t st;
    if (fnd_path_stat(path, &st) != FND_OK || st.type != FND_TYPE_FILE) {
        put_str(name);
        put_str(": not found\n");
        return;
    }
    fnd_handle master, slave;
    if (!pty_pair(&master, &slave)) {
        put_str("no pty\n");
        return;
    }
    /* The slave is the program's input, output and console; our copy closes so that its exit is EOF. */
    fnd_exec_t ex = {argc, (const char *const *)argv, 0, slave, slave, slave, FND_EXEC_CONSOLE_STDIN, 0};
    fnd_handle proc;
    fnd_status status = fnd_proc_exec(path, &ex, &proc);
    fnd_close(slave);
    if (status != FND_OK) {
        put_str(name);
        put_str(": ");
        put_str(fnd_strerror(status));
        put('\n');
        fnd_close(master);
        return;
    }
    out_r = in_w = master;
    child = proc;
    rd_done = 0;
    rhead = rtail = 0;
    running = 1;
    fnd_sys_thread_create(reader, &rstack[1024] - 2, 0);
}

static void finish_program(void) {
    int32_t code = 0;
    drain();
    fnd_proc_wait(child, &code);
    fnd_close(out_r);
    running = 0;
    if (code != 0) put_str("[exit status nonzero]\n");
    prompt();
}

static void run_line(void) {
    static char line[128];
    char *argv[MAX_ARGS];
    uint32_t argc = 0, n = 0;
    for (uint32_t i = 0; i < inlen; ++i) line[i] = inbuf[i];
    line[inlen] = 0;
    for (char *p = line; *p;) {
        while (*p == ' ') ++p;
        if (!*p || argc == MAX_ARGS) break;
        if (*p == '"') {
            argv[argc++] = ++p;
            while (*p && *p != '"') ++p;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ') ++p;
        }
        if (*p) *p++ = 0;
    }
    (void)n;
    if (!argc) {
        prompt();
        return;
    }
    const char *c = argv[0];
    if (c[0] == 'c' && c[1] == 'd' && !c[2]) {
        fnd_status st = fnd_cwd_set(argc > 1 ? argv[1] : "/");
        if (st != FND_OK) {
            put_str("cd: ");
            put_str(fnd_strerror(st));
            put('\n');
        }
    } else if (c[0] == 'c' && c[1] == 'l' && c[2] == 'e' && c[3] == 'a' && c[4] == 'r' && !c[5]) {
        clear_screen();
    } else if (c[0] == 'e' && c[1] == 'x' && c[2] == 'i' && c[3] == 't' && !c[4]) {
        finished = 1;
        return;
    } else if (c[0] == 'h' && c[1] == 'e' && c[2] == 'l' && c[3] == 'p' && !c[4]) {
        put_str("built-ins: cd clear exit help; programs: /bin/<name>.wax\nCtrl+C stops a running program\n");
    } else {
        run_program(argc, argv);
        if (running) return; /* the prompt comes back when it ends */
    }
    prompt();
}

/* ---- keys (US layout) ---- */

static char key_char(uint32_t u) {
    static const char plain[] = "-=[]\\#;'`,./", shifted[] = "_+{}|~:\"~<>?", digits[] = "!@#$%^&*()";
    if (u >= 0x04 && u <= 0x1D) return (char)((shift ? 'A' : 'a') + (u - 4));
    if (u >= 0x1E && u <= 0x27) return shift ? digits[u - 0x1E] : (u == 0x27 ? '0' : (char)('1' + (u - 0x1E)));
    if (u >= 0x2D && u <= 0x38) return shift ? shifted[u - 0x2D] : plain[u - 0x2D];
    if (u == 0x2C) return ' ';
    return 0;
}

static void on_key(uint32_t u) {
    if (u == 0xE1 || u == 0xE5) { shift = 1; return; }
    if (u == 0xE0 || u == 0xE4) { ctrl = 1; return; }
    if (ctrl && u == 0x06) { /* Ctrl+C */
        if (running) {
            fnd_proc_kill(child);
            put_str("^C\n");
        }
        return;
    }
    if (running) { /* the program's terminal edits and echoes: send the keys as a terminal would */
        static const char arrows[4] = {'C', 'D', 'B', 'A'}; /* usage 0x4F..0x52: right left down up */
        char text[4];
        uint32_t n = 0, put_n;
        if (u == 0x28) text[n++] = '\r';
        else if (u == 0x2A) text[n++] = 0x7F;
        else if (u == 0x2B) text[n++] = '\t';
        else if (u == 0x29) text[n++] = 27;
        else if (u >= 0x4F && u <= 0x52) { text[n++] = 27; text[n++] = '['; text[n++] = arrows[u - 0x4F]; }
        else {
            char c = key_char(u);
            if (c && ctrl && ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) c = (char)((c | 0x20) - 'a' + 1);
            if (c) text[n++] = c;
        }
        if (n) fnd_write(in_w, text, n, &put_n);
        return;
    }
    if (u == 0x28) { /* Enter */
        put('\n');
        run_line();
        return;
    }
    if (u == 0x2A) { /* Backspace */
        if (inlen) {
            --inlen;
            if (ccol) scr[crow][--ccol] = ' ';
        }
        return;
    }
    char c = key_char(u);
    if (c && inlen < sizeof inbuf - 2) {
        inbuf[inlen++] = c;
        put(c);
    }
}

static int32_t terminal_main(uint32_t argc) {
    (void)argc;
    if (guis_connect(&g) != FND_OK) return cmd_report("terminal", "gui", FND_E_NOT_FOUND);
    gui_theme theme = {GUIS_PAL_BLACK, GUIS_PAL_FACE, GUIS_PAL_WHITE, GUIS_PAL_SHADOW, GUIS_PAL_HOT, GUIS_PAL_PRESS,
                       GUIS_PAL_TITLE, 0};
    gui_init(&ctx, WIN_W, WIN_H, &theme, 0);
    guis_use_font(g, &ctx, GUIS_FONT_UI);
    if (ctx.ttf) {
        win_h = 2 * MARGIN_Y + TROWS * ctx.line_h;
        gui_init(&ctx, WIN_W, win_h, &theme, 0);
        guis_use_font(g, &ctx, GUIS_FONT_UI);
    }
    if (guis_create(g, 60, 40, WIN_W, win_h, "Terminal", &win) != FND_OK)
        return cmd_report("terminal", "gui", FND_E_NO_MEDIA);
    clear_screen();
    put_str("Foundation terminal. Type help.\n");
    prompt();
    ui();
    gui_rect all = {0, 0, WIN_W, win_h};
    guis_present(g, win, &ctx, &all);
    while (!finished) {
        guis_event ev;
        fnd_status st = guis_next_event(g, running ? 0u : FND_FOREVER, &ev);
        int dirty = 0;
        if (st == FND_E_WOULD_BLOCK) {
            dirty = drain() != 0;
            if (running && rd_done && rtail == rhead) {
                finish_program();
                dirty = 1;
            } else if (!dirty) {
                fnd_sys_sleep(1);
            }
        } else if (st != FND_OK || ev.type == GUIS_EV_CLOSE) {
            break;
        } else if (ev.type == GUIS_EV_KEY_DOWN) {
            on_key(ev.a);
            dirty = 1;
        } else if (ev.type == GUIS_EV_KEY_UP) {
            if (ev.a == 0xE1 || ev.a == 0xE5) shift = 0;
            if (ev.a == 0xE0 || ev.a == 0xE4) ctrl = 0;
        }
        if (dirty) frame();
    }
    if (running) fnd_proc_kill(child);
    guis_destroy(g, win);
    return 0;
}

CMD_MAIN(terminal_main)
