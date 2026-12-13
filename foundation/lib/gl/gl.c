/* libgl: GL state, matrices, lighting, fog, queries and display lists
 * (doc/spec_Foundation_gl.md). Drawing is in draw.c, textures in tex.c, the
 * shader generator in vsi.c and the context in fndgl.c. */
#include "gl_internal.h"

fgl_context fgl_ctx;

uint32_t fgl_float_bits(float f) {
    union {
        float f;
        uint32_t u;
    } v;
    v.f = f;
    return v.u;
}

float fgl_bits_float(uint32_t u) {
    union {
        float f;
        uint32_t u;
    } v;
    v.u = u;
    return v.f;
}

#define PI 3.14159265f

float fgl_sqrt(float a) { return a > 0.0f ? __builtin_sqrtf(a) : 0.0f; }

float fgl_sin(float x) {
    float turns = x * (1.0f / (2.0f * PI));
    int k = (int)(turns + (turns >= 0.0f ? 0.5f : -0.5f));
    x -= (float)k * (2.0f * PI);
    if (x > PI / 2.0f) x = PI - x;
    if (x < -PI / 2.0f) x = -PI - x;
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

float fgl_cos(float x) { return fgl_sin(x + PI / 2.0f); }

void fgl_error(GLenum error) {
    if (CTX->error == GL_NO_ERROR) CTX->error = error;
}

GLenum glGetError(void) {
    GLenum e = CTX->error;
    CTX->error = GL_NO_ERROR;
    return e;
}

/* ---- Matrices ---------------------------------------------------------------- */

static void identity(float *m) {
    for (int i = 0; i < 16; ++i) m[i] = (i % 5) == 0 ? 1.0f : 0.0f;
}

/* r = a x b (column major). r may alias neither. */
static void multiply(float *r, const float *a, const float *b) {
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + row] * b[c * 4 + k];
            r[c * 4 + row] = s;
        }
}

static fgl_mat *top(void) {
    switch (CTX->matrix_mode) {
    case GL_PROJECTION: return &CTX->projection[CTX->proj_depth];
    case GL_TEXTURE: return &CTX->texture[CTX->tex_depth];
    default: return &CTX->modelview[CTX->mv_depth];
    }
}

static void matrix_changed(void) {
    CTX->dirty |= D_MATRIX;
    CTX->mvp_valid = 0;
}

static void exec_load(const float *m) {
    fgl_mat *t = top();
    for (int i = 0; i < 16; ++i) t->m[i] = m[i];
    matrix_changed();
}

static void exec_mult(const float *m) {
    fgl_mat *t = top();
    float r[16];
    multiply(r, t->m, m);
    for (int i = 0; i < 16; ++i) t->m[i] = r[i];
    matrix_changed();
}

static void exec_push(void) {
    uint32_t *depth, max;
    fgl_mat *stack;
    switch (CTX->matrix_mode) {
    case GL_PROJECTION: depth = &CTX->proj_depth, max = MAX_PROJECTION, stack = CTX->projection; break;
    case GL_TEXTURE: depth = &CTX->tex_depth, max = MAX_TEXTURE_STACK, stack = CTX->texture; break;
    default: depth = &CTX->mv_depth, max = MAX_MODELVIEW, stack = CTX->modelview; break;
    }
    if (*depth + 1u >= max) {
        fgl_error(GL_STACK_OVERFLOW);
        return;
    }
    stack[*depth + 1u] = stack[*depth];
    ++*depth;
}

static void exec_pop(void) {
    uint32_t *depth;
    switch (CTX->matrix_mode) {
    case GL_PROJECTION: depth = &CTX->proj_depth; break;
    case GL_TEXTURE: depth = &CTX->tex_depth; break;
    default: depth = &CTX->mv_depth; break;
    }
    if (!*depth) {
        fgl_error(GL_STACK_UNDERFLOW);
        return;
    }
    --*depth;
    matrix_changed();
}

/* mvp = viewport/depth-range adjust x projection x modelview. The VPU maps
 * NDC [-1, 1] onto the whole target and its depth range is [0, 1]
 * (spec_VPU.md §3.1), so glViewport and glDepthRange become a clip-space
 * scale and offset. */
/* r = a intersected with b (x, y, w, h); returns 0 when empty. */
static int intersect(GLint *r, const GLint *a, const GLint *b) {
    GLint x0 = a[0] > b[0] ? a[0] : b[0], y0 = a[1] > b[1] ? a[1] : b[1];
    GLint x1 = a[0] + a[2] < b[0] + b[2] ? a[0] + a[2] : b[0] + b[2];
    GLint y1 = a[1] + a[3] < b[1] + b[3] ? a[1] + a[3] : b[1] + b[3];
    r[0] = x0, r[1] = y0, r[2] = x1 > x0 ? x1 - x0 : 0, r[3] = y1 > y0 ? y1 - y0 : 0;
    return r[2] && r[3];
}

/* The viewport and depth range as a clip-space scale and offset inside the draw
 * rectangle, for the epilogue of GLSL vertex shaders. */
void fgl_clip_adjust(float *scale, float *offset) {
    fgl_update_matrices();
    float rx = (float)CTX->rect[0], ry = (float)CTX->rect[1];
    float w = (float)CTX->rect[2], h = (float)CTX->rect[3];
    float vx = (float)CTX->viewport[0] - rx, vy = (float)CTX->viewport[1] - ry;
    float vw = (float)CTX->viewport[2], vh = (float)CTX->viewport[3];
    float n = CTX->depth_range[0], f = CTX->depth_range[1];
    scale[0] = vw / w, offset[0] = (2.0f * vx + vw) / w - 1.0f;
    scale[1] = vh / h, offset[1] = (2.0f * vy + vh) / h - 1.0f;
    scale[2] = (f - n) * 0.5f, offset[2] = (f + n) * 0.5f;
    scale[3] = 1.0f, offset[3] = 0.0f;
}

/* The draw rectangle: viewport, screen and (when enabled) scissor box. */
static void update_rect(void) {
    fgl_context *c = CTX;
    GLint screen[4] = {0, 0, (GLint)c->width, (GLint)c->height};
    int ok = intersect(c->rect, c->viewport, screen);
    if (ok && (c->enables & E_SCISSOR_TEST)) ok = intersect(c->rect, c->rect, c->scissor);
    c->rect_empty = !ok;
    if (!ok) c->rect[0] = c->rect[1] = 0, c->rect[2] = (GLint)c->width, c->rect[3] = (GLint)c->height;
}

/* The clear rectangle: the scissor box when enabled, else the screen. Returns 0 when empty. */
int fgl_clear_rect(GLint *r) {
    fgl_context *c = CTX;
    GLint screen[4] = {0, 0, (GLint)c->width, (GLint)c->height};
    if (!(c->enables & E_SCISSOR_TEST)) {
        for (int i = 0; i < 4; ++i) r[i] = screen[i];
        return 1;
    }
    return intersect(r, c->scissor, screen);
}

