/* Host driver of disasm_core.h: disasm_host (wax2|raw BASE) INPUT writes the listing to stdout. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../bin/disasm_core.h"

static void dis_puts(const char *text) { fputs(text, stdout); }

int main(int argc, char **argv) {
    if (argc != 4)
        return 2;
    FILE *f = fopen(argv[3], "rb");
    if (!f)
        return 2;
    static unsigned char data[1 << 22], marks[1 << 22];
    uint32_t size = (uint32_t)fread(data, 1, sizeof data, f);
    fclose(f);
    if (!strcmp(argv[1], "wax2"))
        return dis_wax2(data, size, marks, 0) ? 1 : 0;
    uint32_t base = (uint32_t)strtoul(argv[2], 0, 0);
    if (base)
        dis_directive(".ORG", base, 0, 0);
    dis_code(data, size, base, marks, 0);
    return 0;
}
