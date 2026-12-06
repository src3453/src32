/* Writes expected.h: the results of cases.c with the unmodified stb headers. */
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define STB_RECT_PACK_IMPLEMENTATION
#include "stb_rect_pack.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STBIR_NO_SIMD
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"
#define STB_SPRINTF_IMPLEMENTATION
#include "stb_sprintf.h"
#define STB_PERLIN_IMPLEMENTATION
#include "stb_perlin.h"
#define STB_DXT_IMPLEMENTATION
#include "stb_dxt.h"
#define STB_EASY_FONT_IMPLEMENTATION
#include "stb_easy_font.h"
#define STB_VORBIS_NO_STDIO
#include "stb_vorbis.c"
/* extra.c of libstb: the memory writers (it includes stb_image_write.h again). */
#undef STB_IMAGE_WRITE_IMPLEMENTATION
#include "extra.c"

#include "fixtures.h"
#include "cases.c"

static FILE *out;
static int count;
static unsigned char kinds[512];

void emit(const char *name, const void *data, uint32_t length, int kind) {
    fprintf(out, "static const uint8_t expected_%d[] = { /* %s */", count, name);
    for (uint32_t i = 0; i < length; ++i)
        fprintf(out, "%u,", ((const uint8_t *)data)[i]);
    fprintf(out, "0};\nstatic const uint32_t length_%d = %u;\n", count, length);
    kinds[count++] = (unsigned char)kind;
}

int main(int argc, char **argv) {
    out = fopen(argv[1], "w");
    if (!out)
        return 1;
    run_cases();
    fprintf(out, "#define EXPECTED_COUNT %d\nstatic const struct { const uint8_t *data; const uint32_t *length; "
                 "int kind; } expected[] = {\n", count);
    for (int i = 0; i < count; ++i)
        fprintf(out, "{expected_%d, &length_%d, %d},\n", i, i, kinds[i]);
    fprintf(out, "};\n");
    fclose(out);
    printf("%d results\n", count);
    return 0;
}
