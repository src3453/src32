/* Host harness of the libgl GLSL compiler: glsl_host VS FS [--vsi1] prints the
 * linked program for test_glsl.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glsl.h"

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) exit(2);
    char *s = calloc(1, 1 << 16);
    size_t n = fread(s, 1, (1 << 16) - 1, f);
    s[n] = 0;
    fclose(f);
    return s;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int vsi2 = !(argc > 3 && !strcmp(argv[3], "--vsi1"));
    static char text[1024];
    glsl_log log = {text, sizeof text, 0};
    glsl_arena va = {malloc(1 << 20), 1 << 20, 0}, fa = {malloc(1 << 20), 1 << 20, 0},
               scratch = {malloc(1 << 20), 1 << 20, 0};
    static glsl_program p;
    glsl_shader *vs = glsl_compile(&va, slurp(argv[1]), GLSL_VERTEX, &log);
    glsl_shader *fs = vs ? glsl_compile(&fa, slurp(argv[2]), GLSL_FRAGMENT, &log) : 0;
    if (!fs || !glsl_link(vs, fs, 0, 0, 128, 64, vsi2, &scratch, &p, &log)) {
        printf("error %s", text);
        return 1;
    }
    for (int s = 0; s < 2; ++s) {
        uint32_t count = s ? p.fs_count : p.vs_count;
        const uint32_t *w = s ? p.fs_words : p.vs_words;
        printf("code %d %u %u", s, s ? p.fs_isa : p.vs_isa, count);
        for (uint32_t i = 0; i < count * 4; ++i) printf(" %u", w[i]);
        printf("\n");
        float(*v)[4] = s ? p.fs_values : p.vs_values;
        for (uint32_t k = 0; k < (s ? p.fs_constants : p.vs_constants); ++k)
            printf("const %d %u %.9g %.9g %.9g %.9g\n", s, k, v[k][0], v[k][1], v[k][2], v[k][3]);
    }
    printf("adjust %d\norigin %d\n", p.adjust, p.frag_origin);
    for (uint32_t i = 0; i < p.uniform_count; ++i)
        printf("uniform %s %d %d %d\n", p.uniforms[i].name, p.uniforms[i].vs_reg, p.uniforms[i].fs_reg,
               p.uniforms[i].sampler);
    for (uint32_t i = 0; i < p.attrib_count; ++i)
        printf("attrib %s %u\n", p.attribs[i].name, p.attribs[i].location);
    return 0;
}
