/* GLSL shaders and programs (doc/spec_Foundation_gl.md §5): the ES 2.0 API
 * over the compiler of glsl*.c, and drawing with a program in use. */
#include "gl_internal.h"
#include "glsl.h"

#define MAX_OBJECTS 96
#define MAX_BINDINGS 16
#define LOG_SIZE 512
/* Compiler memory: the usual size, then a retry for large shaders. */
#define ARENA_BYTES (640u * 1024u)
#define ARENA_BYTES_MAX (1536u * 1024u)
#define PROGRAM_ID_BASE 0x474D0000u

enum { K_FREE, K_SHADER, K_PROGRAM };

typedef struct {
    glsl_program binary;
    int32_t sampler_value[GLSL_MAX_SAMPLERS]; /* GL texture unit of each VPU sampler */
    uint32_t uploaded;                        /* the VPU holds the code */
    uint32_t dirty;                           /* uniforms changed since they were sent */
} fgl_linked;

struct fgl_object {
    uint8_t kind, deleted, stage, status;
    char *log; /* LOG_SIZE bytes */
    /* shader */
    char *source;
    uint32_t attached; /* programs holding it */
    /* program */
    GLuint shader[2]; /* by stage */
    fgl_linked *linked;
    struct {
        char name[GLSL_NAME];
        uint32_t location;
    } bindings[MAX_BINDINGS];
    uint32_t binding_count;
};

static uint32_t length(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

static void clear_words(void *p, uint32_t bytes) {
    uint32_t *w = p;
    for (uint32_t i = 0; i < bytes / 4u; ++i) w[i] = 0;
}

static fgl_object *object(GLuint name) {
    if (!CTX->open || !CTX->objects || !name || name >= MAX_OBJECTS || CTX->objects[name].kind == K_FREE) return 0;
    return &CTX->objects[name];
}

/* An object of the wanted kind; sets the GL error otherwise. */
static fgl_object *expect(GLuint name, int kind) {
    fgl_object *o = object(name);
    if (!o) {
        if (CTX->open) fgl_error(GL_INVALID_VALUE);
        return 0;
    }
    if (o->kind != kind) {
        fgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    return o;
}

static GLuint create(int kind) {
    fgl_context *c = CTX;
    if (!c->open) return 0;
    if (!c->objects) {
        c->objects = fnd_mem_alloc(MAX_OBJECTS * sizeof(fgl_object));
        if (!c->objects) {
            fgl_error(GL_OUT_OF_MEMORY);
            return 0;
        }
        clear_words(c->objects, MAX_OBJECTS * sizeof(fgl_object));
    }
    for (GLuint n = 1; n < MAX_OBJECTS; ++n) {
        fgl_object *o = &c->objects[n];
        if (o->kind != K_FREE) continue;
        clear_words(o, sizeof *o);
        o->log = fnd_mem_alloc(LOG_SIZE);
        if (!o->log) break;
        o->log[0] = 0;
        o->kind = (uint8_t)kind;
        return n;
    }
    fgl_error(GL_OUT_OF_MEMORY);
    return 0;
}

static void destroy(GLuint name);

static void release_shader(GLuint name) {
    fgl_object *s = object(name);
    if (s && s->attached) --s->attached;
    if (s && !s->attached && s->deleted) destroy(name);
}

static void destroy(GLuint name) {
    fgl_object *o = &CTX->objects[name];
    if (o->kind == K_PROGRAM) {
        o->kind = K_FREE;
        for (int i = 0; i < 2; ++i)
            if (o->shader[i]) release_shader(o->shader[i]);
        if (o->linked) fnd_mem_free(o->linked);
        if (CTX->constants_owner == name) CTX->constants_owner = 0;
    }
    if (o->source) fnd_mem_free(o->source);
    if (o->log) fnd_mem_free(o->log);
    clear_words(o, sizeof *o);
}

void fgl_free_objects(void) {
    fgl_context *c = CTX;
    if (!c->objects) return;
    c->program = 0;
    for (GLuint n = 1; n < MAX_OBJECTS; ++n)
        if (c->objects[n].kind == K_PROGRAM) destroy(n);
    for (GLuint n = 1; n < MAX_OBJECTS; ++n)
        if (c->objects[n].kind == K_SHADER) destroy(n);
    fnd_mem_free(c->objects);
    c->objects = 0;
}

/* ---- Shaders ---------------------------------------------------------------- */

GLuint glCreateShader(GLenum type) {
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) {
        fgl_error(GL_INVALID_ENUM);
        return 0;
    }
    GLuint n = create(K_SHADER);
    if (n) CTX->objects[n].stage = type == GL_VERTEX_SHADER ? GLSL_VERTEX : GLSL_FRAGMENT;
    return n;
}

GLuint glCreateProgram(void) { return create(K_PROGRAM); }

void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *strings, const GLint *lengths) {
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    if (count < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    uint32_t total = 0;
    for (GLsizei i = 0; i < count; ++i)
        total += lengths && lengths[i] >= 0 ? (uint32_t)lengths[i] : length(strings[i]);
    char *text = fnd_mem_alloc(total + 1u);
    if (!text) {
        fgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    uint32_t at = 0;
    for (GLsizei i = 0; i < count; ++i) {
        uint32_t n = lengths && lengths[i] >= 0 ? (uint32_t)lengths[i] : length(strings[i]);
        for (uint32_t k = 0; k < n; ++k) text[at++] = strings[i][k];
    }
    text[at] = 0;
    if (s->source) fnd_mem_free(s->source);
    s->source = text;
}

static int out_of_memory(const char *log) {
    for (; *log; ++log) {
        const char *a = log, *b = "out of memory";
        while (*b && *a == *b) ++a, ++b;
        if (!*b) return 1;
    }
    return 0;
}

void glCompileShader(GLuint shader) {
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    s->status = 0;
    for (uint32_t size = ARENA_BYTES;; size = ARENA_BYTES_MAX) {
        glsl_arena arena = {fnd_mem_alloc(size), size, 0};
        glsl_log log = {s->log, LOG_SIZE, 0};
        s->log[0] = 0;
        if (!arena.base) glsl_log_text(&log, "ERROR: out of memory\n");
        else s->status = glsl_compile(&arena, s->source ? s->source : "", s->stage, &log) != 0;
        if (arena.base) fnd_mem_free(arena.base);
        if (s->status || size == ARENA_BYTES_MAX || !out_of_memory(s->log)) return;
    }
}

void glDeleteShader(GLuint shader) {
    if (!shader) return;
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    s->deleted = 1;
    if (!s->attached) destroy(shader);
}

/* ---- Programs ----------------------------------------------------------------- */

void glAttachShader(GLuint program, GLuint shader) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    if (p->shader[s->stage]) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    p->shader[s->stage] = shader;
    ++s->attached;
}

void glDetachShader(GLuint program, GLuint shader) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    if (p->shader[s->stage] != shader) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    p->shader[s->stage] = 0;
    release_shader(shader);
}