void fgl_update_matrices(void) {
    if (CTX->mvp_valid) return;
    update_rect();
    /* The VPU maps NDC onto the target rectangle: the viewport becomes a scale and offset within it. */
    float rx = (float)CTX->rect[0], ry = (float)CTX->rect[1];
    float w = (float)CTX->rect[2], h = (float)CTX->rect[3];
    float vx = (float)CTX->viewport[0] - rx, vy = (float)CTX->viewport[1] - ry;
    float vw = (float)CTX->viewport[2], vh = (float)CTX->viewport[3];
    float n = CTX->depth_range[0], f = CTX->depth_range[1];
    float adjust[16], pm[16];
    identity(adjust);
    adjust[0] = vw / w;
    adjust[12] = (2.0f * vx + vw) / w - 1.0f;
    adjust[5] = vh / h;
    adjust[13] = (2.0f * vy + vh) / h - 1.0f;
    adjust[10] = (f - n) * 0.5f;
    adjust[14] = (f + n) * 0.5f;
    multiply(pm, adjust, CTX->projection[CTX->proj_depth].m);
    multiply(CTX->mvp.m, pm, CTX->modelview[CTX->mv_depth].m);
    CTX->mvp_valid = 1;
}

/* c0..c12: MVP rows, modelview rows, normal matrix rows, texture matrix rows 0 and 1. */
void fgl_matrix_constants(void) {
    fgl_update_matrices();
    const float *mvp = CTX->mvp.m, *mv = CTX->modelview[CTX->mv_depth].m, *tm = CTX->texture[CTX->tex_depth].m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            CTX->vsc[C_MVP + r][c] = mvp[c * 4 + r];
            CTX->vsc[C_MV + r][c] = mv[c * 4 + r];
        }
    /* Normal matrix: the inverse transpose of the upper 3x3, cofactors / det. */
    float a[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) a[r][c] = mv[c * 4 + r];
    float cof[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
            cof[r][c] = a[r1][c1] * a[r2][c2] - a[r1][c2] * a[r2][c1];
        }
    float det = a[0][0] * cof[0][0] + a[0][1] * cof[0][1] + a[0][2] * cof[0][2];
    float inv = (det > 1e-20f || det < -1e-20f) ? 1.0f / det : 0.0f;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) CTX->vsc[C_NRM + r][c] = inv != 0.0f ? cof[r][c] * inv : (r == c ? 1.0f : 0.0f);
        CTX->vsc[C_NRM + r][3] = 0.0f;
    }
    for (int r = 0; r < 2; ++r)
        for (int c = 0; c < 4; ++c) CTX->vsc[C_TEX + r][c] = tm[c * 4 + r];
}

static int is_identity(const float *m) {
    for (int i = 0; i < 16; ++i)
        if (m[i] != ((i % 5) == 0 ? 1.0f : 0.0f)) return 0;
    return 1;
}

int fgl_texture_matrix_identity(void) { return is_identity(CTX->texture[CTX->tex_depth].m); }

/* ---- Lighting ------------------------------------------------------------- */

static void normalize3(float *v) {
    float l = fgl_sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0.0f) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    }
}

static void set4(float *d, float a, float b, float c, float e) {
    d[0] = a;
    d[1] = b;
    d[2] = c;
    d[3] = e;
}

/* Lighting constants and the per-light key (gl_internal.h). Products of light
 * and material colours are made here unless GL_COLOR_MATERIAL tracks the
 * material term, in which case the vertex program multiplies by the colour. */
void fgl_lighting_constants(void) {
    uint32_t track = 0;
    if (CTX->enables & E_COLOR_MATERIAL) {
        switch (CTX->color_material_mode) {
        case GL_AMBIENT: track = VK_TRACK_AMB; break;
        case GL_DIFFUSE: track = VK_TRACK_DIF; break;
        case GL_SPECULAR: track = VK_TRACK_SPE; break;
        case GL_EMISSION: track = VK_TRACK_EMI; break;
        default: track = VK_TRACK_AMB | VK_TRACK_DIF; break;
        }
    }
    const fgl_material *m = &CTX->material;
    CTX->light_flags = track | (m->shininess <= 0.0f ? VK_SHIN_ZERO : 0u);
    float *base = CTX->vsc[C_BASE], *ambsum = CTX->vsc[C_AMBSUM];
    for (int c = 0; c < 4; ++c) {
        base[c] = (track & VK_TRACK_EMI) ? 0.0f : m->emission[c];
        if (!(track & VK_TRACK_AMB)) base[c] += CTX->light_model_ambient[c] * m->ambient[c];
        ambsum[c] = (track & VK_TRACK_AMB) ? CTX->light_model_ambient[c] : 0.0f;
    }
    for (int c = 0; c < 4; ++c) CTX->vsc[C_MAT_D][c] = m->diffuse[c];
    set4(CTX->vsc[C_SHIN], m->shininess, 0.0f, 0.0f, 0.0f);
    for (uint32_t i = 0; i < 8u; ++i) {
        float(*k)[4] = CTX->vsc + C_LIGHT + i * 8u;
        const fgl_light *l = &CTX->lights[i];
        uint8_t key = 0;
        if (CTX->enables & (E_LIGHT0 << i)) {
            for (int c = 0; c < 4; ++c) {
                k[L_AMB][c] = (track & VK_TRACK_AMB) ? l->ambient[c] : l->ambient[c] * m->ambient[c];
                k[L_DIF][c] = (track & VK_TRACK_DIF) ? l->diffuse[c] : l->diffuse[c] * m->diffuse[c];
                k[L_SPE][c] = (track & VK_TRACK_SPE) ? l->specular[c] : l->specular[c] * m->specular[c];
            }
            if (l->position[3] == 0.0f) {
                key = 1;
                float d[3] = {l->position[0], l->position[1], l->position[2]};
                normalize3(d);
                set4(k[L_POS], d[0], d[1], d[2], 0.0f);
                float hv[3] = {d[0], d[1], d[2] + 1.0f};
                normalize3(hv);
                set4(k[L_HALF], hv[0], hv[1], hv[2], 0.0f);
                /* A directional light's ambient term does not depend on the vertex. */
                for (int c = 0; c < 3; ++c) {
                    if (track & VK_TRACK_AMB) ambsum[c] += l->ambient[c];
                    else base[c] += k[L_AMB][c];
                }
            } else {
                key = 2;
                float w = l->position[3];
                set4(k[L_POS], l->position[0] / w, l->position[1] / w, l->position[2] / w, 1.0f);
                if (l->att[0] != 1.0f || l->att[1] != 0.0f || l->att[2] != 0.0f) key |= LK_ATT;
                if (l->spot_cutoff != 180.0f) {
                    float d[3] = {l->spot_dir[0], l->spot_dir[1], l->spot_dir[2]};
                    normalize3(d);
                    set4(k[L_SPOT], d[0], d[1], d[2], fgl_cos(l->spot_cutoff * (PI / 180.0f)));
                    key |= LK_SPOT;
                    if (l->spot_exponent != 0.0f) key |= LK_SPOT_EXP;
                }
                set4(k[L_ATT], l->att[0], l->att[1], l->att[2], l->spot_exponent);
            }
        }
        CTX->light_key[i] = key;
    }
}

