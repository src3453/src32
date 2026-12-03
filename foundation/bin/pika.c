/* pika [SCRIPT] (doc/spec_Foundation_pikapython.md).
 * Without an argument the REPL runs on the inherited console; with a path
 * the file is read through the inherited fs session and executed. */
#include "cmd.h"
#include <foundation/libpika.h>

static int32_t pika(uint32_t argc) {
    if (argc > 2)
        return cmd_usage("pika [SCRIPT]");
    if (argc == 2) {
        int32_t result = pika_run_file(fnd_argv(1));
        if (result < 0)
            return cmd_report("pika", fnd_argv(1), result);
        return 0;
    }
    int32_t result = pika_shell();
    if (result < 0)
        return cmd_report("pika", 0, result);
    return 0;
}

CMD_MAIN(pika)
