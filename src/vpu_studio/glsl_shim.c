/* Host entry point of libgl's GLSL compiler for VPU Shader Studio: compiles
 * and links one program with memory from the host heap. */
#include <stdlib.h>

#include "glsl.h"

#define ARENA (2u * 1024u * 1024u)

/* The Rust side mirrors glsl_program; it checks this size before any call. */
uint32_t studio_glsl_program_size(void) { return (uint32_t)sizeof(glsl_program); }

/* logs: vertex, fragment and link messages, log_size bytes each. 1 when linked. */
int studio_glsl_compile(const char *vertex, const char *fragment, int vsi2, glsl_program *out, char *const logs[3],
                        uint32_t log_size) {
    const char *source[2] = {vertex, fragment};
    glsl_shader *shader[2] = {0, 0};
    uint8_t *memory = malloc(3u * ARENA);
    if (!memory) return 0;
    for (int stage = 0; stage < 2; ++stage) {
        glsl_arena arena = {memory + (uint32_t)stage * ARENA, ARENA, 0};
        glsl_log log = {logs[stage], log_size, 0};
        logs[stage][0] = 0;
        shader[stage] = glsl_compile(&arena, source[stage], stage, &log);
    }
    logs[2][0] = 0;
    int ok = 0;
    if (shader[0] && shader[1]) {
        glsl_arena scratch = {memory + 2u * ARENA, ARENA, 0};
        glsl_log log = {logs[2], log_size, 0};
        ok = glsl_link(shader[0], shader[1], 0, 0, 128, 64, vsi2, &scratch, out, &log);
    }
    free(memory);
    return ok;
}
