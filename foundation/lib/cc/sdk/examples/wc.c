/* wc FILE: lines, words and bytes. */
#include <ctype.h>
#include <stdio.h>

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: wc FILE\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "r");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    unsigned long lines = 0, words = 0, bytes = 0;
    int c, inside = 0;
    while ((c = fgetc(f)) != EOF) {
        ++bytes;
        lines += c == '\n';
        if (isspace(c)) {
            inside = 0;
        } else if (!inside) {
            inside = 1;
            ++words;
        }
    }
    fclose(f);
    printf("%lu %lu %lu %s\n", lines, words, bytes, argv[1]);
    return 0;
}
