/* What /bin/cc needs from Foundation besides stdio (tools/chibicc/main.c). */
#ifndef CC_SYSTEM_H
#define CC_SYSTEM_H

/* The self-host SDK in the system image (foundation/lib/cc/sdk). */
#define CC_SDK "/usr/sdk"

/* Runs the program at path with argv and waits; returns its exit code, or 127
 * when it cannot be started. */
int cc_run(const char *path, char **argv, int argc);

#endif
