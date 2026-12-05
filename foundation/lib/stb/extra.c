/* libstb additions: the heap, and in-memory image writers (the upstream
 * writers hand their output to a callback, which cannot cross a WAL). */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

void *cpt_stb_malloc(uint32_t size) { return malloc(size); }
void cpt_stb_free(void *ptr) { free(ptr); }

typedef struct {
    unsigned char *data;
    uint32_t size, capacity;
    int failed;
} sink;

static void append(void *context, void *data, int size) {
    sink *s = (sink *)context;
    if (s->failed || size <= 0)
        return;
    uint32_t need = s->size + (uint32_t)size;
    if (need > s->capacity) {
        uint32_t capacity = s->capacity ? s->capacity : 4096u;
        while (capacity < need)
            capacity *= 2u;
        unsigned char *grown = (unsigned char *)realloc(s->data, capacity);
        if (!grown) {
            s->failed = 1;
            return;
        }
        s->data = grown;
        s->capacity = capacity;
    }
    memcpy(s->data + s->size, data, (size_t)size);
    s->size = need;
}

static unsigned char *finish(sink *s, int ok, int *out_len) {
    if (!ok || s->failed || !s->size) {
        free(s->data);
        *out_len = 0;
        return 0;
    }
    *out_len = (int)s->size;
    return s->data;
}

unsigned char *cpt_stbi_write_bmp_to_mem(int w, int h, int comp, const void *data, int *out_len) {
    sink s = {0, 0, 0, 0};
    int ok = stbi_write_bmp_to_func(append, &s, w, h, comp, data);
    return finish(&s, ok, out_len);
}

unsigned char *cpt_stbi_write_tga_to_mem(int w, int h, int comp, const void *data, int *out_len) {
    sink s = {0, 0, 0, 0};
    int ok = stbi_write_tga_to_func(append, &s, w, h, comp, data);
    return finish(&s, ok, out_len);
}

unsigned char *cpt_stbi_write_jpg_to_mem(int w, int h, int comp, const void *data, int quality, int *out_len) {
    sink s = {0, 0, 0, 0};
    int ok = stbi_write_jpg_to_func(append, &s, w, h, comp, data, quality);
    return finish(&s, ok, out_len);
}

unsigned char *cpt_stbi_write_hdr_to_mem(int w, int h, int comp, const float *data, int *out_len) {
    sink s = {0, 0, 0, 0};
    int ok = stbi_write_hdr_to_func(append, &s, w, h, comp, data);
    return finish(&s, ok, out_len);
}