void glBindAttribLocation(GLuint program, GLuint index, const GLchar *name) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    if (index >= VERTEX_ATTRIBS || length(name) >= GLSL_NAME) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    uint32_t i = 0;
    while (i < p->binding_count && !equal(p->bindings[i].name, name)) ++i;
    if (i == MAX_BINDINGS) {
        fgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    if (i == p->binding_count) ++p->binding_count;
    uint32_t k = 0;
    do p->bindings[i].name[k] = name[k];
    while (name[k++]);
    p->bindings[i].location = index;
}

/* One block: the two parse arenas (size / 4 each) and the linker's scratch. */
static int link_in(const fgl_object *p, const fgl_object *vs, const fgl_object *fs, uint32_t size,
                   glsl_program *out, glsl_log *log) {
    fgl_context *c = CTX;
    uint8_t *memory = fnd_mem_alloc(size + size / 2u);
    if (!memory) {
        glsl_log_text(log, "ERROR: out of memory\n");
        return 0;
    }
    glsl_arena va = {memory, size / 4u, 0}, fa = {memory + size / 4u, size / 4u, 0};
    glsl_arena scratch = {memory + size / 2u, size, 0};
    glsl_binding bind[MAX_BINDINGS];
    for (uint32_t i = 0; i < p->binding_count; ++i)
        bind[i].name = p->bindings[i].name, bind[i].location = p->bindings[i].location;
    glsl_shader *v = glsl_parse_shader(&va, vs->source, GLSL_VERTEX, log);
    glsl_shader *f = v ? glsl_parse_shader(&fa, fs->source, GLSL_FRAGMENT, log) : 0;
    uint32_t v1_vs = (c->info.limits >> 24) * 4u, v1_fs = (c->info.limits >> 16 & 255u) * 4u;
    int ok = f && glsl_link(v, f, bind, p->binding_count, v1_vs, v1_fs, (c->info.caps & FND_VPU_CAPS_VSIV2) != 0,
                            &scratch, out, log);
    fnd_mem_free(memory);
    return ok;
}

