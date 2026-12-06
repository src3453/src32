/* A file manager window for the desktop: the current directory as a list of buttons (directories
 * first), Up, Prev/Next pages, a click on a directory enters it, a click on a .wax program starts it. */
#include <foundation/guisrv.h>

#include "cmd.h"

#define WIN_W 292
#define WIN_H 330
#define MAX_ENTRIES 128
#define NAME_W 28
#define MAX_PROCS 8

struct entry {
    char name[NAME_W + 1];
    uint32_t type, size;
};

static gui_ctx ctx;
static gui_input in;
static struct entry entries[MAX_ENTRIES];
static uint32_t count, page;
static char cwd[256];
static fnd_handle procs[MAX_PROCS];
static uint32_t nprocs;
static int go_up, go_prev, go_next, go_enter = -1;
static char note[40];

static int is_dir(const struct entry *e) { return e->type == FND_TYPE_DIR; }

static int before(const struct entry *a, const struct entry *b) {
    if (is_dir(a) != is_dir(b)) return is_dir(a);
    for (uint32_t i = 0;; ++i) {
        char x = a->name[i], y = b->name[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return x < y;
        if (!x) return 0;
    }
}

static void load(void) {
    fnd_handle d;
    count = page = 0;
    note[0] = 0;
    if (fnd_dir_open(cwd, &d) != FND_OK) {
        const char *m = "cannot read";
        for (uint32_t i = 0; (note[i] = m[i]) != 0; ++i) {}
        return;
    }
    static fnd_dirent_t ent;
    while (count < MAX_ENTRIES && fnd_dir_next(d, &ent) == FND_OK) {
        struct entry *e = &entries[count];
        uint32_t n = 0;
        while (n < NAME_W && ent.name[n]) { e->name[n] = ent.name[n]; ++n; }
        e->name[n] = 0;
        e->type = ent.stat.type;
        e->size = ent.stat.size_lo;
        ++count;
    }
    fnd_close(d);
    for (uint32_t i = 1; i < count; ++i) { /* insertion sort */
        struct entry t = entries[i];
        uint32_t j = i;
        while (j > 0 && before(&t, &entries[j - 1])) { entries[j] = entries[j - 1]; --j; }
        entries[j] = t;
    }
}

static uint32_t len(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static void enter(const char *name) {
    uint32_t n = len(cwd);
    if (n > 1) cwd[n++] = '/';
    for (uint32_t i = 0; name[i] && n < sizeof cwd - 1; ++i) cwd[n++] = name[i];
    cwd[n] = 0;
    load();
}

static void up(void) {
    uint32_t n = len(cwd);
    while (n > 1 && cwd[n - 1] != '/') --n;
    if (n > 1) --n;
    cwd[n] = 0;
    if (n == 0) { cwd[0] = '/'; cwd[1] = 0; }
    load();
}

static int has_wax(const char *s) {
    uint32_t n = len(s);
    return n >= 4 && s[n - 4] == '.' && s[n - 3] == 'w' && s[n - 2] == 'a' && s[n - 1] == 'x';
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

static void launch(const char *name) {
    static char path[300];
    uint32_t n = len(cwd);
    for (uint32_t i = 0; i < n; ++i) path[i] = cwd[i];
    if (n > 1) path[n++] = '/';
    for (uint32_t i = 0; name[i]; ++i) path[n++] = name[i];
    path[n] = 0;
    const char *argv[1] = {path};
    fnd_exec_t ex = {1u, argv, "/", 0, 0, 0, 0, 0};
    fnd_handle p;
    reap();
    if (fnd_proc_exec(path, &ex, &p) == FND_OK && nprocs < MAX_PROCS) procs[nprocs++] = p;
}

static void size_text(char *out, uint32_t v) {
    char t[11];
    uint32_t n = 0, k = 0;
    do t[n++] = (char)('0' + v % 10u); while ((v /= 10u) != 0);
    while (n) out[k++] = t[--n];
    out[k] = 0;
}

/* Entries per page: the rows between the path label and the bottom row of buttons. */
static uint32_t page_size(void) {
    return (uint32_t)((WIN_H - 32 - 6 - (ctx.line_h + 2) - 4) / (ctx.line_h + 10));
}

static void ui(void) {
    gui_begin(&ctx, &in);
    if (ctx.ttf) gui_set_button_style(&ctx, NAME_W * 8 + 16, 1); /* rows as wide as a name padded to NAME_W cells */
    gui_layout(&ctx, 8, 6, GUI_VERTICAL);
    gui_set_spacing(&ctx, 2);
    gui_label(&ctx, note[0] ? note : cwd);
    uint32_t first = page * page_size();
    for (uint32_t i = first; i < count && i < first + page_size(); ++i) {
        char label[NAME_W + 2];
        uint32_t n = 0;
        while (entries[i].name[n]) { label[n] = entries[i].name[n]; ++n; }
        if (is_dir(&entries[i])) label[n++] = '/';
        label[n] = 0;
        if (gui_button(&ctx, label)) go_enter = (int)i;
    }
    gui_layout(&ctx, 8, WIN_H - 32, GUI_HORIZONTAL);
    if (ctx.ttf) gui_set_button_style(&ctx, 0, 0); /* Up/Prev/Next fit their text, not a whole row */
    if (gui_button(&ctx, " Up ")) go_up = 1;
    if (gui_button(&ctx, " Prev ")) go_prev = 1;
    if (gui_button(&ctx, " Next ")) go_next = 1;
    char pg[24];
    uint32_t n = 0, total = count ? (count + page_size() - 1) / page_size() : 1;
    char a[12], b[12];
    size_text(a, page + 1);
    size_text(b, total);
    for (uint32_t i = 0; a[i]; ++i) pg[n++] = a[i];
    pg[n++] = '/';
    for (uint32_t i = 0; b[i]; ++i) pg[n++] = b[i];
    pg[n] = 0;
    gui_label(&ctx, pg);
    gui_end(&ctx);
}

static int32_t files_main(uint32_t argc) {
    fnd_handle g;
    uint32_t id;
    cwd[0] = '/';
    if (argc > 1 && fnd_argv(1)[0] == '/') {
        const char *a = fnd_argv(1);
        uint32_t i = 0;
        while (a[i] && i < sizeof cwd - 1) { cwd[i] = a[i]; ++i; }
        cwd[i] = 0;
    }
    if (guis_connect(&g) != FND_OK) return cmd_report("files", "gui", FND_E_NOT_FOUND);
    const gui_theme theme = GUIS_THEME_DEFAULT;
    gui_init(&ctx, WIN_W, WIN_H, &theme, 0);
    guis_use_font(g, &ctx, GUIS_FONT_UI);
    gui_set_button_style(&ctx, NAME_W * 8 + 16, 1); /* every row as wide as a name padded to NAME_W cells */
    if (guis_create(g, 120, 90, WIN_W, WIN_H, "Files", &id) != FND_OK) return cmd_report("files", "gui", FND_E_NO_MEDIA);
    load();
    ui();
    gui_rect all = {0, 0, WIN_W, WIN_H};
    guis_present(g, id, &ctx, &all);
    for (;;) {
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
        int changed = 0;
        if (go_up) { up(); changed = 1; }
        if (go_prev && page) { --page; changed = 1; }
        if (go_next && (page + 1) * page_size() < count) { ++page; changed = 1; }
        if (go_enter >= 0) {
            if (is_dir(&entries[go_enter])) { char name[NAME_W + 1]; for (uint32_t i = 0; (name[i] = entries[go_enter].name[i]) != 0; ++i) {} enter(name); changed = 1; }
            else if (has_wax(entries[go_enter].name)) launch(entries[go_enter].name);
        }
        go_up = go_prev = go_next = 0;
        go_enter = -1;
        if (changed) {
            gui_invalidate(&ctx);
            ui();
            guis_present(g, id, &ctx, &all);
        }
    }
    guis_destroy(g, id);
    return 0;
}

CMD_MAIN(files_main)
