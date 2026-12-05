/* The WAX v4 guest test program: "t4" checks and returns, "t4 exit" leaves
 * through fnd_exit, "t4 text" and "t4 data" fault. */
#include <foundation/fnd.h>
#include <foundation/sys.h>
#define T4_WEAK __attribute__((weak))
#include "t4.h"

static int failures;

static void say_number(const char *what, int n) {
    char text[16];
    int i = 14;
    text[15] = 0;
    text[14] = '\n';
    do
        text[--i] = (char)('0' + n % 10);
    while (n /= 10);
    fnd_con_write(what);
    fnd_con_write(text + i);
}

#define CHECK(x)                          \
    do {                                  \
        if (!(x)) {                       \
            ++failures;                   \
            say_number("FAIL ", __LINE__); \
        }                                 \
    } while (0)

static int local = 3;
static int plus_local(int x) { return x + local; }
static t4_unary callbacks[] = {plus_local};
static int *const imported = &t4_counter; /* an imported address in DATA */

static volatile int thread_result;
static uint32_t thread_stack[512] __attribute__((aligned(8)));
static void thread(uint32_t arg) {
    thread_result = t4_apply(callbacks[0], (int)arg) + d1();
}

__attribute__((constructor)) static void start(void) { t4_trace('a'); }
__attribute__((destructor)) static void stop(void) { fnd_con_write("fini app\n"); }

int main(void) {
    fnd_init();
    const char *mode = fnd_argc() > 1u ? fnd_argv(1) : "";
    if (mode[0] == 't') { /* write into TEXT */
        volatile uint32_t *code = (volatile uint32_t *)(uintptr_t)*(const uint32_t *)(uintptr_t)&main;
        *code = 0;
        return 99;
    }
    if (mode[0] == 'd') { /* run DATA */
        static uint32_t instructions[4], descriptor[2];
        descriptor[0] = (uint32_t)(uintptr_t)instructions;
        ((void (*)(void))(uintptr_t)descriptor)();
        return 99;
    }

    CHECK(t4_log()[0] == 'l' && t4_log()[1] == 'a' && !t4_log()[2]); /* library first */
    CHECK(t4_sum() == 85);
    CHECK(*imported == 5 && imported == &t4_counter && *t4_pointer == 40);
    t4_counter = 6;
    CHECK(t4_sum() == 86);
    CHECK(t4_name(0)[0] == 'a' && t4_name(1)[0] == 'b');
    CHECK(t4_get()(21) == 42 && t4_get() == t4_get());
    CHECK(t4_self() == t4_sum && t4_self()() == 86);
    CHECK(t4_apply(callbacks[0], 1) == 10);       /* back into this module */
    CHECK(t4_apply(t4_get(), 4) == 14);           /* and into the library's own */
    CHECK(callbacks[0] == plus_local && local == 3);
    CHECK(t4_var(2, 10, 20, 0x500000000LL, "A") == 30 + 5 + 'A');
    CHECK(t4_narrow(-1, 255, -300, 65535) == -1 + 255 - 300 + 65535);
    CHECK(t4_wide(0x100000000LL, 5.0) == 0x100000005LL);
    CHECK(t4_float(1.5f, 4.0f) == 6.0f);
    CHECK(d1() == 10 && d2() == 20 && d3() == 30 && d4() == 40 && d4() == 41);
    int sum = 0;
    for (int i = 0; i < 6000; ++i)
        sum += t4_blob[i];
    CHECK(sum == 3000 * 7 + 2999 * 9 + 1);
    CHECK(t4_here && t4_here() == 77);
    CHECK(!t4_gone);
    CHECK(fnd_sys_thread_create(thread, thread_stack + 510, 4u) > 0);
    for (int i = 0; i < 200 && !thread_result; ++i)
        fnd_sys_sleep(1);
    CHECK(thread_result == 4 + 3 + 6 + 11);
    say_number("failures ", failures);
    if (mode[0] == 'e')
        fnd_exit(7);
    return failures;
}