void glLinkProgram(GLuint program) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    fgl_context *c = CTX;
    p->status = 0;
    p->log[0] = 0;
    glsl_log log = {p->log, LOG_SIZE, 0};
    fgl_object *vs = object(p->shader[GLSL_VERTEX]), *fs = object(p->shader[GLSL_FRAGMENT]);
    if (!vs || !fs || !vs->status || !fs->status) {
        glsl_log_text(&log, "ERROR: a program needs a compiled vertex and fragment shader\n");
        return;
    }
    fgl_linked *linked = fnd_mem_alloc(sizeof(fgl_linked));
    for (uint32_t size = ARENA_BYTES; linked; size = ARENA_BYTES_MAX) {
        clear_words(linked, sizeof *linked);
        p->status = link_in(p, vs, fs, size, &linked->binary, &log);
        if (p->status || size == ARENA_BYTES_MAX || !out_of_memory(p->log)) break;
        p->log[0] = 0;
        log.used = 0;
    }
    if (!linked) glsl_log_text(&log, "ERROR: out of memory\n");
    if (!p->status) {
        if (linked) fnd_mem_free(linked);
        return; /* a program in use keeps its previous code */
    }
    for (int i = 0; i < GLSL_MAX_SAMPLERS; ++i) linked->sampler_value[i] = 0;
    if (p->linked) fnd_mem_free(p->linked);
    p->linked = linked;
    if (c->constants_owner == program) c->constants_owner = 0;
}

static void release_current(GLuint old) {
    fgl_object *p = object(old);
    if (p && p->deleted && CTX->program != old) destroy(old);
}

void glUseProgram(GLuint program) {
    fgl_context *c = CTX;
    if (!c->open) return;
    if (c->in_begin) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (program) {
        fgl_object *p = expect(program, K_PROGRAM);
        if (!p) return;
        if (!p->status) {
            fgl_error(GL_INVALID_OPERATION);
            return;
        }
    }
    fgl_change();
    GLuint old = c->program;
    c->program = program;
    if (old != program) release_current(old);
}

void glDeleteProgram(GLuint program) {
    if (!program) return;
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    p->deleted = 1;
    if (CTX->program != program) destroy(program);
}

GLuint fgl_IsShader(GLuint name) {
    fgl_object *o = object(name);
    return o && o->kind == K_SHADER;
}

GLuint fgl_IsProgram(GLuint name) {
    fgl_object *o = object(name);
    return o && o->kind == K_PROGRAM;
}

void glGetShaderiv(GLuint shader, GLenum pname, GLint *params) {
    fgl_object *s = expect(shader, K_SHADER);
    if (!s) return;
    switch (pname) {
    case GL_SHADER_TYPE: *params = s->stage == GLSL_VERTEX ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER; return;
    case GL_DELETE_STATUS: *params = s->deleted; return;
    case GL_COMPILE_STATUS: *params = s->status; return;
    case GL_INFO_LOG_LENGTH: *params = s->log[0] ? (GLint)length(s->log) + 1 : 0; return;
    case GL_SHADER_SOURCE_LENGTH: *params = s->source ? (GLint)length(s->source) + 1 : 0; return;
    default: fgl_error(GL_INVALID_ENUM);
    }
}

void glGetProgramiv(GLuint program, GLenum pname, GLint *params) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return;
    switch (pname) {
    case GL_DELETE_STATUS: *params = p->deleted; return;
    case GL_LINK_STATUS:
    case GL_VALIDATE_STATUS: *params = p->status; return;
    case GL_INFO_LOG_LENGTH: *params = p->log[0] ? (GLint)length(p->log) + 1 : 0; return;
    case GL_ATTACHED_SHADERS: *params = (p->shader[0] != 0) + (p->shader[1] != 0); return;
    case GL_ACTIVE_UNIFORMS: *params = p->status ? (GLint)p->linked->binary.uniform_count : 0; return;
    case GL_ACTIVE_ATTRIBUTES: *params = p->status ? (GLint)p->linked->binary.attrib_count : 0; return;
    default: fgl_error(GL_INVALID_ENUM);
    }
}

