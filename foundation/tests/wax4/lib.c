/* WAL t4a: static pointers, callbacks, every kind of argument, INIT/FINI. */
#include <foundation/fnd.h>
#include "t4.h"

int t4_counter = 5;
static int hidden = 40;
static int *const table[] = {&t4_counter, &hidden};
static const char *const names[] = {"alpha", "beta"};
int *t4_pointer = &hidden;
/* Long runs, so both codecs shrink the DATA segment. */
char t4_blob[6000] = {[0 ... 2999] = 7, [3000 ... 5998] = 9, [5999] = 1};
static char trace[16];
static uint32_t traced;

void t4_trace(char c) {
    if (traced < sizeof trace - 1u)
        trace[traced++] = c;
}
const char *t4_log(void) { return trace; }

__attribute__((constructor)) static void start(void) { t4_trace('l'); }
__attribute__((destructor)) static void stop(void) { fnd_con_write("fini lib\n"); }

int t4_sum(void) { return *table[0] + *table[1] + *t4_pointer; }
const char *t4_name(int i) { return names[i]; }
static int twice(int x) { return 2 * x; }
t4_unary t4_get(void) { return twice; }
int (*t4_self(void))(void) { return t4_sum; }
int t4_apply(t4_unary f, int x) { return f(x) + t4_counter; }

int t4_var(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int sum = 0;
    for (int i = 0; i < n; ++i)
        sum += va_arg(ap, int);
    long long wide = va_arg(ap, long long);
    const char *text = va_arg(ap, const char *);
    va_end(ap);
    return sum + (int)(wide >> 32) + text[0];
}

int t4_narrow(signed char a, unsigned char b, short c, unsigned short d) { return a + b + c + d; }
long long t4_wide(long long x, double y) { return x + (long long)y; }
float t4_float(float x, float y) { return x * y; }
int t4_here(void) { return 77; }
#ifdef T4_WITH_GONE
int t4_gone(void) { return 88; }
#endif
