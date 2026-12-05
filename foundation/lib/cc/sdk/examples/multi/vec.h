#ifndef VEC_H
#define VEC_H

/* A growing array of int. */
struct vec {
    int *items;
    int len, cap;
};

int vec_push(struct vec *v, int value);
void vec_sort(struct vec *v);

#endif