static void exec_light(GLenum light, GLenum pname, const float *v) {
    if (light < GL_LIGHT0 || light > GL_LIGHT7) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    fgl_light *l = &CTX->lights[light - GL_LIGHT0];
    const float *mv = CTX->modelview[CTX->mv_depth].m;
    switch (pname) {
    case GL_AMBIENT: set4(l->ambient, v[0], v[1], v[2], v[3]); break;
    case GL_DIFFUSE: set4(l->diffuse, v[0], v[1], v[2], v[3]); break;
    case GL_SPECULAR: set4(l->specular, v[0], v[1], v[2], v[3]); break;
    case GL_POSITION: /* to eye space by the current modelview */
        for (int r = 0; r < 4; ++r) l->position[r] = mv[r] * v[0] + mv[4 + r] * v[1] + mv[8 + r] * v[2] + mv[12 + r] * v[3];
        break;
    case GL_SPOT_DIRECTION:
        for (int r = 0; r < 3; ++r) l->spot_dir[r] = mv[r] * v[0] + mv[4 + r] * v[1] + mv[8 + r] * v[2];
        break;
    case GL_SPOT_EXPONENT:
        if (v[0] < 0.0f || v[0] > 128.0f) goto bad_value;
        l->spot_exponent = v[0];
        break;
    case GL_SPOT_CUTOFF:
        if ((v[0] < 0.0f || v[0] > 90.0f) && v[0] != 180.0f) goto bad_value;
        l->spot_cutoff = v[0];
        break;
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
        if (v[0] < 0.0f) goto bad_value;
        l->att[pname - GL_CONSTANT_ATTENUATION] = v[0];
        break;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    CTX->dirty |= D_LIGHT;
    return;
bad_value:
    fgl_error(GL_INVALID_VALUE);
}

static void exec_light_model(GLenum pname, const float *v) {
    switch (pname) {
    case GL_LIGHT_MODEL_AMBIENT: set4(CTX->light_model_ambient, v[0], v[1], v[2], v[3]); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: CTX->local_viewer = v[0] != 0.0f; break;
    case GL_LIGHT_MODEL_TWO_SIDE: CTX->two_side = v[0] != 0.0f; break; /* accepted, one-sided */
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    CTX->dirty |= D_LIGHT;
}

/* One material for both faces (two-sided lighting is not implemented). */
static void exec_material(GLenum face, GLenum pname, const float *v) {
    fgl_material *m = &CTX->material;
    if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (face == GL_BACK) return;
    switch (pname) {
    case GL_AMBIENT: set4(m->ambient, v[0], v[1], v[2], v[3]); break;
    case GL_DIFFUSE: set4(m->diffuse, v[0], v[1], v[2], v[3]); break;
    case GL_SPECULAR: set4(m->specular, v[0], v[1], v[2], v[3]); break;
    case GL_EMISSION: set4(m->emission, v[0], v[1], v[2], v[3]); break;
    case GL_AMBIENT_AND_DIFFUSE:
        set4(m->ambient, v[0], v[1], v[2], v[3]);
        set4(m->diffuse, v[0], v[1], v[2], v[3]);
        break;
    case GL_SHININESS:
        if (v[0] < 0.0f || v[0] > 128.0f) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        m->shininess = v[0];
        break;
    case GL_COLOR_INDEXES: return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    CTX->dirty |= D_LIGHT;
}

static void exec_fog(GLenum pname, const float *v) {
    switch (pname) {
    case GL_FOG_MODE: {
        GLenum mode = (GLenum)(int)v[0];
        if (mode != GL_LINEAR && mode != GL_EXP && mode != GL_EXP2) {
            fgl_error(GL_INVALID_ENUM);
            return;
        }
        CTX->fog_mode = mode;
        break;
    }
    case GL_FOG_DENSITY:
        if (v[0] < 0.0f) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        CTX->fog_density = v[0];
        break;
    case GL_FOG_START: CTX->fog_start = v[0]; break;
    case GL_FOG_END: CTX->fog_end = v[0]; break;
    case GL_FOG_COLOR: set4(CTX->fog_color, v[0], v[1], v[2], v[3]); CTX->dirty |= D_FS; break;
    case GL_FOG_INDEX: return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    CTX->dirty |= D_FOG;
}

/* ---- Enables ---------------------------------------------------------------- */

static uint32_t enable_bit(GLenum cap) {
    switch (cap) {
    case GL_DEPTH_TEST: return E_DEPTH_TEST;
    case GL_CULL_FACE: return E_CULL_FACE;
    case GL_BLEND: return E_BLEND;
    case GL_TEXTURE_2D: return E_TEXTURE_2D;
    case GL_LIGHTING: return E_LIGHTING;
    case GL_FOG: return E_FOG;
    case GL_ALPHA_TEST: return E_ALPHA_TEST;
    case GL_COLOR_MATERIAL: return E_COLOR_MATERIAL;
    case GL_NORMALIZE: return E_NORMALIZE;
    case GL_RESCALE_NORMAL: return E_RESCALE_NORMAL;
    case GL_DITHER: return E_DITHER;
    case GL_SCISSOR_TEST: return E_SCISSOR_TEST;
    case GL_POLYGON_OFFSET_FILL: return E_POLYGON_OFFSET_FILL;
    case GL_LINE_SMOOTH: return E_LINE_SMOOTH;
    case GL_POINT_SMOOTH: return E_POINT_SMOOTH;
    case GL_POLYGON_SMOOTH: return E_POLYGON_SMOOTH;
    default:
        if (cap >= GL_LIGHT0 && cap <= GL_LIGHT7) return (uint32_t)E_LIGHT0 << (cap - GL_LIGHT0);
        return 0;
    }
}

/* Capabilities that are accepted and ignored (doc/spec_Foundation_gl.md). */
static int ignored_cap(GLenum cap) {
    return cap == GL_TEXTURE_1D || cap == GL_STENCIL_TEST || cap == GL_LINE_STIPPLE || cap == GL_POLYGON_STIPPLE ||
           cap == GL_COLOR_LOGIC_OP || cap == GL_INDEX_LOGIC_OP || cap == GL_AUTO_NORMAL ||
           (cap >= GL_TEXTURE_GEN_S && cap <= GL_TEXTURE_GEN_Q) || (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + 6u);
}

static void exec_enable(GLenum cap, int on) {
    uint32_t bit = enable_bit(cap);
    if (!bit) {
        if (!ignored_cap(cap)) fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (on ? (CTX->enables & bit) : !(CTX->enables & bit)) return;
    fgl_change();
    if (on) CTX->enables |= bit;
    else CTX->enables &= ~bit;
    if (bit & (E_LIGHTING | E_COLOR_MATERIAL | 0xFF0000u)) CTX->dirty |= D_LIGHT;
    if (bit == E_SCISSOR_TEST) matrix_changed();
}

GLuint fgl_IsEnabled(GLenum cap) {
    uint32_t bit = enable_bit(cap);
    if (!bit) {
        switch (cap) {
        case GL_VERTEX_ARRAY: return CTX->client_state & 1u;
        case GL_NORMAL_ARRAY: return CTX->client_state >> 1 & 1u;
        case GL_COLOR_ARRAY: return CTX->client_state >> 2 & 1u;
        case GL_TEXTURE_COORD_ARRAY: return CTX->client_state >> 3 & 1u;
        default:
            if (!ignored_cap(cap)) fgl_error(GL_INVALID_ENUM);
            return 0;
        }
    }
    return (CTX->enables & bit) != 0;
}

/* ---- Dispatch: one switch for the API and list replay ---------------------- */

static float F(uint32_t u) { return fgl_bits_float(u); }

static int blend_factor(GLenum f, int dst) {
    switch (f) {
    case GL_ZERO: case GL_ONE: case GL_SRC_ALPHA: case GL_ONE_MINUS_SRC_ALPHA: case GL_DST_ALPHA:
    case GL_ONE_MINUS_DST_ALPHA: return 1;
    case GL_SRC_COLOR: case GL_ONE_MINUS_SRC_COLOR: return dst;
    case GL_DST_COLOR: case GL_ONE_MINUS_DST_COLOR: case GL_SRC_ALPHA_SATURATE: return !dst;
    default: return 0;
    }
}

/* Operations allowed between glBegin and glEnd. */
static int inside_ok(uint32_t op) {
    return op == OP_VERTEX || op == OP_COLOR || op == OP_NORMAL || op == OP_TEXCOORD || op == OP_MATERIAL ||
           op == OP_CALL_LIST || op == OP_END;
}

void fgl_dispatch(uint32_t op, const uint32_t *a) {
    fgl_context *c = CTX;
    if (c->in_begin && !inside_ok(op)) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    float v[16];
    switch (op) {
    case OP_BEGIN: fgl_exec_begin(a[0]); return;
    case OP_END: fgl_exec_end(); return;
    case OP_VERTEX:
        for (int i = 0; i < 4; ++i) v[i] = F(a[i]);
        fgl_exec_vertex(v);
        return;
    case OP_COLOR:
        for (int i = 0; i < 4; ++i) c->color[i] = F(a[i]);
        return;
    case OP_NORMAL:
        for (int i = 0; i < 3; ++i) c->normal[i] = F(a[i]);
        return;
    case OP_TEXCOORD:
        for (int i = 0; i < 4; ++i) c->texcoord[i] = F(a[i]);
        return;
    case OP_ENABLE: exec_enable(a[0], 1); return;
    case OP_DISABLE: exec_enable(a[0], 0); return;
    case OP_MATRIX_MODE:
        if (a[0] != GL_MODELVIEW && a[0] != GL_PROJECTION && a[0] != GL_TEXTURE) fgl_error(GL_INVALID_ENUM);
        else c->matrix_mode = a[0];
        return;
    case OP_LOAD_IDENTITY:
        fgl_change();
        identity(v);
        exec_load(v);
        return;
    case OP_LOAD:
    case OP_MULT:
        fgl_change();
        for (int i = 0; i < 16; ++i) v[i] = F(a[i]);
        if (op == OP_LOAD) exec_load(v);
        else exec_mult(v);
        return;
    case OP_PUSH: exec_push(); return;
    case OP_POP: fgl_change(); exec_pop(); return;
    case OP_LIGHT:
    case OP_MATERIAL:
        for (int i = 0; i < 4; ++i) v[i] = F(a[2 + i]);
        fgl_change();
        if (op == OP_LIGHT) exec_light(a[0], a[1], v);
        else exec_material(a[0], a[1], v);
        return;
    case OP_LIGHT_MODEL:
    case OP_FOG:
        for (int i = 0; i < 4; ++i) v[i] = F(a[1 + i]);
        fgl_change();
        if (op == OP_FOG) exec_fog(a[0], v);
        else exec_light_model(a[0], v);
        return;
    case OP_COLOR_MATERIAL:
        if ((a[0] != GL_FRONT && a[0] != GL_BACK && a[0] != GL_FRONT_AND_BACK) ||
            (a[1] != GL_AMBIENT && a[1] != GL_DIFFUSE && a[1] != GL_SPECULAR && a[1] != GL_EMISSION &&
             a[1] != GL_AMBIENT_AND_DIFFUSE)) {
            fgl_error(GL_INVALID_ENUM);
            return;
        }
        fgl_change();
        c->color_material_face = a[0];
        c->color_material_mode = a[1];
        c->dirty |= D_LIGHT;
        return;
    case OP_SHADE_MODEL:
        if (a[0] != GL_FLAT && a[0] != GL_SMOOTH) fgl_error(GL_INVALID_ENUM);
        else if (c->shade_model != a[0]) fgl_change(), c->shade_model = a[0];
        return;
    case OP_CULL_FACE:
        if (a[0] != GL_FRONT && a[0] != GL_BACK && a[0] != GL_FRONT_AND_BACK) fgl_error(GL_INVALID_ENUM);
        else if (c->cull_face != a[0]) fgl_change(), c->cull_face = a[0];
        return;
    case OP_FRONT_FACE:
        if (a[0] != GL_CW && a[0] != GL_CCW) fgl_error(GL_INVALID_ENUM);
        else if (c->front_face != a[0]) fgl_change(), c->front_face = a[0];
        return;
    case OP_DEPTH_FUNC:
        if (a[0] < GL_NEVER || a[0] > GL_ALWAYS) fgl_error(GL_INVALID_ENUM);
        else if (c->depth_func != a[0]) fgl_change(), c->depth_func = a[0];
        return;
    case OP_DEPTH_MASK:
        if (c->depth_mask != (a[0] != 0)) fgl_change(), c->depth_mask = a[0] != 0;
        return;
    case OP_COLOR_MASK: {
        uint32_t m = (a[0] ? 1u : 0u) | (a[1] ? 2u : 0u) | (a[2] ? 4u : 0u) | (a[3] ? 8u : 0u);
        if (c->color_mask != m) fgl_change(), c->color_mask = m;
        return;
    }
    case OP_BLEND_FUNC:
        if (!blend_factor(a[0], 0) || !blend_factor(a[1], 1)) fgl_error(GL_INVALID_ENUM);
        else if (c->blend_src != a[0] || c->blend_dst != a[1]) fgl_change(), c->blend_src = a[0], c->blend_dst = a[1];
        return;
    case OP_ALPHA_FUNC: {
        float ref = F(a[1]);
        ref = ref < 0.0f ? 0.0f : ref > 1.0f ? 1.0f : ref;
        if (a[0] < GL_NEVER || a[0] > GL_ALWAYS) fgl_error(GL_INVALID_ENUM);
        else if (c->alpha_func != a[0] || c->alpha_ref != ref) {
            fgl_change();
            c->alpha_func = a[0];
            c->alpha_ref = ref;
            c->dirty |= D_FS;
        }
        return;
    }
    case OP_POLYGON_MODE:
        if ((a[0] != GL_FRONT && a[0] != GL_BACK && a[0] != GL_FRONT_AND_BACK) ||
            (a[1] != GL_POINT && a[1] != GL_LINE && a[1] != GL_FILL)) {
            fgl_error(GL_INVALID_ENUM);
            return;
        }
        fgl_change();
        if (a[0] != GL_BACK) c->polygon_mode[0] = a[1];
        if (a[0] != GL_FRONT) c->polygon_mode[1] = a[1];
        return;
    case OP_LINE_WIDTH:
    case OP_POINT_SIZE: {
        float s = F(a[0]);
        if (!(s > 0.0f)) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        fgl_change();
        if (op == OP_LINE_WIDTH) c->line_width = s;
        else c->point_size = s;
        return;
    }
    case OP_BIND_TEXTURE: fgl_exec_bind_texture(a[0], a[1]); return;
    case OP_TEX_PARAMETER:
    case OP_TEX_ENV:
        for (int i = 0; i < 4; ++i) v[i] = F(a[2 + i]);
        if (op == OP_TEX_PARAMETER) fgl_exec_tex_parameter(a[0], a[1], v);
        else fgl_exec_tex_env(a[0], a[1], v);
        return;
    case OP_CLEAR: fgl_exec_clear(a[0]); return;
    case OP_CLEAR_COLOR:
        for (int i = 0; i < 4; ++i) {
            float x = F(a[i]);
            c->clear_color[i] = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        }
        return;
    case OP_CLEAR_DEPTH: {
        float x = F(a[0]);
        c->clear_depth = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        return;
    }
    case OP_VIEWPORT:
        if ((int32_t)a[2] < 0 || (int32_t)a[3] < 0) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        fgl_change();
        for (int i = 0; i < 4; ++i) c->viewport[i] = (GLint)a[i];
        matrix_changed();
        return;
    case OP_DEPTH_RANGE:
        fgl_change();
        for (int i = 0; i < 2; ++i) {
            float x = F(a[i]);
            c->depth_range[i] = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        }
        matrix_changed();
        return;
    case OP_SCISSOR:
        if ((int32_t)a[2] < 0 || (int32_t)a[3] < 0) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        fgl_change();
        for (int i = 0; i < 4; ++i) c->scissor[i] = (GLint)a[i];
        matrix_changed();
        return;
    case OP_CALL_LIST: fgl_execute_list(a[0]); return;
    case OP_LIST_BASE: c->list_base = a[0]; return;
    case OP_HINT: return;
    default: fgl_error(GL_INVALID_OPERATION); return;
    }
}

void fgl_api(uint32_t op, uint32_t count, const uint32_t *args) {
    if (!CTX->open) return;
    if (fgl_record(op, count, args)) return;
    fgl_dispatch(op, args);
}

#define API(op, n, ...)                       \
    do {                                      \
        const uint32_t args_[n] = {__VA_ARGS__}; \
        fgl_api(op, n, args_);                \
    } while (0)
#define API0(op) fgl_api(op, 0, 0)
#define B(x) fgl_float_bits(x)

/* ---- API: primitives and vertex attributes ---------------------------------- */

void glBegin(GLenum mode) { API(OP_BEGIN, 1, mode); }
void glEnd(void) { API0(OP_END); }
void fgl_Vertex4(GLuint x, GLuint y, GLuint z, GLuint w) { API(OP_VERTEX, 4, x, y, z, w); }
void fgl_vertex_api(float x, float y, float z, float w) { fgl_Vertex4(B(x), B(y), B(z), B(w)); }
void glVertex2i(GLint x, GLint y) { fgl_vertex_api((float)x, (float)y, 0.0f, 1.0f); }
void glVertex3i(GLint x, GLint y, GLint z) { fgl_vertex_api((float)x, (float)y, (float)z, 1.0f); }
void glVertex2iv(const GLint *v) { glVertex2i(v[0], v[1]); }
void glVertex3iv(const GLint *v) { glVertex3i(v[0], v[1], v[2]); }
void glVertex2fv(const GLfloat *v) { fgl_vertex_api(v[0], v[1], 0.0f, 1.0f); }
void glVertex3fv(const GLfloat *v) { fgl_vertex_api(v[0], v[1], v[2], 1.0f); }
void glVertex4fv(const GLfloat *v) { fgl_vertex_api(v[0], v[1], v[2], v[3]); }

void fgl_Color4(GLuint r, GLuint g, GLuint b, GLuint a) { API(OP_COLOR, 4, r, g, b, a); }
void fgl_Color4ub(GLuint r, GLuint g, GLuint b, GLuint a) {
    fgl_Color4(B((float)(r & 255u) / 255.0f), B((float)(g & 255u) / 255.0f), B((float)(b & 255u) / 255.0f),
               B((float)(a & 255u) / 255.0f));
}
void glColor3fv(const GLfloat *v) { fgl_Color4(B(v[0]), B(v[1]), B(v[2]), B(1.0f)); }
void glColor4fv(const GLfloat *v) { fgl_Color4(B(v[0]), B(v[1]), B(v[2]), B(v[3])); }
void glColor3ubv(const GLubyte *v) { fgl_Color4ub(v[0], v[1], v[2], 255u); }
void glColor4ubv(const GLubyte *v) { fgl_Color4ub(v[0], v[1], v[2], v[3]); }

void fgl_Normal3(GLuint x, GLuint y, GLuint z) { API(OP_NORMAL, 3, x, y, z); }
void glNormal3fv(const GLfloat *v) { fgl_Normal3(B(v[0]), B(v[1]), B(v[2])); }

void fgl_TexCoord4(GLuint s, GLuint t, GLuint r, GLuint q) { API(OP_TEXCOORD, 4, s, t, r, q); }
void glTexCoord2fv(const GLfloat *v) { fgl_TexCoord4(B(v[0]), B(v[1]), 0u, B(1.0f)); }
void glTexCoord2i(GLint s, GLint t) { fgl_TexCoord4(B((float)s), B((float)t), 0u, B(1.0f)); }

void fgl_Rect(GLuint x1, GLuint y1, GLuint x2, GLuint y2) {
    glBegin(GL_POLYGON);
    fgl_Vertex4(x1, y1, 0u, B(1.0f));
    fgl_Vertex4(x2, y1, 0u, B(1.0f));
    fgl_Vertex4(x2, y2, 0u, B(1.0f));
    fgl_Vertex4(x1, y2, 0u, B(1.0f));
    glEnd();
}
void glRecti(GLint x1, GLint y1, GLint x2, GLint y2) { fgl_Rect(B((float)x1), B((float)y1), B((float)x2), B((float)y2)); }

/* ---- API: state ---------------------------------------------------------------- */

void glEnable(GLenum cap) { API(OP_ENABLE, 1, cap); }
void glDisable(GLenum cap) { API(OP_DISABLE, 1, cap); }
void glHint(GLenum target, GLenum mode) { API(OP_HINT, 2, target, mode); }
void glMatrixMode(GLenum mode) { API(OP_MATRIX_MODE, 1, mode); }
void glLoadIdentity(void) { API0(OP_LOAD_IDENTITY); }
void glPushMatrix(void) { API0(OP_PUSH); }
void glPopMatrix(void) { API0(OP_POP); }

static void matrix_api(uint32_t op, const float *m) {
    uint32_t a[16];
    for (int i = 0; i < 16; ++i) a[i] = B(m[i]);
    fgl_api(op, 16, a);
}
void glLoadMatrixf(const GLfloat *m) { matrix_api(OP_LOAD, m); }
void glMultMatrixf(const GLfloat *m) { matrix_api(OP_MULT, m); }

void fgl_Rotate(GLuint angle, GLuint x, GLuint y, GLuint z) {
    float axis[3] = {F(x), F(y), F(z)};
    float l = fgl_sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    float m[16];
    identity(m);
    if (l > 0.0f) {
        float ux = axis[0] / l, uy = axis[1] / l, uz = axis[2] / l, r = F(angle) * (PI / 180.0f);
        float co = fgl_cos(r), s = fgl_sin(r), t = 1.0f - co;
        m[0] = ux * ux * t + co, m[4] = ux * uy * t - uz * s, m[8] = ux * uz * t + uy * s;
        m[1] = uy * ux * t + uz * s, m[5] = uy * uy * t + co, m[9] = uy * uz * t - ux * s;
        m[2] = uz * ux * t - uy * s, m[6] = uz * uy * t + ux * s, m[10] = uz * uz * t + co;
    }
    matrix_api(OP_MULT, m);
}

void fgl_Translate(GLuint x, GLuint y, GLuint z) {
    float m[16];
    identity(m);
    m[12] = F(x), m[13] = F(y), m[14] = F(z);
    matrix_api(OP_MULT, m);
}

void fgl_Scale(GLuint x, GLuint y, GLuint z) {
    float m[16];
    identity(m);
    m[0] = F(x), m[5] = F(y), m[10] = F(z);
    matrix_api(OP_MULT, m);
}

void fgl_Frustum(const GLfloat *p) {
    float l = p[0], r = p[1], b = p[2], t = p[3], n = p[4], f = p[5];
    if (n <= 0.0f || f <= 0.0f || l == r || b == t || n == f) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    float m[16] = {0};
    m[0] = 2.0f * n / (r - l);
    m[5] = 2.0f * n / (t - b);
    m[8] = (r + l) / (r - l);
    m[9] = (t + b) / (t - b);
    m[10] = -(f + n) / (f - n);
    m[11] = -1.0f;
    m[14] = -2.0f * f * n / (f - n);
    matrix_api(OP_MULT, m);
}

void fgl_Ortho(const GLfloat *p) {
    float l = p[0], r = p[1], b = p[2], t = p[3], n = p[4], f = p[5];
    if (l == r || b == t || n == f) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    float m[16];
    identity(m);
    m[0] = 2.0f / (r - l);
    m[5] = 2.0f / (t - b);
    m[10] = -2.0f / (f - n);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = -(f + n) / (f - n);
    matrix_api(OP_MULT, m);
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { API(OP_VIEWPORT, 4, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h); }
void fgl_DepthRange(GLuint n, GLuint f) { API(OP_DEPTH_RANGE, 2, n, f); }
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { API(OP_SCISSOR, 4, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h); }
void glShadeModel(GLenum mode) { API(OP_SHADE_MODEL, 1, mode); }
void glCullFace(GLenum mode) { API(OP_CULL_FACE, 1, mode); }
void glFrontFace(GLenum mode) { API(OP_FRONT_FACE, 1, mode); }
void glDepthFunc(GLenum func) { API(OP_DEPTH_FUNC, 1, func); }
void fgl_DepthMask(GLuint flag) { API(OP_DEPTH_MASK, 1, flag); }
void fgl_ColorMask(GLuint r, GLuint g, GLuint b, GLuint a) { API(OP_COLOR_MASK, 4, r, g, b, a); }
void glBlendFunc(GLenum s, GLenum d) { API(OP_BLEND_FUNC, 2, s, d); }
void fgl_AlphaFunc(GLenum func, GLuint ref) { API(OP_ALPHA_FUNC, 2, func, ref); }
void glPolygonMode(GLenum face, GLenum mode) { API(OP_POLYGON_MODE, 2, face, mode); }
void fgl_LineWidth(GLuint w) { API(OP_LINE_WIDTH, 1, w); }
void fgl_PointSize(GLuint s) { API(OP_POINT_SIZE, 1, s); }
void glClear(GLbitfield mask) { API(OP_CLEAR, 1, mask); }
void fgl_ClearColor(GLuint r, GLuint g, GLuint b, GLuint a) { API(OP_CLEAR_COLOR, 4, r, g, b, a); }
void fgl_ClearDepth(GLuint d) { API(OP_CLEAR_DEPTH, 1, d); }
void glColorMaterial(GLenum face, GLenum mode) { API(OP_COLOR_MATERIAL, 2, face, mode); }

/* Parameters with 1 or 4 values: v is copied into 4 words. */
static uint32_t count_for(GLenum pname) {
    switch (pname) {
    case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION: case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE: case GL_LIGHT_MODEL_AMBIENT: case GL_FOG_COLOR: case GL_TEXTURE_ENV_COLOR:
    case GL_TEXTURE_BORDER_COLOR: return 4;
    case GL_SPOT_DIRECTION: case GL_COLOR_INDEXES: return 3;
    default: return 1;
    }
}

static void pack_f(uint32_t *out, GLenum pname, const GLfloat *v) {
    uint32_t n = count_for(pname);
    for (uint32_t i = 0; i < 4; ++i) out[i] = i < n ? B(v[i]) : 0u;
}

/* Integer colours map [-2^31, 2^31-1] to [-1, 1] (GL 1.1 §2.13); others convert directly. */
static void pack_i(uint32_t *out, GLenum pname, const GLint *v, int color) {
    uint32_t n = count_for(pname);
    for (uint32_t i = 0; i < 4; ++i) {
        float x = 0.0f;
        if (i < n) x = color && n == 4 ? (float)v[i] / 2147483647.0f : (float)v[i];
        out[i] = B(x);
    }
}

void glLightfv(GLenum light, GLenum pname, const GLfloat *v) {
    uint32_t a[6] = {light, pname};
    pack_f(a + 2, pname, v);
    fgl_api(OP_LIGHT, 6, a);
}
void glLightiv(GLenum light, GLenum pname, const GLint *v) {
    uint32_t a[6] = {light, pname};
    pack_i(a + 2, pname, v, pname != GL_POSITION);
    fgl_api(OP_LIGHT, 6, a);
}
void fgl_Lightf(GLenum light, GLenum pname, GLuint p) { API(OP_LIGHT, 6, light, pname, p, 0, 0, 0); }
void glLightModelfv(GLenum pname, const GLfloat *v) {
    uint32_t a[5] = {pname};
    pack_f(a + 1, pname, v);
    fgl_api(OP_LIGHT_MODEL, 5, a);
}
void glLightModeliv(GLenum pname, const GLint *v) {
    uint32_t a[5] = {pname};
    pack_i(a + 1, pname, v, 1);
    fgl_api(OP_LIGHT_MODEL, 5, a);
}
void fgl_LightModelf(GLenum pname, GLuint p) { API(OP_LIGHT_MODEL, 5, pname, p, 0, 0, 0); }
void glMaterialfv(GLenum face, GLenum pname, const GLfloat *v) {
    uint32_t a[6] = {face, pname};
    pack_f(a + 2, pname, v);
    fgl_api(OP_MATERIAL, 6, a);
}
void glMaterialiv(GLenum face, GLenum pname, const GLint *v) {
    uint32_t a[6] = {face, pname};
    pack_i(a + 2, pname, v, 1);
    fgl_api(OP_MATERIAL, 6, a);
}
void fgl_Materialf(GLenum face, GLenum pname, GLuint p) { API(OP_MATERIAL, 6, face, pname, p, 0, 0, 0); }
void glFogfv(GLenum pname, const GLfloat *v) {
    uint32_t a[5] = {pname};
    pack_f(a + 1, pname, v);
    fgl_api(OP_FOG, 5, a);
}
void glFogiv(GLenum pname, const GLint *v) {
    uint32_t a[5] = {pname};
    pack_i(a + 1, pname, v, pname == GL_FOG_COLOR);
    fgl_api(OP_FOG, 5, a);
}
void fgl_Fogf(GLenum pname, GLuint p) { API(OP_FOG, 5, pname, p, 0, 0, 0); }

void glGetLightfv(GLenum light, GLenum pname, GLfloat *v) {
    if (light < GL_LIGHT0 || light > GL_LIGHT7) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    const fgl_light *l = &CTX->lights[light - GL_LIGHT0];
    const float *s = 0;
    switch (pname) {
    case GL_AMBIENT: s = l->ambient; break;
    case GL_DIFFUSE: s = l->diffuse; break;
    case GL_SPECULAR: s = l->specular; break;
    case GL_POSITION: s = l->position; break;
    case GL_SPOT_DIRECTION: for (int i = 0; i < 3; ++i) v[i] = l->spot_dir[i]; return;
    case GL_SPOT_EXPONENT: v[0] = l->spot_exponent; return;
    case GL_SPOT_CUTOFF: v[0] = l->spot_cutoff; return;
    case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
        v[0] = l->att[pname - GL_CONSTANT_ATTENUATION];
        return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    for (int i = 0; i < 4; ++i) v[i] = s[i];
}

void glGetMaterialfv(GLenum face, GLenum pname, GLfloat *v) {
    (void)face;
    const fgl_material *m = &CTX->material;
    const float *s = 0;
    switch (pname) {
    case GL_AMBIENT: s = m->ambient; break;
    case GL_DIFFUSE: s = m->diffuse; break;
    case GL_SPECULAR: s = m->specular; break;
    case GL_EMISSION: s = m->emission; break;
    case GL_SHININESS: v[0] = m->shininess; return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
    for (int i = 0; i < 4; ++i) v[i] = s[i];
}

/* ---- Queries ------------------------------------------------------------------- */

/* Fills f (floats) or i (ints) and returns the value count; *is_int tells which. */
static int get_values(GLenum pname, float *f, GLint *i, int *is_int) {
    fgl_context *c = CTX;
    *is_int = 1;
    switch (pname) {
    case GL_MATRIX_MODE: i[0] = (GLint)c->matrix_mode; return 1;
    case GL_VIEWPORT: for (int k = 0; k < 4; ++k) i[k] = c->viewport[k]; return 4;
    case GL_SCISSOR_BOX: for (int k = 0; k < 4; ++k) i[k] = c->scissor[k]; return 4;
    case GL_MAX_VIEWPORT_DIMS: i[0] = (GLint)c->width, i[1] = (GLint)c->height; return 2;
    case GL_MAX_LIGHTS: i[0] = 8; return 1;
    case GL_MAX_CLIP_PLANES: i[0] = 0; return 1;
    case GL_MAX_TEXTURE_SIZE: i[0] = 1024; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: i[0] = MAX_MODELVIEW; return 1;
    case GL_MAX_PROJECTION_STACK_DEPTH: i[0] = MAX_PROJECTION; return 1;
    case GL_MAX_TEXTURE_STACK_DEPTH: i[0] = MAX_TEXTURE_STACK; return 1;
    case GL_MAX_LIST_NESTING: i[0] = 64; return 1;
    case GL_MODELVIEW_STACK_DEPTH: i[0] = (GLint)c->mv_depth + 1; return 1;
    case GL_PROJECTION_STACK_DEPTH: i[0] = (GLint)c->proj_depth + 1; return 1;
    case GL_TEXTURE_STACK_DEPTH: i[0] = (GLint)c->tex_depth + 1; return 1;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: i[0] = (c->flags & FNDGL_DITHER) ? 5 : 8; return 1;
    case GL_ALPHA_BITS: case GL_STENCIL_BITS: i[0] = 0; return 1;
    case GL_DEPTH_BITS: i[0] = 24; return 1;
    case GL_SUBPIXEL_BITS: i[0] = 4; return 1;
    case GL_DOUBLEBUFFER: i[0] = (c->flags & FNDGL_DOUBLE) != 0; return 1;
    case GL_DEPTH_FUNC: i[0] = (GLint)c->depth_func; return 1;
    case GL_DEPTH_WRITEMASK: i[0] = (GLint)c->depth_mask; return 1;
    case GL_COLOR_WRITEMASK: for (int k = 0; k < 4; ++k) i[k] = (GLint)(c->color_mask >> k & 1u); return 4;
    case GL_CULL_FACE_MODE: i[0] = (GLint)c->cull_face; return 1;
    case GL_FRONT_FACE: i[0] = (GLint)c->front_face; return 1;
    case GL_SHADE_MODEL: i[0] = (GLint)c->shade_model; return 1;
    case GL_POLYGON_MODE: i[0] = (GLint)c->polygon_mode[0], i[1] = (GLint)c->polygon_mode[1]; return 2;
    case GL_BLEND_SRC: i[0] = (GLint)c->blend_src; return 1;
    case GL_BLEND_DST: i[0] = (GLint)c->blend_dst; return 1;
    case GL_ALPHA_TEST_FUNC: i[0] = (GLint)c->alpha_func; return 1;
    case GL_COLOR_MATERIAL_FACE: i[0] = (GLint)c->color_material_face; return 1;
    case GL_COLOR_MATERIAL_PARAMETER: i[0] = (GLint)c->color_material_mode; return 1;
    case GL_FOG_MODE: i[0] = (GLint)c->fog_mode; return 1;
    case GL_TEXTURE_BINDING_2D: i[0] = (GLint)c->bound[c->active_unit]; return 1;
    case GL_ACTIVE_TEXTURE: i[0] = (GLint)(GL_TEXTURE0 + c->active_unit); return 1;
    case GL_CURRENT_PROGRAM: i[0] = (GLint)c->program; return 1;
    case GL_MAX_VERTEX_ATTRIBS: i[0] = VERTEX_ATTRIBS; return 1;
    case GL_MAX_TEXTURE_IMAGE_UNITS: case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: i[0] = TEXTURE_UNITS; return 1;
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: i[0] = 0; return 1;
    case GL_MAX_VARYING_VECTORS: i[0] = 8; return 1;
    case GL_MAX_VERTEX_UNIFORM_VECTORS: i[0] = 254; return 1;
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS: i[0] = 254; return 1;
    case GL_LIST_BASE: i[0] = (GLint)c->list_base; return 1;
    case GL_LIST_INDEX: i[0] = (GLint)c->compiling; return 1;
    case GL_LIST_MODE: i[0] = c->compiling ? (GLint)c->list_mode : 0; return 1;
    case GL_UNPACK_ALIGNMENT: i[0] = c->unpack_alignment; return 1;
    case GL_UNPACK_ROW_LENGTH: i[0] = c->unpack_row_length; return 1;
    case GL_UNPACK_SKIP_ROWS: i[0] = c->unpack_skip_rows; return 1;
    case GL_UNPACK_SKIP_PIXELS: i[0] = c->unpack_skip_pixels; return 1;
    case GL_PACK_ALIGNMENT: i[0] = c->pack_alignment; return 1;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: i[0] = (GLint)c->local_viewer; return 1;
    case GL_LIGHT_MODEL_TWO_SIDE: i[0] = (GLint)c->two_side; return 1;
    default: break;
    }
    *is_int = 0;
    const float *s = 0;
    int n = 4;
    switch (pname) {
    case GL_MODELVIEW_MATRIX: s = c->modelview[c->mv_depth].m, n = 16; break;
    case GL_PROJECTION_MATRIX: s = c->projection[c->proj_depth].m, n = 16; break;
    case GL_TEXTURE_MATRIX: s = c->texture[c->tex_depth].m, n = 16; break;
    case GL_CURRENT_COLOR: s = c->color; break;
    case GL_CURRENT_NORMAL: s = c->normal, n = 3; break;
    case GL_CURRENT_TEXTURE_COORDS: s = c->texcoord; break;
    case GL_COLOR_CLEAR_VALUE: s = c->clear_color; break;
    case GL_FOG_COLOR: s = c->fog_color; break;
    case GL_LIGHT_MODEL_AMBIENT: s = c->light_model_ambient; break;
    case GL_DEPTH_RANGE: s = c->depth_range, n = 2; break;
    case GL_DEPTH_CLEAR_VALUE: f[0] = c->clear_depth; return 1;
    case GL_ALPHA_TEST_REF: f[0] = c->alpha_ref; return 1;
    case GL_LINE_WIDTH: f[0] = c->line_width; return 1;
    case GL_POINT_SIZE: f[0] = c->point_size; return 1;
    case GL_FOG_DENSITY: f[0] = c->fog_density; return 1;
    case GL_FOG_START: f[0] = c->fog_start; return 1;
    case GL_FOG_END: f[0] = c->fog_end; return 1;
    default: {
        uint32_t bit = enable_bit(pname);
        if (bit || pname == GL_VERTEX_ARRAY || pname == GL_NORMAL_ARRAY || pname == GL_COLOR_ARRAY ||
            pname == GL_TEXTURE_COORD_ARRAY) {
            *is_int = 1;
            i[0] = (GLint)fgl_IsEnabled(pname);
            return 1;
        }
        fgl_error(GL_INVALID_ENUM);
        return 0;
    }
    }
    for (int k = 0; k < n; ++k) f[k] = s[k];
    return n;
}

void glGetIntegerv(GLenum pname, GLint *params) {
    float f[16];
    GLint i[16];
    int is_int, n = get_values(pname, f, i, &is_int);
    for (int k = 0; k < n; ++k) {
        if (is_int) params[k] = i[k];
        else params[k] = (GLint)(f[k] + (f[k] >= 0.0f ? 0.5f : -0.5f));
    }
}

void glGetFloatv(GLenum pname, GLfloat *params) {
    float f[16];
    GLint i[16];
    int is_int, n = get_values(pname, f, i, &is_int);
    for (int k = 0; k < n; ++k) params[k] = is_int ? (float)i[k] : f[k];
}

GLuint fgl_GetFloatn(GLenum pname, GLfloat *params) {
    float f[16];
    GLint i[16];
    int is_int, n = get_values(pname, f, i, &is_int);
    for (int k = 0; k < n; ++k) params[k] = is_int ? (float)i[k] : f[k];
    return (GLuint)n;
}

void fgl_GetBooleanv(GLenum pname, GLubyte *params) {
    float f[16];
    GLint i[16];
    int is_int, n = get_values(pname, f, i, &is_int);
    for (int k = 0; k < n; ++k) params[k] = is_int ? i[k] != 0 : f[k] != 0.0f;
}

const GLubyte *glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)"CPT32 Foundation";
    case GL_RENDERER: return (const GLubyte *)"VPU v2 (libgl)";
    case GL_VERSION: return (const GLubyte *)"1.1 Foundation-libgl-1.0";
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte *)"OpenGL ES GLSL ES 1.00 Foundation-libgl";
    case GL_EXTENSIONS:
        return (const GLubyte *)"GL_EXT_bgra GL_EXT_texture_edge_clamp GL_SGIS_texture_edge_clamp "
                                "GL_ARB_texture_mirrored_repeat GL_SGIS_generate_mipmap GL_EXT_rescale_normal";
    default: fgl_error(GL_INVALID_ENUM); return 0;
    }
}

/* ---- Display lists --------------------------------------------------------------- */

int fgl_record(uint32_t op, uint32_t count, const uint32_t *args) {
    fgl_context *c = CTX;
    if (!c->compiling) return 0;
    fgl_list *l = &c->lists[c->compiling];
    if (l->count + count + 1u > l->capacity) {
        uint32_t cap = l->capacity ? l->capacity * 2u : 256u;
        while (cap < l->count + count + 1u) cap *= 2u;
        uint32_t *ops = fnd_mem_alloc(cap * 4u);
        if (!ops) {
            fgl_error(GL_OUT_OF_MEMORY);
            return c->list_mode == GL_COMPILE;
        }
        for (uint32_t i = 0; i < l->count; ++i) ops[i] = l->ops[i];
        if (l->ops) fnd_mem_free(l->ops);
        l->ops = ops;
        l->capacity = cap;
    }
    l->ops[l->count++] = op | count << 16;
    for (uint32_t i = 0; i < count; ++i) l->ops[l->count++] = args[i];
    return c->list_mode == GL_COMPILE;
}

void fgl_execute_list(GLuint name) {
    fgl_context *c = CTX;
    if (!name || name >= MAX_LISTS || !c->lists[name].defined || c->call_depth >= 64u) return;
    ++c->call_depth;
    const fgl_list *l = &c->lists[name];
    for (uint32_t i = 0; i < l->count;) {
        uint32_t header = l->ops[i], count = header >> 16;
        uint32_t args[16];
        for (uint32_t k = 0; k < count && k < 16u; ++k) args[k] = l->ops[i + 1u + k];
        fgl_dispatch(header & 0xFFFFu, args);
        i += 1u + count;
    }
    --c->call_depth;
}

static void free_list(GLuint name) {
    fgl_list *l = &CTX->lists[name];
    if (l->ops) fnd_mem_free(l->ops);
    l->ops = 0;
    l->count = l->capacity = 0;
    l->defined = 0;
}

GLuint glGenLists(GLsizei range) {
    if (!CTX->open) return 0;
    if (range < 0) {
        fgl_error(GL_INVALID_VALUE);
        return 0;
    }
    if (!range) return 0;
    uint32_t run = 0;
    for (uint32_t name = 1; name < MAX_LISTS; ++name) {
        run = CTX->lists[name].defined ? 0 : run + 1u;
        if (run == (uint32_t)range) {
            uint32_t first = name + 1u - run;
            /* Reserve: an empty defined list. */
            for (uint32_t k = first; k <= name; ++k) CTX->lists[k].defined = 1;
            return first;
        }
    }
    fgl_error(GL_OUT_OF_MEMORY);
    return 0;
}

void glNewList(GLuint list, GLenum mode) {
    if (!CTX->open) return;
    if (!list || list >= MAX_LISTS) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (CTX->compiling || CTX->in_begin) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    free_list(list);
    CTX->compiling = list;
    CTX->list_mode = mode;
}

void glEndList(void) {
    if (!CTX->compiling) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    CTX->lists[CTX->compiling].defined = 1;
    CTX->compiling = 0;
}

void glCallList(GLuint list) { API(OP_CALL_LIST, 1, list); }

void glCallLists(GLsizei n, GLenum type, const GLvoid *lists) {
    const uint8_t *p = lists;
    for (GLsizei k = 0; k < n; ++k) {
        uint32_t name;
        switch (type) {
        case GL_BYTE: name = (uint32_t)(int32_t)(int8_t)p[k]; break;
        case GL_UNSIGNED_BYTE: name = p[k]; break;
        case GL_SHORT: name = (uint32_t)(int32_t)((const int16_t *)lists)[k]; break;
        case GL_UNSIGNED_SHORT: name = ((const uint16_t *)lists)[k]; break;
        case GL_INT: case GL_UNSIGNED_INT: name = ((const uint32_t *)lists)[k]; break;
        case GL_FLOAT: name = (uint32_t)((const float *)lists)[k]; break;
        default: fgl_error(GL_INVALID_ENUM); return;
        }
        glCallList(CTX->list_base + name);
    }
}

void glDeleteLists(GLuint list, GLsizei range) {
    if (!CTX->open) return;
    if (range < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei k = 0; k < range; ++k) {
        GLuint name = list + (GLuint)k;
        if (name && name < MAX_LISTS && name != CTX->compiling) free_list(name);
    }
}

void glListBase(GLuint base) { API(OP_LIST_BASE, 1, base); }

GLuint fgl_IsList(GLuint list) { return CTX->open && list && list < MAX_LISTS && CTX->lists[list].defined; }

void fgl_free_lists(void) {
    if (!CTX->lists) return;
    for (GLuint name = 1; name < MAX_LISTS; ++name) free_list(name);
}
