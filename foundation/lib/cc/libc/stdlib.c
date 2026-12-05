/* <stdlib.h> without the allocator and the floating point conversions. */
#include <ctype.h>
#include <errno.h>
#include <foundation/fnd.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int errno;

static void (*at_exit[8])(void);
static int at_exits;
void (*__cc_flush_streams)(void); /* set by stdio */

int atexit(void (*function)(void)) {
    if (at_exits == 8)
        return -1;
    at_exit[at_exits++] = function;
    return 0;
}

void exit(int status) {
    while (at_exits)
        at_exit[--at_exits]();
    if (__cc_flush_streams)
        __cc_flush_streams();
    fnd_exit(status);
}

void abort(void) {
    if (__cc_flush_streams)
        __cc_flush_streams();
    fnd_exit(134);
}

char *getenv(const char *name) {
    size_t n = strlen(name);
    for (uint32_t i = 0; i < fnd_envc(); ++i) {
        const char *e = fnd_env(i);
        if (!strncmp(e, name, n) && e[n] == '=')
            return (char *)e + n + 1;
    }
    return 0;
}

static int digit_value(int c) {
    if (isdigit(c))
        return c - '0';
    if (isalpha(c))
        return tolower(c) - 'a' + 10;
    return 99;
}

/* The magnitude, saturated; *negative reports a minus sign. */
static unsigned long long parse(const char *s, char **end, int base, unsigned long long limit, int *negative,
                                int *overflow) {
    const char *p = s;
    while (isspace((unsigned char)*p))
        ++p;
    *negative = *p == '-';
    if (*p == '+' || *p == '-')
        ++p;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') &&
        isxdigit((unsigned char)p[2]))
        p += 2, base = 16;
    else if (base == 0)
        base = p[0] == '0' ? 8 : 10;
    unsigned long long value = 0, cut = limit / base;
    const char *start = p;
    *overflow = 0;
    for (; digit_value((unsigned char)*p) < base; ++p) {
        unsigned d = digit_value((unsigned char)*p);
        if (value > cut || value * base > limit - d)
            *overflow = 1;
        else
            value = value * base + d;
    }
    if (end)
        *end = (char *)(p == start ? s : p);
    if (*overflow) {
        errno = EINVAL;
        value = limit;
    }
    return value;
}

unsigned long long strtoull(const char *s, char **end, int base) {
    int negative, overflow;
    unsigned long long v = parse(s, end, base, ULLONG_MAX, &negative, &overflow);
    return negative && !overflow ? 0 - v : v;
}

long long strtoll(const char *s, char **end, int base) {
    int negative, overflow;
    unsigned long long v = parse(s, end, base, ULLONG_MAX, &negative, &overflow);
    if (v > (unsigned long long)LLONG_MAX + negative) {
        errno = EINVAL;
        return negative ? LLONG_MIN : LLONG_MAX;
    }
    return negative ? (long long)(0 - v) : (long long)v;
}

unsigned long strtoul(const char *s, char **end, int base) {
    int negative, overflow;
    unsigned long v = parse(s, end, base, ULONG_MAX, &negative, &overflow);
    return negative && !overflow ? 0 - v : v;
}

long strtol(const char *s, char **end, int base) {
    long long v = strtoll(s, end, base);
    if (v > LONG_MAX || v < LONG_MIN) {
        errno = EINVAL;
        return v < 0 ? LONG_MIN : LONG_MAX;
    }
    return v;
}

int atoi(const char *s) { return strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }
long long atoll(const char *s) { return strtoll(s, 0, 10); }
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }
long long llabs(long long v) { return v < 0 ? -v : v; }

static unsigned seed = 1;
void srand(unsigned s) { seed = s; }
int rand(void) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 1) & RAND_MAX;
}

static void swap_bytes(unsigned char *a, unsigned char *b, size_t n) {
    while (n--) {
        unsigned char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

/* Heap sort: no recursion and no quadratic input. */
static void sift(unsigned char *base, size_t root, size_t count, size_t size,
                 int (*compare)(const void *, const void *)) {
    for (;;) {
        size_t child = root * 2 + 1;
        if (child >= count)
            return;
        if (child + 1 < count && compare(base + child * size, base + (child + 1) * size) < 0)
            ++child;
        if (compare(base + root * size, base + child * size) >= 0)
            return;
        swap_bytes(base + root * size, base + child * size, size);
        root = child;
    }
}

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *)) {
    for (size_t i = count / 2; i--;)
        sift(base, i, count, size, compare);
    for (size_t n = count; n > 1; --n) {
        swap_bytes(base, (unsigned char *)base + (n - 1) * size, size);
        sift(base, 0, n - 1, size, compare);
    }
}

void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *)) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        const unsigned char *p = (const unsigned char *)base + mid * size;
        int c = compare(key, p);
        if (!c)
            return (void *)p;
        if (c < 0)
            high = mid;
        else
            low = mid + 1;
    }
    return 0;
}
