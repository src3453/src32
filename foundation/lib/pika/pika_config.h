#ifndef FOUNDATION_LIB_PIKA_CONFIG_H
#define FOUNDATION_LIB_PIKA_CONFIG_H

/* PikaPython 1.14 on Foundation (doc/spec_Foundation_pikapython.md).
 *
 * The core is compiled into the WAL "pika" 1.0. The shell's line editor and
 * the VM are kept; the host-only pieces (signal handlers, threads, the
 * built-in file compiler) are not used. The HAL in pika_hal.c overrides every
 * pika_platform_* function that would otherwise reach a host libc. */

/* The SRC32 backend has no weak symbols: the fork in pika_platform.c is
 * compiled as ordinary definitions, and every hook it needs is explicit. */
#define PIKA_WEAK

#define PIKA_OPTIMIZE PIKA_OPTIMIZE_SIZE
#define PIKA_SYNTAX_LEVEL PIKA_SYNTAX_LEVEL_MAXIMAL

/* The Foundation line editor needs room for a realistic REPL line and for
 * the parser's copy of a method type list. */
#define PIKA_LINE_BUFF_SIZE 256
#define PIKA_STACK_BUFF_SIZE 1024
#define PIKA_SPRINTF_BUFF_SIZE 256
#define PIKA_ARG_NUM_MAX 16

/* No FPU: pika_float is binary32 and the toolchain links SoftFloat. */
#define PIKA_FLOAT_TYPE_DOUBLE 0

/* Keep the feature set the generated binding in api/ was produced for, minus
 * the pieces that need a host libc or a second process:
 *  - the completion dictionary is an array of pointers (not representable in
 *    a WAL data block), so the filter stays off;
 *  - events need the thread/timer layer;
 *  - exec needs the source compiler, which pulls in host FILE APIs. */
#define PIKA_SHELL_FILTER_ENABLE 0
#define PIKA_SHELL_HISTORY_ENABLE 0
#define PIKA_TAB_ENABLE 0
#define PIKA_EVENT_ENABLE 0
#define PIKA_EXEC_ENABLE 0
#define PIKA_POOL_ENABLE 0
#define PIKA_ASSERT_ENABLE 0
#define PIKA_METHOD_CACHE_ENABLE 0
#define PIKA_ARG_CACHE_ENABLE 0
#define PIKA_STRING_UTF8_ENABLE 0
#define PIKA_STD_DEVICE_UNIX_TIME_ENABLE 0
#define PIKA_FILEIO_ENABLE 1

#endif
