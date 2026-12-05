/* malloc over fnd_mem_alloc. Blocks have size classes with a free list each, so
 * that allocating takes constant time: the first-fit heap of libfnd would be
 * quadratic for the compiler's many small objects. Blocks are not split or
 * merged. */
#include <errno.h>
#include <foundation/fnd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK 0x10000u
#define SMALL 256u  /* classes of 8 bytes up to here, then doubling */
#define CLASSES 56u

struct header {
    uint32_t size; /* usable bytes */
    uint32_t class_;
};

static struct header *free_lists[CLASSES];
static uint8_t *chunk;
static uint32_t chunk_left;

static uint32_t class_of(uint32_t size, uint32_t *rounded) {
    if (size <= SMALL) {
        *rounded = (size + 7u) & ~7u;
        return *rounded / 8u - 1u;
    }
    uint32_t c = SMALL / 8u, bytes = SMALL * 2u;
    while (bytes < size)
        bytes *= 2u, ++c;
    *rounded = bytes;
    return c;
}

void *malloc(size_t size) {
    if (!size)
        size = 1;
    if (size > 0x20000000u) {
        errno = ENOMEM;
        return 0;
    }
    uint32_t bytes, c = class_of(size, &bytes);
    struct header *h = free_lists[c];
    if (h) {
        free_lists[c] = *(struct header **)(h + 1);
        return h + 1;
    }
    uint32_t need = bytes + sizeof *h;
    if (need > CHUNK / 4u) {
        h = fnd_mem_alloc(need);
    } else {
        if (need > chunk_left) {
            chunk = fnd_mem_alloc(CHUNK);
            chunk_left = chunk ? CHUNK : 0;
        }
        h = 0;
        if (need <= chunk_left) {
            h = (struct header *)chunk;
            chunk += need;
            chunk_left -= need;
        }
    }
    if (!h) {
        errno = ENOMEM;
        return 0;
    }
    h->size = bytes;
    h->class_ = c;
    return h + 1;
}

void free(void *p) {
    if (!p)
        return;
    struct header *h = (struct header *)p - 1;
    *(struct header **)p = free_lists[h->class_];
    free_lists[h->class_] = h;
}

void *calloc(size_t count, size_t size) {
    if (size && count > (size_t)-1 / size) {
        errno = ENOMEM;
        return 0;
    }
    void *p = malloc(count * size);
    if (p)
        memset(p, 0, count * size);
    return p;
}

void *realloc(void *p, size_t size) {
    if (!p)
        return malloc(size);
    uint32_t old = ((struct header *)p - 1)->size;
    if (size <= old)
        return p;
    void *q = malloc(size);
    if (q) {
        memcpy(q, p, old);
        free(p);
    }
    return q;
}
