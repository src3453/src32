/* Process start: sets libfnd and stdio up and calls main with the arguments of
 * the process. crt0.a jumps to __cc_start in programs built by cc. */
#include <foundation/fnd.h>
#include <stdlib.h>

void __cc_stdio_init(void);

#ifdef CC_FOUNDATION
/* cc itself is a WAX v4 built by llvm-src32, whose startup calls main(void);
 * its main is compiled as cc_main. */
int cc_main(int argc, char **argv);
#define PROGRAM_MAIN cc_main
#else
int main(int argc, char **argv);
#define PROGRAM_MAIN main
#endif

static void start(void) {
    fnd_init();
    __cc_stdio_init();
    int argc = fnd_argc();
    char **argv = malloc((argc + 1) * sizeof *argv);
    if (!argv)
        fnd_exit(FND_E_NO_MEMORY);
    for (int i = 0; i < argc; ++i)
        argv[i] = (char *)fnd_argv(i);
    argv[argc] = 0;
    exit(PROGRAM_MAIN(argc, argv));
}

#ifdef CC_FOUNDATION
#undef main
int main(void) {
    start();
    return 0;
}
#else
void __cc_start(void) { start(); }
#endif
