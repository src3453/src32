#ifndef LINUX_GL_SHIM_CMD_H
#define LINUX_GL_SHIM_CMD_H
/* What foundation/bin/gldemo.c takes from the Foundation command library,
 * for Linux: output goes to stdout/stderr, there is no console to poll. */
#include <foundation/fnd.h>
#include <stdio.h>
#include <unistd.h>

typedef struct { uint32_t code, ch, mods; } fnd_key_t;
#define FND_KEY_ESC 1u
#define FND_KEY_CHAR 2u
#define FND_END 1
#define fnd_con_pollkey(k) ((void)(k), FND_END)
#define fnd_sys_sleep(t) usleep((t) * 16000)

extern int gl_argc;
extern char **gl_argv;
static inline const char *fnd_argv(uint32_t i) { return gl_argv[i]; }
static inline void cmd_out(const char *s) { fputs(s, stdout); fflush(stdout); }
static inline int32_t cmd_report(const char *command, const char *target, int32_t code) {
	fprintf(stderr, "%s: %s: error %d\n", command, target, (int)code);
	return code;
}
static inline int32_t cmd_usage(const char *text) { fprintf(stderr, "usage: %s", text); return FND_E_BAD_ARG; }
#define CMD_MAIN(body) \
	int gl_argc; char **gl_argv; \
	int main(int argc, char **argv) { gl_argc = argc; gl_argv = argv; return body((uint32_t)argc) != FND_OK; }
#endif
