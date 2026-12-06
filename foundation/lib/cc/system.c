#include <foundation/fnd.h>
#include <stdio.h>
#include <string.h>

#include "cc_system.h"

int cc_run(const char *path, char **argv, int argc) {
    fnd_exec_t exec;
    memset(&exec, 0, sizeof exec);
    exec.argc = argc;
    exec.argv = (const char *const *)argv;
    fnd_handle child;
    fflush(0);
    fnd_status status = fnd_proc_exec(path, &exec, &child);
    if (status != FND_OK) {
        fprintf(stderr, "cc: cannot run %s: %s\n", path, fnd_strerror(status));
        return 127;
    }
    int32_t code = 127;
    status = fnd_proc_wait(child, &code);
    fnd_close(child);
    if (status != FND_OK) {
        fprintf(stderr, "cc: waiting for %s: %s\n", path, fnd_strerror(status));
        return 127;
    }
    return code;
}