static void get_log(const char *log, GLsizei size, GLsizei *written, GLchar *out) {
    GLsizei n = 0;
    if (size > 0) {
        while (log[n] && n < size - 1) out[n] = log[n], ++n;
        out[n] = 0;
    }
    if (written) *written = n;
}

void glGetShaderInfoLog(GLuint shader, GLsizei size, GLsizei *written, GLchar *log) {
    fgl_object *s = expect(shader, K_SHADER);
    if (s) get_log(s->log, size, written, log);
}

void glGetProgramInfoLog(GLuint program, GLsizei size, GLsizei *written, GLchar *log) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (p) get_log(p->log, size, written, log);
}

GLint glGetAttribLocation(GLuint program, const GLchar *name) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return -1;
    if (!p->status) {
        fgl_error(GL_INVALID_OPERATION);
        return -1;
    }
    for (uint32_t i = 0; i < p->linked->binary.attrib_count; ++i)
        if (equal(p->linked->binary.attribs[i].name, name)) return p->linked->binary.attribs[i].location;
    return -1;
}

/* ---- Uniforms -------------------------------------------------------------------- */

/* A location is uniform index << 8 | array element. */
GLint glGetUniformLocation(GLuint program, const GLchar *name) {
    fgl_object *p = expect(program, K_PROGRAM);
    if (!p) return -1;
    if (!p->status) {
        fgl_error(GL_INVALID_OPERATION);
        return -1;
    }
    char base[GLSL_NAME];
    uint32_t n = 0, element = 0;
    int indexed = 0;
    while (name[n] && name[n] != '[' && n < GLSL_NAME - 1u) base[n] = name[n], ++n;
    base[n] = 0;
    if (name[n] == '[') {
        uint32_t k = n + 1u;
        for (; name[k] >= '0' && name[k] <= '9' && element < 256u; ++k) element = element * 10u + (uint32_t)(name[k] - '0');
        if (k == n + 1u || name[k] != ']' || name[k + 1u]) return -1;
        indexed = 1;
    } else if (name[n]) {
        return -1;
    }
    const glsl_program *b = &p->linked->binary;
    for (uint32_t i = 0; i < b->uniform_count; ++i) {
        const glsl_uniform *u = &b->uniforms[i];
        if (!equal(u->name, base)) continue;
        if ((indexed && !u->array) || element >= (u->array ? u->array : 1u)) return -1;
        return (GLint)(i << 8 | element);
    }
    return -1;
}

