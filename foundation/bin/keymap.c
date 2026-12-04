/* keymap [en_US|ja_JP]: shows or selects the console keyboard layout. */
#include "cmd.h"

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static const char *const names[FND_KBD_LAYOUTS] = {"en_US", "ja_JP"};

static int32_t keymap(uint32_t argc) {
    if (argc > 2)
        return cmd_usage("keymap [en_US|ja_JP]");
    uint32_t selected = 0;
    if (argc == 2) {
        const char *arg = fnd_argv(1);
        while (selected < FND_KBD_LAYOUTS && !equal(arg, names[selected]))
            ++selected;
        if (selected == FND_KBD_LAYOUTS)
            return cmd_usage("keymap [en_US|ja_JP]");
    }
    fnd_handle console = fnd_console();
    if (!console)
        return cmd_report("keymap", 0, FND_E_BAD_HANDLE);
    uint32_t args[4] = {selected, 0, 0, 0};
    fnd_msg reply;
    fnd_status status = fnd_call(console, argc == 2 ? FND_CON_SET_LAYOUT : FND_CON_GET_LAYOUT,
                                 args, 0, 0, 0, 0, &reply);
    if (status != FND_OK)
        return cmd_report("keymap", 0, status);
    if (argc == 1) {
        if (reply.a0 >= FND_KBD_LAYOUTS)
            return cmd_report("keymap", 0, FND_E_UNSUPPORTED);
        cmd_out(names[reply.a0]);
        cmd_out("\n");
    }
    return FND_OK;
}

CMD_MAIN(keymap)
