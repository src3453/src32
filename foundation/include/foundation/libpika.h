#ifndef FOUNDATION_LIBPIKA_H
#define FOUNDATION_LIBPIKA_H
#include <foundation/fnd.h>

/* libpika: the WAL "pika" 1.0 (/lib/pika.1.wal), PikaPython 1.14
 * (doc/spec_Foundation_pikapython.md).
 *
 * The caller must have called fnd_init (pkcl_start or CMD_MAIN does). pika_init
 * creates the interpreter root; pika_run runs source text; pika_run_file reads
 * a file through the inherited fs session; pika_shell runs the REPL on the
 * inherited console and restores line mode before returning.
 *
 * All functions return 0 on success and a negative FND_E_* (or a PikaPython
 * PIKA_RES value) on failure. */

int32_t pika_init(void);
void pika_deinit(void);
int32_t pika_run(const char *source);
int32_t pika_run_file(const char *path);
int32_t pika_shell(void);
/* Error from the most recent failure, 0 after a success. */
int32_t pika_last_error(void);
/* Copies "1.14.0" (without the NUL when cap is smaller) into out. Returns the
 * string length. */
int32_t pika_version(char *out, uint32_t cap);

#endif