/* The uniform of a location in the current program, or 0. */
static const glsl_uniform *uniform_at(GLint location, fgl_linked **linked, uint32_t *element) {
    fgl_context *c = CTX;
    if (!c->open || location == -1) return 0;
    fgl_object *p = object(c->program);
    uint32_t index = (uint32_t)location >> 8;
    if (!p || !p->linked || index >= p->linked->binary.uniform_count) {
        fgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    const glsl_uniform *u = &p->linked->binary.uniforms[index];
    *element = (uint32_t)location & 255u;
    if (*element >= (u->array ? u->array : 1u)) {
        fgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    *linked = p->linked;
    return u;
}

/* Stores count elements of cols columns and rows components; value(i) is
 * component i of the source, taken as int when from_int. */
static void set_uniform(GLint location, uint32_t cols, uint32_t rows, GLsizei count, const void *source,
                        int from_int, int transpose) {
    fgl_linked *l;
    uint32_t element;
    const glsl_uniform *u = uniform_at(location, &l, &element);
    if (!u) return;
    if (count < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    int sampler = u->base == GLSL_SAMPLER2D;
    if (u->cols != cols || u->rows != rows || (sampler && !from_int) || (u->base == GLSL_FLOAT && from_int) ||
        (u->base == GLSL_INT && !from_int) || (count > 1 && !u->array)) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    uint32_t size = u->array ? u->array : 1u, per = cols * rows;
    for (uint32_t e = 0; e < (uint32_t)count && element + e < size; ++e) {
        if (sampler) {
            int32_t unit = ((const int32_t *)source)[e];
            if (unit < 0 || unit >= TEXTURE_UNITS) {
                fgl_error(GL_INVALID_VALUE);
                return;
            }
            l->sampler_value[(uint32_t)u->sampler + element + e] = unit;
            continue;
        }
        for (uint32_t col = 0; col < cols; ++col) {
            uint32_t reg = (element + e) * cols + col;
            for (uint32_t row = 0; row < rows; ++row) {
                uint32_t at = e * per + (transpose ? row * cols + col : col * rows + row);
                float x = from_int ? (float)((const int32_t *)source)[at] : ((const float *)source)[at];
                if (u->base == GLSL_BOOL) x = x != 0.0f ? 1.0f : 0.0f;
                if (u->vs_reg >= 0) l->binary.vs_values[(uint32_t)u->vs_reg + reg][row] = x;
                if (u->fs_reg >= 0) l->binary.fs_values[(uint32_t)u->fs_reg + reg][row] = x;
            }
        }
    }
    fgl_change();
    l->dirty = 1;
}

void glUniform1fv(GLint location, GLsizei count, const GLfloat *v) { set_uniform(location, 1, 1, count, v, 0, 0); }
void glUniform2fv(GLint location, GLsizei count, const GLfloat *v) { set_uniform(location, 1, 2, count, v, 0, 0); }
void glUniform3fv(GLint location, GLsizei count, const GLfloat *v) { set_uniform(location, 1, 3, count, v, 0, 0); }
void glUniform4fv(GLint location, GLsizei count, const GLfloat *v) { set_uniform(location, 1, 4, count, v, 0, 0); }
void glUniform1iv(GLint location, GLsizei count, const GLint *v) { set_uniform(location, 1, 1, count, v, 1, 0); }
void glUniform2iv(GLint location, GLsizei count, const GLint *v) { set_uniform(location, 1, 2, count, v, 1, 0); }
void glUniform3iv(GLint location, GLsizei count, const GLint *v) { set_uniform(location, 1, 3, count, v, 1, 0); }
void glUniform4iv(GLint location, GLsizei count, const GLint *v) { set_uniform(location, 1, 4, count, v, 1, 0); }

void fgl_UniformMatrix(GLuint n, GLint location, GLsizei count, GLuint transpose, const GLfloat *v) {
    set_uniform(location, n, n, count, v, 0, transpose != 0);
}

/* ---- Vertex attributes ----------------------------------------------------------- */

void fgl_VertexAttribPointer(GLuint index, GLint size, GLenum type, GLuint normalized, GLsizei stride,
                             const GLvoid *pointer) {
    if (!CTX->open) return;
    uint32_t bytes = type == GL_BYTE || type == GL_UNSIGNED_BYTE   ? 1u
                     : type == GL_SHORT || type == GL_UNSIGNED_SHORT ? 2u
                     : type == GL_INT || type == GL_UNSIGNED_INT || type == GL_FLOAT ? 4u
                                                                                    : 0u;
    if (index >= VERTEX_ATTRIBS || size < 1 || size > 4 || stride < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!bytes) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    fgl_attrib *a = &CTX->attrib[index];
    a->size = size, a->type = type, a->normalized = normalized != 0, a->pointer = pointer;
    a->stride = stride ? stride : size * (GLsizei)bytes;
}

static void enable_attrib(GLuint index, uint32_t on) {
    if (!CTX->open) return;
    if (index >= VERTEX_ATTRIBS) fgl_error(GL_INVALID_VALUE);
    else CTX->attrib[index].enabled = on;
}

void glEnableVertexAttribArray(GLuint index) { enable_attrib(index, 1); }
void glDisableVertexAttribArray(GLuint index) { enable_attrib(index, 0); }

void glVertexAttrib4fv(GLuint index, const GLfloat *v) {
    if (!CTX->open) return;
    if (index >= VERTEX_ATTRIBS) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    for (int i = 0; i < 4; ++i) CTX->generic[index][i] = v[i];
}

/* ---- Drawing ------------------------------------------------------------------------ */

/* Component k of element i of an array, as a float (ES 2.0 normalization). */
static float fetch(const fgl_attrib *a, uint32_t i, int k) {
    const uint8_t *p = a->pointer + i * (uint32_t)a->stride;
    int n = (int)a->normalized;
    switch (a->type) {
    case GL_BYTE: {
        float x = (float)((const int8_t *)p)[k];
        return n ? (x < -127.0f ? -1.0f : x / 127.0f) : x;
    }
    case GL_UNSIGNED_BYTE: return n ? (float)p[k] / 255.0f : (float)p[k];
    case GL_SHORT: {
        float x = (float)((const int16_t *)p)[k];
        return n ? (x < -32767.0f ? -1.0f : x / 32767.0f) : x;
    }
    case GL_UNSIGNED_SHORT: return n ? (float)((const uint16_t *)p)[k] / 65535.0f : (float)((const uint16_t *)p)[k];
    case GL_INT: {
        float x = (float)((const int32_t *)p)[k];
        return n ? x / 2147483647.0f : x;
    }
    case GL_UNSIGNED_INT: return n ? (float)((const uint32_t *)p)[k] / 4294967295.0f : (float)((const uint32_t *)p)[k];
    default: return ((const float *)p)[k];
    }
}

static void send_registers(uint32_t stage, uint32_t first, uint32_t n, float (*values)[4]) {
    uint32_t w[4 + 16 * 4];
    while (n) {
        uint32_t k = n > 16u ? 16u : n;
        w[0] = FND_VPU_OP_SET_CONST | (3u + k * 4u);
        w[1] = stage, w[2] = first, w[3] = k;
        for (uint32_t r = 0; r < k; ++r)
            for (uint32_t i = 0; i < 4u; ++i) w[4 + r * 4u + i] = fgl_float_bits(values[first + r][i]);
        fgl_cmd(w, 4u + k * 4u);
        first += k;
        n -= k;
    }
}

static void upload(uint32_t id, uint32_t stage, uint32_t isa, const uint32_t *code, uint32_t count) {
    static uint32_t w[4 + GLSL_VS_WORDS];
    uint32_t n = count * 4u;
    w[0] = FND_VPU_OP_SHADER_UPLOAD | (3u + n);
    w[1] = id;
    w[2] = stage | isa << 8;
    w[3] = count;
    for (uint32_t i = 0; i < n; ++i) w[4 + i] = code[i];
    fgl_cmd(w, 4u + n);
}

/* Sends the program, its constants, textures and the fragment state. */
static void sync_program(GLuint name, fgl_linked *l) {
    fgl_context *c = CTX;
    glsl_program *b = &l->binary;
    uint32_t vs_id = PROGRAM_ID_BASE + name * 2u, fs_id = vs_id + 1u;
    if (!l->uploaded) {
        upload(vs_id, 0, b->vs_isa, b->vs_words, b->vs_count);
        upload(fs_id, 1, b->fs_isa, b->fs_words, b->fs_count);
        l->uploaded = 1;
    }
    uint32_t w[3] = {FND_VPU_OP_SET_SHADER | 2u, vs_id, fs_id};
    fgl_cmd(w, 3);
    c->vs_current = c->fs_current = ~0u;

    /* The viewport transform and the origin of gl_FragCoord follow the state. */
    fgl_clip_adjust(b->vs_values[b->adjust], b->vs_values[b->adjust + 1]);
    if (b->frag_origin >= 0) {
        float *o = b->fs_values[b->frag_origin];
        o[0] = (float)c->rect[0], o[1] = (float)(c->rect[1] + c->rect[3]), o[2] = 0.0f, o[3] = 0.0f;
    }
    if (c->constants_owner != name || l->dirty) {
        send_registers(0, 0, b->vs_constants, b->vs_values);
        send_registers(1, 0, b->fs_constants, b->fs_values);
        c->constants_owner = name;
        l->dirty = 0;
    }
    send_registers(0, (uint32_t)b->adjust, 2, b->vs_values);
    if (b->frag_origin >= 0) send_registers(1, (uint32_t)b->frag_origin, 1, b->fs_values);

    for (uint32_t u = 0; u < b->sampler_count; ++u)
        fgl_bind_unit(u, fgl_unit_texture((uint32_t)l->sampler_value[u]));
    c->sent_sampler[0] = c->sent_sampler[1] = ~0u;
}

void fgl_program_draw(GLenum mode, GLint first, GLsizei count, GLenum index_type, const GLvoid *indices) {
    fgl_context *c = CTX;
    if (!c->open) return;
    if (c->in_begin || mode < GL_TRIANGLES || mode > GL_POLYGON) {
        fgl_error(mode > GL_POLYGON ? GL_INVALID_ENUM : GL_INVALID_OPERATION); /* points and lines: doc */
        return;
    }
    fgl_object *p = object(c->program);
    if (!p || !p->linked || first < 0) {
        fgl_error(first < 0 ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    fgl_linked *l = p->linked;
    uint32_t n = (uint32_t)count, triangles;
    switch (mode) {
    case GL_TRIANGLES: triangles = n / 3u; break;
    case GL_QUADS: triangles = n / 4u * 2u; break;
    case GL_QUAD_STRIP: triangles = n >= 4u ? (n - 2u) / 2u * 2u : 0u; break;
    default: triangles = n >= 3u ? n - 2u : 0u; break; /* strip, fan, polygon */
    }
    fgl_change();
    if (!triangles) return;
    if ((c->enables & E_CULL_FACE) && c->cull_face == GL_FRONT_AND_BACK) return;
    fgl_update_matrices();
    if (c->rect_empty || !fgl_send_rect(c->rect)) return;
    sync_program(c->program, l);
    fgl_fragment_state((c->enables & E_CULL_FACE) != 0);

    uint32_t location[VERTEX_ATTRIBS], attributes = 0;
    for (uint32_t i = 0; i < VERTEX_ATTRIBS; ++i)
        if (l->binary.attrib_mask >> i & 1u) location[attributes++] = i;
    uint32_t stride = attributes ? attributes * 16u : 16u;
    uint32_t layout[3 + VERTEX_ATTRIBS * 3];
    layout[0] = FND_VPU_OP_SET_ATTR_LAYOUT | (2u + attributes * 3u);
    layout[1] = stride;
    layout[2] = attributes;
    for (uint32_t i = 0; i < attributes; ++i)
        layout[3 + i * 3] = location[i], layout[4 + i * 3] = 0x40u, layout[5 + i * 3] = i * 16u; /* F32 x4 */
    fgl_cmd(layout, 3u + attributes * 3u);
    c->sent_layout = 0;

    /* Triangles go to the ring as a list; the batch buffer is the staging area. */
    int swap = (c->enables & E_CULL_FACE) && ((c->front_face == GL_CW) != (c->cull_face == GL_FRONT));
    float *out = (float *)(void *)c->batch;
    uint32_t room = BATCH_VERTICES * FGL_STRIDE / stride;
    room -= room % 3u;
    uint32_t used = 0;
    for (uint32_t t = 0; t < triangles; ++t) {
        uint32_t k[3];
        switch (mode) {
        case GL_TRIANGLES: k[0] = t * 3u, k[1] = k[0] + 1u, k[2] = k[0] + 2u; break;
        case GL_TRIANGLE_STRIP: k[0] = t + (t & 1u), k[1] = t + 1u - (t & 1u), k[2] = t + 2u; break;
        case GL_QUADS: k[0] = t / 2u * 4u, k[1] = k[0] + 1u + (t & 1u), k[2] = k[0] + 2u + (t & 1u); break;
        case GL_QUAD_STRIP:
            k[0] = t / 2u * 2u;
            k[1] = (t & 1u) ? k[0] + 3u : k[0] + 1u;
            k[2] = (t & 1u) ? k[0] + 2u : k[0] + 3u;
            break;
        default: k[0] = 0, k[1] = t + 1u, k[2] = t + 2u; break;
        }
        if (swap) {
            uint32_t x = k[1];
            k[1] = k[2], k[2] = x;
        }
        for (int v = 0; v < 3; ++v) {
            uint32_t i = (uint32_t)first + k[v];
            if (index_type == GL_UNSIGNED_BYTE) i = ((const uint8_t *)indices)[k[v]];
            else if (index_type == GL_UNSIGNED_SHORT) i = ((const uint16_t *)indices)[k[v]];
            else if (index_type) i = ((const uint32_t *)indices)[k[v]];
            float *vertex = out + used * (stride / 4u);
            for (uint32_t a = 0; a < attributes; ++a) {
                const fgl_attrib *s = &c->attrib[location[a]];
                float *d = vertex + a * 4u;
                if (!s->enabled) {
                    for (int x = 0; x < 4; ++x) d[x] = c->generic[location[a]][x];
                    continue;
                }
                d[0] = d[1] = d[2] = 0.0f, d[3] = 1.0f;
                for (int x = 0; x < s->size; ++x) d[x] = fetch(s, i, x);
            }
            ++used;
        }
        if (used == room || t + 1u == triangles) {
            if (!fgl_ring_draw(out, used, stride)) return;
            used = 0;
        }
    }
}
