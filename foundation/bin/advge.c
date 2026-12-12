/* advge [-c] [-n] GAME: plays an advge novel game (doc/spec_Foundation_advge.md) full screen.
 * GAME is a script (.adv) or a directory holding main.adv; images and saves are next to it.
 * -c only compiles the script and reports its errors; -n starts the game without the title menu. */
#include <foundation/libadvge.h>

#include "cmd.h"

static void report(const char *path, const adv_error *err) {
    cmd_err("advge: ");
    cmd_err(path);
    if (err->line > 0) {
        char num[12];
        uint32_t n = 0, v = (uint32_t)err->line;
        char t[12];
        do t[n++] = (char)('0' + v % 10u); while ((v /= 10u) != 0);
        uint32_t k = 0;
        num[k++] = ':';
        while (n) num[k++] = t[--n];
        num[k] = 0;
        cmd_err(num);
    }
    cmd_err(": ");
    cmd_err(err->message);
    cmd_err("\n");
}

static int32_t advge_main(uint32_t argc) {
    int32_t check = 0;
    uint32_t flags = 0, i = 1;
    for (; i < argc; i++) {
        const char *a = fnd_argv(i);
        if (a[0] != '-') break;
        if (a[1] == 'c' && !a[2]) check = 1;
        else if (a[1] == 'n' && !a[2]) flags |= ADV_PLAY_NO_TITLE;
        else return cmd_usage("advge [-c] [-n] game.adv|directory");
    }
    if (i + 1 != argc) return cmd_usage("advge [-c] [-n] game.adv|directory");
    const char *path = fnd_argv(i);
    adv_error err;
    void *game;
    fnd_status st = adv_load(path, &game, &err);
    if (st != FND_OK) {
        if (err.message[0]) report(path, &err);
        else cmd_report("advge", path, st);
        return st;
    }
    if (check) {
        int32_t labels = 0, stmts = adv_info(game, &labels);
        cmd_out("ok: ");
        cmd_out_dec(stmts, 0);
        cmd_out(" statements, ");
        cmd_out_dec(labels, 0);
        cmd_out(" labels\n");
        adv_free(game);
        return 0;
    }
    st = adv_play(game, flags, &err);
    adv_free(game);
    if (st != FND_OK) {
        report(path, &err);
        return st;
    }
    return 0;
}

CMD_MAIN(advge_main)
