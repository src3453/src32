/* GLSL ES 1.00 to VSI compiler of libgl (doc/spec_Foundation_gl.md §5).
 * Freestanding: no libc and no OS calls, so the host tests build it too. */
#ifndef FGL_GLSL_H
#define FGL_GLSL_H
#include <stdint.h>

#define GLSL_NAME 48
#define GLSL_MAX_UNIFORMS 64
#define GLSL_MAX_ATTRIBS 16
#define GLSL_MAX_SAMPLERS 4
#define GLSL_VS_WORDS (256 * 4)
#define GLSL_FS_WORDS (128 * 4)

/* A bump allocator over a caller's buffer. */
typedef struct {
    uint8_t *base;
    uint32_t size, used;
} glsl_arena;

typedef struct {
    char *data;
    uint32_t size, used; /* used excludes the terminating 0 */
} glsl_log;

enum { GLSL_VERTEX = 0, GLSL_FRAGMENT = 1 };
enum { GLSL_FLOAT = 1, GLSL_INT, GLSL_BOOL, GLSL_SAMPLER2D };

typedef struct glsl_shader glsl_shader; /* a parsed and checked shader, in its arena */

typedef struct {
    char name[GLSL_NAME];
    uint8_t base, cols, rows;
    uint16_t array;            /* 0: not an array */
    int16_t vs_reg, fs_reg;    /* first constant register, -1 unused */
    int16_t sampler;           /* first VPU sampler unit of a sampler uniform */
} glsl_uniform;

typedef struct {
    char name[GLSL_NAME];
    uint8_t cols, rows;
    uint8_t location;
} glsl_attrib;

typedef struct {
    const char *name;
    uint32_t location;
} glsl_binding;

typedef struct {
    uint32_t vs_words[GLSL_VS_WORDS], fs_words[GLSL_FS_WORDS];
    uint32_t vs_count, fs_count; /* instructions */
    uint32_t vs_isa, fs_isa;     /* 0 = VSIv1, 1 = VSIv2 */
    /* Constant registers in use: [0, n) of each stage, literals included. */
    uint32_t vs_constants, fs_constants;
    float vs_values[256][4], fs_values[256][4]; /* initial values: literals, uniforms 0 */
    int32_t adjust;      /* VS: two registers, clip scale then offset */
    int32_t frag_origin; /* FS: (x offset, y base) of gl_FragCoord, -1 unused */
    uint32_t uniform_count, attrib_count, sampler_count;
    glsl_uniform uniforms[GLSL_MAX_UNIFORMS];
    glsl_attrib attribs[GLSL_MAX_ATTRIBS];
    uint32_t attrib_mask; /* locations in use */
} glsl_program;

/* Appends text to a log. */
void glsl_log_text(glsl_log *log, const char *text);
/* Parses without checking (the source of a successful glsl_compile). */
glsl_shader *glsl_parse_shader(glsl_arena *arena, const char *source, int stage, glsl_log *log);
/* Parses and checks one shader into arena. Returns 0 and a message in log on error. */
glsl_shader *glsl_compile(glsl_arena *arena, const char *source, int stage, glsl_log *log);
/* Links a vertex and a fragment shader; scratch is used during the call only.
 * v1_vs/v1_fs are the VSIv1 instruction limits, vsi2 whether VSIv2 may be used. */
int glsl_link(const glsl_shader *vs, const glsl_shader *fs, const glsl_binding *bindings, uint32_t binding_count,
              uint32_t v1_vs, uint32_t v1_fs, int vsi2, glsl_arena *scratch, glsl_program *out, glsl_log *log);
#endif
