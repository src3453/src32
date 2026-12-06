/* The libc subset the stb sources use. Memory comes from the process heap of
 * libfnd: the program and the WAL share one allocator (WAL "fnd"). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <foundation/fnd.h>

/* fnd_mem_alloc does not tell a block's size, which realloc needs. */
#define HEADER 8u

void *malloc(size_t size) {
    if (size == 0)
        size = 1;
    if (size > 0x7FFFFF00u)
        return 0;
    uint32_t *block = (uint32_t *)fnd_mem_alloc((uint32_t)size + HEADER);
    if (!block)
        return 0;
    block[0] = (uint32_t)size;
    return (uint8_t *)block + HEADER;
}

void free(void *ptr) {
    if (ptr)
        fnd_mem_free((uint8_t *)ptr - HEADER);
}

void *realloc(void *ptr, size_t size) {
    if (!ptr)
        return malloc(size);
    if (size == 0) {
        free(ptr);
        return 0;
    }
    uint32_t old = *(uint32_t *)((uint8_t *)ptr - HEADER);
    if (size <= old)
        return ptr;
    void *grown = malloc(size);
    if (!grown)
        return 0;
    /* Both blocks are 8-byte aligned: copy words, byte loops are slow. */
    uint32_t *to = (uint32_t *)grown;
    const uint32_t *from = (const uint32_t *)ptr;
    for (uint32_t i = 0; i < old / 4u; ++i)
        to[i] = from[i];
    for (uint32_t i = old & ~3u; i < old; ++i)
        ((uint8_t *)grown)[i] = ((const uint8_t *)ptr)[i];
    free(ptr);
    return grown;
}

int abs(int value) { return value < 0 ? -value : value; }

int strcmp(const char *left, const char *right) {
    while (*left && *left == *right)
        ++left, ++right;
    return (unsigned char)*left - (unsigned char)*right;
}

int strncmp(const char *left, const char *right, size_t count) {
    for (; count; --count, ++left, ++right) {
        if (*left != *right || !*left)
            return (unsigned char)*left - (unsigned char)*right;
    }
    return 0;
}

/* Used only for the resolution line of Radiance HDR files. */
long strtol(const char *text, char **end, int base) {
    const char *p = text;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r'))
        ++p;
    int negative = *p == '-';
    if (*p == '-' || *p == '+')
        ++p;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = p[0] == '0' ? 8 : 10;
    }
    unsigned long value = 0;
    const char *first = p;
    for (;; ++p) {
        int digit = *p >= '0' && *p <= '9' ? *p - '0'
                    : *p >= 'a' && *p <= 'z' ? *p - 'a' + 10
                    : *p >= 'A' && *p <= 'Z' ? *p - 'A' + 10
                    : 36;
        if (digit >= base)
            break;
        value = value * (unsigned long)base + (unsigned long)digit;
    }
    if (end)
        *end = (char *)(p == first ? text : p);
    return negative ? -(long)value : (long)value;
}

static void swap(uint8_t *a, uint8_t *b, size_t size) {
    while (size--) {
        uint8_t t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

/* Heapsort: no recursion on the small user stack and no quadratic case. */
static void sift(uint8_t *base, size_t root, size_t count, size_t size,
                 int (*compare)(const void *, const void *)) {
    for (size_t child; (child = 2u * root + 1u) < count; root = child) {
        if (child + 1u < count && compare(base + child * size, base + (child + 1u) * size) < 0)
            ++child;
        if (compare(base + root * size, base + child * size) >= 0)
            return;
        swap(base + root * size, base + child * size, size);
    }
}

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *)) {
    uint8_t *bytes = (uint8_t *)base;
    if (count < 2u)
        return;
    for (size_t i = count / 2u; i-- > 0;)
        sift(bytes, i, count, size, compare);
    for (size_t last = count - 1u; last > 0; --last) {
        swap(bytes, bytes + last * size, size);
        sift(bytes, 0, last, size, compare);
    }
}
