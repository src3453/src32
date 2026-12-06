#include <stdlib.h>

#include "vec.h"

int vec_push(struct vec *v, int value) {
    if (v->len == v->cap) {
        int cap = v->cap ? v->cap * 2 : 8;
        int *items = realloc(v->items, cap * sizeof *items);
        if (!items)
            return 0;
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = value;
    return 1;
}

static int compare(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

void vec_sort(struct vec *v) { qsort(v->items, v->len, sizeof *v->items, compare); }
