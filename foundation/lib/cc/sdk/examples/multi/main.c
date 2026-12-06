/* cc main.c vec.c -o sort.wax && ./sort.wax 3 1 2 */
#include <stdio.h>
#include <stdlib.h>

#include "vec.h"

int main(int argc, char **argv) {
    struct vec v = {0};
    for (int i = 1; i < argc; ++i)
        if (!vec_push(&v, atoi(argv[i])))
            return 1;
    vec_sort(&v);
    for (int i = 0; i < v.len; ++i)
        printf("%d%c", v.items[i], i + 1 < v.len ? ' ' : '\n');
    return 0;
}
