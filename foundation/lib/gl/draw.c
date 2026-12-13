/* libgl drawing (doc/spec_Foundation_gl.md §4): primitive assembly, the
 * vertex batch, VPU state sync and the command stream. */
#include "gl_internal.h"

#define VS_ID_BASE 0x474C0000u
#define FS_ID_BASE 0x474C0100u
#define MAX_COMMAND_WORDS (FND_IPC_MAX_DATA / 4u)

/* ---- Command stream ----------------------------------------------------------- */

static void device_failed(fnd_status st) {
    (void)st;
    fgl_error(GL_OUT_OF_MEMORY); /* a driver refusal: GL has no better error */
}

void fgl_submit(void) {
    fgl_context *c = CTX;
    uint32_t sent = 0;
    while (sent < c->cmd_count) {
        uint32_t done = 0;
        fnd_status st = fnd_vpu_submit(c->vpu, c->cmd + sent, c->cmd_count - sent, &done);
        sent += done;
        if (st == FND_E_WOULD_BLOCK || (st == FND_OK && !done)) {
            (void)fnd_vpu_wait_idle(c->vpu, FND_FOREVER); /* the FIFO is full */
            continue;
        }
        if (st != FND_OK) {
            device_failed(st);
            break;
        }
    }
    c->cmd_count = 0;
}

void fgl_cmd(const uint32_t *words, uint32_t count) {
    fgl_context *c = CTX;
    if (count > MAX_COMMAND_WORDS) { /* only SHADER_UPLOAD of a long VSIv2 program */
        fgl_submit();
        fnd_status st = fnd_vpu_upload(c->vpu, words, count);
        if (st != FND_OK) device_failed(st);
        return;
    }
    if (c->cmd_count + count > sizeof c->cmd / 4u) fgl_submit();
    for (uint32_t i = 0; i < count; ++i) c->cmd[c->cmd_count++] = words[i];
}

void fgl_wait_idle(void) {
    fgl_submit();
    (void)fnd_vpu_wait_idle(CTX->vpu, FND_FOREVER);
}

void fgl_change(void) {
    if (CTX->batch_count) fgl_flush_batch();
}

void fgl_reset_vpu_state(void) {
    fgl_context *c = CTX;
    for (int i = 0; i < 8; ++i) c->sent_state[i] = ~0u;
    c->sent_blend[0] = c->sent_blend[1] = ~0u;
    c->sent_sampler[0] = c->sent_sampler[1] = ~0u;
    c->sent_layout = 0;
    c->sent_rect[2] = -1;
    c->constants_owner = 0;
    c->dummy_registered = 0;
    c->vs_valid = c->fs_valid = 0;
    c->vs_current = c->fs_current = ~0u;
    if (c->textures)
        for (GLuint n = 0; n < MAX_TEXTURES; ++n) c->textures[n].registered = 0;
    c->dirty |= D_MATRIX | D_LIGHT | D_FOG | D_FS | D_FIXED;
}

static void set_state(uint32_t id, uint32_t value) {
    if (CTX->sent_state[id] == value) return;
    uint32_t w[3] = {FND_VPU_OP_SET_STATE | 2u, id, value};
    fgl_cmd(w, 3);
    CTX->sent_state[id] = value;
}

int fgl_send_rect(const GLint *r) {
    fgl_context *c = CTX;
    if (c->sent_rect[0] == r[0] && c->sent_rect[1] == r[1] && c->sent_rect[2] == r[2] && c->sent_rect[3] == r[3])
        return 1;
    fgl_submit(); /* the driver queues SET_TARGET after what was sent */
    int whole = r[0] == 0 && r[1] == 0 && r[2] == (GLint)c->width && r[3] == (GLint)c->height;
    uint32_t top = c->height - (uint32_t)(r[1] + r[3]);
    for (;;) {
        fnd_status st = whole ? fnd_vpu_set_rect(c->vpu, 0, 0, 0, 0)
                              : fnd_vpu_set_rect(c->vpu, (uint32_t)r[0], top, (uint32_t)r[2], (uint32_t)r[3]);
        if (st == FND_E_WOULD_BLOCK) {
            (void)fnd_vpu_wait_idle(c->vpu, FND_FOREVER);
            continue;
        }
        if (st != FND_OK) {
            device_failed(st);
            c->sent_rect[2] = -1;
            return 0;
        }
        break;
    }
    for (int i = 0; i < 4; ++i) c->sent_rect[i] = r[i];
    return 1;
}

/* SET_CONST of n registers from first of a constant shadow. */
static void send_constants(uint32_t stage, uint32_t first, uint32_t n, const float (*regs)[4]) {
    uint32_t w[4 + 16 * 4];
    while (n) {
        uint32_t k = n > 16u ? 16u : n;
        w[0] = FND_VPU_OP_SET_CONST | (3u + k * 4u);
        w[1] = stage;
        w[2] = first;
        w[3] = k;
        for (uint32_t r = 0; r < k; ++r)
            for (uint32_t i = 0; i < 4u; ++i) w[4 + r * 4u + i] = fgl_float_bits(regs[first + r][i]);
        fgl_cmd(w, 4u + k * 4u);
        first += k;
        n -= k;
    }
}

/* ---- Programs ---------------------------------------------------------------------- */

static int same_vs(const fgl_vs_key *a, const fgl_vs_key *b) {
    if (a->flags != b->flags) return 0;
    for (int i = 0; i < 8; ++i)
        if (a->light[i] != b->light[i]) return 0;
    return 1;
}

static int upload(uint32_t id, uint32_t stage, fgl_program *p) {
    uint32_t limit = stage == 0u ? (CTX->info.limits >> 24) * 4u : (CTX->info.limits >> 16 & 255u) * 4u;
    uint32_t isa = 0;
    if (p->count > limit) {
        if (stage != 0u || !(CTX->info.caps & FND_VPU_CAPS_VSIV2) || p->count > 256u) return 0;
        isa = 1u; /* VSIv2 admits 256 vertex instructions (spec_VPU.md §11.14) */
    }
    /* The program words follow a 4-word header: shift them in place. */
    uint32_t n = p->count * 4u;
    static uint32_t words[4 + 256 * 4];
    words[0] = FND_VPU_OP_SHADER_UPLOAD | (3u + n);
    words[1] = id;
    words[2] = stage | isa << 8;
    words[3] = p->count;
    for (uint32_t i = 0; i < n; ++i) words[4 + i] = p->words[i];
    fgl_cmd(words, 4u + n);
    return 1;
}

/* Selects (building and uploading on a miss) the programs for the keys. */
static int select_programs(const fgl_vs_key *vk, uint32_t fk) {
    fgl_context *c = CTX;
    uint32_t vs = ~0u, fs = ~0u;
    for (uint32_t s = 0; s < MAX_PROGRAMS; ++s)
        if ((c->vs_valid >> s & 1u) && same_vs(&c->vs_keys[s], vk)) vs = s;
    for (uint32_t s = 0; s < MAX_PROGRAMS; ++s)
        if ((c->fs_valid >> s & 1u) && c->fs_keys[s] == fk) fs = s;
    if (vs == ~0u) {
        vs = c->vs_next++ % MAX_PROGRAMS;
        c->vs_valid &= ~(1u << vs);
        if (!fgl_build_vs(vk, &c->scratch) || !upload(VS_ID_BASE + vs, 0, &c->scratch)) return 0;
        c->vs_keys[vs] = *vk;
        c->vs_valid |= 1u << vs;
        if (c->vs_current == vs) c->vs_current = ~0u;
    }
    if (fs == ~0u) {
        fs = c->fs_next++ % MAX_PROGRAMS;
        c->fs_valid &= ~(1u << fs);
        if (!fgl_build_fs(fk, &c->scratch) || !upload(FS_ID_BASE + fs, 1, &c->scratch)) return 0;
        c->fs_keys[fs] = fk;
        c->fs_valid |= 1u << fs;
        if (c->fs_current == fs) c->fs_current = ~0u;
    }
    if (c->vs_current != vs || c->fs_current != fs) {
        uint32_t w[3] = {FND_VPU_OP_SET_SHADER | 2u, VS_ID_BASE + vs, FS_ID_BASE + fs};
        fgl_cmd(w, 3);
        c->vs_current = vs;
        c->fs_current = fs;
    }
    return 1;
}

/* ---- State sync -------------------------------------------------------------------- */

static uint32_t depth_func(GLenum f) {
    switch (f) {
    case GL_NEVER: return 0;
    case GL_LESS: return 1;
    case GL_LEQUAL: return 2;
    case GL_EQUAL: return 3;
    case GL_GEQUAL: return 4;
    case GL_GREATER: return 5;
    default: return 6; /* ALWAYS; NOTEQUAL has no VPU function (doc) */
    }
}

static uint32_t blend_code(GLenum f) {
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return 2;
    case GL_ONE_MINUS_SRC_COLOR: return 3;
    case GL_DST_COLOR: return 4;
    case GL_ONE_MINUS_DST_COLOR: return 5;
    case GL_SRC_ALPHA: return 6;
    case GL_ONE_MINUS_SRC_ALPHA: return 7;
    case GL_DST_ALPHA: return 8;
    case GL_ONE_MINUS_DST_ALPHA: return 9;
    default: return 14; /* SRC_ALPHA_SATURATE */
    }
}

static uint32_t fog_bits(void) {
    if (!(CTX->enables & E_FOG)) return 0;
    switch (CTX->fog_mode) {
    case GL_LINEAR: return 1;
    case GL_EXP: return 2;
    default: return 3;
    }
}

static void fog_constants(void) {
    fgl_context *c = CTX;
    float range = c->fog_end - c->fog_start;
    float scale = range != 0.0f ? 1.0f / range : 0.0f;
    float *f = c->vsc[C_FOG];
    f[0] = c->fog_end * scale;
    f[1] = scale;
    f[2] = -c->fog_density * 1.44269504f;
    f[3] = c->fog_density;
}

#define DUMMY_TEXTURE_ID 0x474C3000u

void fgl_bind_unit(uint32_t unit, fgl_texture *t) {
    fgl_context *c = CTX;
    uint32_t id, mode = 0x05u; /* clamp, nearest */
    if (t) {
        uint32_t levels = fgl_texture_levels(t);
        id = fgl_texture_id((GLuint)(t - c->textures));
        if (t->registered != levels) {
            uint32_t w[7] = {FND_VPU_OP_SET_TEXTURE | 6u, id, t->base, 1u, t->width, t->height, levels};
            fgl_cmd(w, 7);
            t->registered = levels;
        }
        mode = fgl_sampler_mode(t);
    } else { /* an incomplete texture samples (0, 0, 0, 1) */
        id = DUMMY_TEXTURE_ID;
        if (!c->dummy_registered) {
            uint32_t w[7] = {FND_VPU_OP_SET_TEXTURE | 6u, id, c->dummy_texture, 1u, 1u, 1u, 1u};
            fgl_cmd(w, 7);
            c->dummy_registered = 1;
        }
    }
    if (unit == 0 && c->sent_sampler[0] == id && c->sent_sampler[1] == mode) return;
    uint32_t w[4] = {FND_VPU_OP_SET_SAMPLER | 3u, unit, id, mode};
    fgl_cmd(w, 4);
    if (unit == 0) c->sent_sampler[0] = id, c->sent_sampler[1] = mode;
}

void fgl_fragment_state(int cull) {
    fgl_context *c = CTX;
    int depth = (c->enables & E_DEPTH_TEST) != 0;
    set_state(2, cull ? 1u : 0u);
    set_state(3, depth ? 1u : 0u);
    set_state(4, depth_func(c->depth_func));
    set_state(5, depth && c->depth_mask ? 1u : 0u);
    set_state(6, c->color_mask & 7u); /* alpha is never written: the plane stays opaque */
    set_state(7, (c->flags & FNDGL_DITHER) ? 0u : 1u);
    uint32_t blend = (c->enables & E_BLEND) ? 1u : 0u;
    uint32_t eq = blend_code(c->blend_src) | blend_code(c->blend_dst) << 4;
    if (c->sent_blend[0] != blend || c->sent_blend[1] != eq) {
        /* Alpha keeps the destination: the framebuffer has no alpha (doc). */
        uint32_t w[5] = {FND_VPU_OP_SET_BLEND | 4u, blend, eq, 0u | 1u << 4, 0};
        fgl_cmd(w, 5);
        c->sent_blend[0] = blend;
        c->sent_blend[1] = eq;
    }
}

/* Copies vertices into the heap ring and draws them as a triangle list. */
int fgl_ring_draw(const void *vertices, uint32_t count, uint32_t stride) {
    fgl_context *c = CTX;
    uint32_t bytes = count * stride;
    if (c->ring_pos + bytes > c->heap_ring) {
        fgl_wait_idle(); /* queued draws still read the start of the ring */
        c->ring_pos = 0;
    }
    if (fnd_vpu_heap_write(c->vpu, c->ring_pos, vertices, bytes) != FND_OK) {
        fgl_error(GL_OUT_OF_MEMORY);
        return 0;
    }
    uint32_t w[6] = {FND_VPU_OP_DRAW_V2 | 5u, c->ring_pos, count, 0xFFFFFFFFu, 0u, 0u};
    fgl_cmd(w, 6);
    c->ring_pos += bytes;
    return 1;
}

/* Sends everything the batch needs. Returns 0 when it cannot be drawn. */
static int sync(int pre) {
    fgl_context *c = CTX;
    fgl_texture *t = fgl_bound_texture();
    uint32_t fog = fog_bits();
    int lit = !pre && (c->enables & E_LIGHTING);
    fgl_update_matrices(); /* and the target rectangle */
    if (!fgl_send_rect(c->rect)) return 0;
    if (c->constants_owner) { /* a GLSL program overwrote them */
        c->dirty |= D_MATRIX | D_LIGHT | D_FOG | D_FS | D_FIXED;
        c->constants_owner = 0;
    }

    if (c->dirty & D_FIXED) {
        float *k = c->vsc[C_K];
        k[0] = 0.0f, k[1] = 1.0f, k[2] = 0.5f, k[3] = -1.44269504f;
        float *z = c->vsc[C_Z];
        z[0] = 0.0f, z[1] = 0.0f, z[2] = 1.0f, z[3] = 0.0f;
        send_constants(0, C_K, 1, c->vsc);
        send_constants(0, C_Z, 1, c->vsc);
        c->dirty &= ~(uint32_t)D_FIXED;
    }
    if (c->dirty & D_MATRIX) {
        fgl_matrix_constants();
        send_constants(0, C_MVP, 13, c->vsc);
        c->dirty &= ~(uint32_t)D_MATRIX;
    }
    if (c->dirty & D_FOG) {
        fog_constants();
        send_constants(0, C_FOG, 1, c->vsc);
        c->dirty &= ~(uint32_t)D_FOG;
    }
    if (lit && (c->dirty & D_LIGHT)) {
        fgl_lighting_constants();
        send_constants(0, C_BASE, 2, c->vsc);
        send_constants(0, C_MAT_D, 1, c->vsc);
        send_constants(0, C_SHIN, 1, c->vsc);
        for (uint32_t i = 0; i < 8u; ++i)
            if (c->light_key[i]) send_constants(0, C_LIGHT + i * 8u, 7, c->vsc);
        c->dirty &= ~(uint32_t)D_LIGHT;
    }
    if (c->dirty & D_FS) {
        for (int i = 0; i < 4; ++i) {
            c->fsc[F_ENV][i] = c->env_color[i];
            c->fsc[F_FOG][i] = c->fog_color[i];
        }
        c->fsc[F_K][0] = c->alpha_ref, c->fsc[F_K][1] = 0.5f, c->fsc[F_K][2] = 0.0f, c->fsc[F_K][3] = 1.0f;
        send_constants(1, 0, FS_CONSTANTS, c->fsc);
        c->dirty &= ~(uint32_t)D_FS;
    }

    fgl_vs_key vk;
    vk.flags = fog << VK_FOG_SHIFT;
    for (int i = 0; i < 8; ++i) vk.light[i] = 0;
    if (pre) vk.flags |= VK_PRE;
    if (lit) {
        vk.flags |= VK_LIGHTING | c->light_flags;
        if (c->enables & (E_NORMALIZE | E_RESCALE_NORMAL)) vk.flags |= VK_NORMALIZE;
        if (c->local_viewer) vk.flags |= VK_LOCAL_VIEWER;
        for (int i = 0; i < 8; ++i) vk.light[i] = c->light_key[i];
    }
    uint32_t fk = (c->enables & E_ALPHA_TEST) ? (c->alpha_func - GL_NEVER) << FK_ALPHA_SHIFT : 7u << FK_ALPHA_SHIFT;
    if (fog) fk |= FK_FOG;
    if (t) {
        vk.flags |= VK_TEX;
        if (fgl_texture_matrix_identity()) vk.flags |= VK_TEX_IDENTITY;
        uint32_t env;
        switch (c->env_mode) {
        case GL_REPLACE: env = 1; break;
        case GL_DECAL: env = 2; break;
        case GL_BLEND: env = 3; break;
        case GL_ADD: env = 4; break;
        default: env = 0; break;
        }
        fk |= FK_TEX | env << FK_ENV_SHIFT | t->base_format;
    }
    if (!select_programs(&vk, fk)) {
        fgl_error(GL_OUT_OF_MEMORY); /* the program is longer than the VPU admits */
        return 0;
    }

    if (t) fgl_bind_unit(0, t);
    fgl_fragment_state(!pre && (c->enables & E_CULL_FACE));
    if (!c->sent_layout) {
        static const uint32_t layout[] = {FND_VPU_OP_SET_ATTR_LAYOUT | 14u, FGL_STRIDE, 4u,
                                          0u, 0x40u, 0u,   /* position F32 x4 */
                                          1u, 0x41u, 28u,  /* colour U8N x4 */
                                          2u, 0x30u, 16u,  /* normal F32 x3 */
                                          3u, 0x20u, 32u}; /* texture coordinate F32 x2 */
        fgl_cmd(layout, sizeof layout / 4u);
        c->sent_layout = 1;
    }
    return 1;
}

/* ---- Batch -------------------------------------------------------------------------- */

void fgl_flush_batch(void) {
    fgl_context *c = CTX;
    uint32_t n = c->batch_count;
    if (!n) return;
    c->batch_count = 0;
    fgl_update_matrices();
    if (c->rect_empty) return; /* the viewport or scissor box is empty */
    if (!sync(c->batch_kind == BATCH_PRE)) return;
    (void)fgl_ring_draw(c->batch, n, FGL_STRIDE);
}

static fgl_vertex *reserve(uint32_t kind, uint32_t n) {
    fgl_context *c = CTX;
    if (c->batch_kind != kind || c->batch_count + n > BATCH_VERTICES) {
        fgl_flush_batch();
        c->batch_kind = kind;
    }
    fgl_vertex *v = c->batch + c->batch_count;
    c->batch_count += n;
    return v;
}

/* ---- Primitives --------------------------------------------------------------------- */

static void fill_tri(const fgl_vertex *a, const fgl_vertex *b, const fgl_vertex *c) {
    fgl_context *x = CTX;
    if ((x->enables & E_CULL_FACE) && x->cull_face == GL_FRONT_AND_BACK) return;
    /* The VPU culls clockwise triangles (front = counter-clockwise in NDC):
     * swap the winding for glFrontFace(GL_CW) and glCullFace(GL_FRONT). */
    int swap = (x->front_face == GL_CW) != (x->cull_face == GL_FRONT);
    fgl_vertex *v = reserve(BATCH_TRIANGLES, 3);
    v[0] = *a;
    v[1] = swap ? *c : *b;
    v[2] = swap ? *b : *c;
}

static void clip_pos(const fgl_vertex *v, float *out) {
    fgl_update_matrices();
    const float *m = CTX->mvp.m;
    for (int r = 0; r < 4; ++r) out[r] = m[r] * v->pos[0] + m[4 + r] * v->pos[1] + m[8 + r] * v->pos[2] + m[12 + r] * v->pos[3];
}

static float eye_z(const fgl_vertex *v) {
    const float *m = CTX->modelview[CTX->mv_depth].m;
    return m[2] * v->pos[0] + m[6] * v->pos[1] + m[10] * v->pos[2] + m[14] * v->pos[3];
}

/* A pre-transformed vertex: clip position, eye depth in nrm[0] for fog. */
static void pre_vertex(fgl_vertex *o, const fgl_vertex *src, const float *clip, float ez) {
    *o = *src;
    for (int i = 0; i < 4; ++i) o->pos[i] = clip[i];
    o->nrm[0] = ez;
    o->nrm[1] = o->nrm[2] = 0.0f;
}

/* Distance to the near plane of GL clip space (z_ndc >= -1), in the
 * adjusted clip space of mvp. */
static float near_distance(const float *p) {
    float n = CTX->depth_range[0], f = CTX->depth_range[1];
    return f != n ? p[2] - n * p[3] : p[3] - 1e-6f;
}

static void quad(const fgl_vertex *a, const fgl_vertex *b, const float *pa, const float *pb, float za, float zb,
                 float ox, float oy) {
    fgl_vertex *v = reserve(BATCH_PRE, 6);
    float q[4][4];
    for (int i = 0; i < 4; ++i) {
        const float *p = i < 2 ? pa : pb;
        float s = (i == 0 || i == 3) ? 1.0f : -1.0f;
        q[i][0] = p[0] + s * ox * p[3];
        q[i][1] = p[1] + s * oy * p[3];
        q[i][2] = p[2];
        q[i][3] = p[3];
    }
    pre_vertex(&v[0], a, q[0], za);
    pre_vertex(&v[1], a, q[1], za);
    pre_vertex(&v[2], b, q[2], zb);
    pre_vertex(&v[3], a, q[0], za);
    pre_vertex(&v[4], b, q[2], zb);
    pre_vertex(&v[5], b, q[3], zb);
}

/* A line as a screen-aligned quad of glLineWidth pixels. */
static void line(const fgl_vertex *a, const fgl_vertex *b) {
    fgl_context *c = CTX;
    float pa[4], pb[4];
    clip_pos(a, pa);
    clip_pos(b, pb);
    float za = eye_z(a), zb = eye_z(b);
    float da = near_distance(pa), db = near_distance(pb);
    if (da < 0.0f && db < 0.0f) return;
    fgl_vertex ca = *a, cb = *b;
    if (da < 0.0f || db < 0.0f) { /* clip at the near plane, interpolating every attribute */
        float t = da / (da - db);
        fgl_vertex *out = da < 0.0f ? &ca : &cb;
        float *pout = da < 0.0f ? pa : pb;
        float *p0 = pa, *p1 = pb;
        float np[4];
        for (int i = 0; i < 4; ++i) np[i] = p0[i] + t * (p1[i] - p0[i]);
        float nz = za + t * (zb - za);
        for (int i = 0; i < 2; ++i) out->tex[i] = a->tex[i] + t * (b->tex[i] - a->tex[i]);
        uint32_t col = 0;
        for (int s = 24; s >= 0; s -= 8) {
            float x0 = (float)(a->color >> s & 255u), x1 = (float)(b->color >> s & 255u);
            col |= (uint32_t)(x0 + t * (x1 - x0) + 0.5f) << s;
        }
        out->color = col;
        for (int i = 0; i < 4; ++i) pout[i] = np[i];
        if (da < 0.0f) za = nz;
        else zb = nz;
    }
    float w = (float)c->rect[2], h = (float)c->rect[3];
    float dx = (pb[0] / pb[3] - pa[0] / pa[3]) * w * 0.5f, dy = (pb[1] / pb[3] - pa[1] / pa[3]) * h * 0.5f;
    float len = fgl_sqrt(dx * dx + dy * dy);
    if (len <= 0.0f) return;
    float half = (c->line_width < 1.0f ? 1.0f : c->line_width) * 0.5f;
    float ox = -dy / len * half * 2.0f / w, oy = dx / len * half * 2.0f / h;
    quad(&ca, &cb, pa, pb, za, zb, ox, oy);
}

/* A point as a square of glPointSize pixels. */
static void point(const fgl_vertex *a) {
    fgl_context *c = CTX;
    float p[4];
    clip_pos(a, p);
    if (near_distance(p) < 0.0f || p[3] <= 0.0f) return;
    float size = c->point_size < 1.0f ? 1.0f : c->point_size;
    float hx = size / (float)c->rect[2], hy = size / (float)c->rect[3];
    float pa[4] = {p[0] - hx * p[3], p[1], p[2], p[3]}, pb[4] = {p[0] + hx * p[3], p[1], p[2], p[3]};
    float z = eye_z(a);
    quad(a, a, pa, pb, z, z, 0.0f, hy);
}

/* One polygon of n vertices (n >= 3), in order; prov is the flat-shading vertex. */
static void face(const fgl_vertex *v, uint32_t n, const fgl_vertex *prov) {
    fgl_context *c = CTX;
    static fgl_vertex f[64];
    if (n > 64u) n = 64u;
    for (uint32_t i = 0; i < n; ++i) {
        f[i] = v[i];
        if (c->shade_model == GL_FLAT) {
            f[i].color = prov->color;
            for (int k = 0; k < 3; ++k) f[i].nrm[k] = prov->nrm[k];
        }
    }
    if (c->polygon_mode[0] == GL_FILL && c->polygon_mode[1] == GL_FILL) {
        for (uint32_t i = 1; i + 1u < n; ++i) fill_tri(&f[0], &f[i], &f[i + 1u]);
        return;
    }
    /* Facing from the signed area in NDC (y up). */
    float area = 0.0f;
    float p[64][2];
    for (uint32_t i = 0; i < n; ++i) {
        float q[4];
        clip_pos(&f[i], q);
        float w = q[3] != 0.0f ? q[3] : 1e-6f;
        p[i][0] = q[0] / w;
        p[i][1] = q[1] / w;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t j = (i + 1u) % n;
        area += p[i][0] * p[j][1] - p[j][0] * p[i][1];
    }
    int front = (area > 0.0f) == (c->front_face == GL_CCW);
    if (c->enables & E_CULL_FACE) {
        if (c->cull_face == GL_FRONT_AND_BACK) return;
        if ((c->cull_face == GL_FRONT) == front) return;
    }
    GLenum mode = c->polygon_mode[front ? 0 : 1];
    if (mode == GL_FILL) {
        /* fill_tri orients kept triangles counter-clockwise, so the VPU keeps them. */
        for (uint32_t i = 1; i + 1u < n; ++i) fill_tri(&f[0], &f[i], &f[i + 1u]);
    } else if (mode == GL_LINE) {
        for (uint32_t i = 0; i < n; ++i) line(&f[i], &f[(i + 1u) % n]);
    } else {
        for (uint32_t i = 0; i < n; ++i) point(&f[i]);
    }
}

void fgl_exec_begin(GLenum mode) {
    fgl_context *c = CTX;
    if (mode > GL_POLYGON) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (c->program) { /* GLSL programs draw from vertex attribute arrays only */
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    c->in_begin = 1;
    c->prim = mode;
    c->prim_count = 0;
}

static fgl_vertex polygon[64];

void fgl_emit_vertex(const fgl_vertex *v) {
    fgl_context *c = CTX;
    uint32_t k = c->prim_count++;
    fgl_vertex *pv = c->prim_v;
    switch (c->prim) {
    case GL_POINTS: point(v); return;
    case GL_LINES:
        if (k & 1u) line(&pv[0], v);
        else pv[0] = *v;
        return;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        if (k == 0) c->prim_first = *v;
        else line(&pv[0], v);
        pv[0] = *v;
        return;
    case GL_TRIANGLES:
        if (k % 3u == 2u) {
            fgl_vertex t[3] = {pv[0], pv[1], *v};
            face(t, 3, v);
        } else {
            pv[k % 3u] = *v;
        }
        return;
    case GL_TRIANGLE_STRIP:
        if (k >= 2u) {
            /* Keep the orientation: odd triangles are (k-1, k-2, k). */
            fgl_vertex t[3] = {(k & 1u) ? pv[1] : pv[0], (k & 1u) ? pv[0] : pv[1], *v};
            face(t, 3, v);
        }
        if (k == 0) {
            pv[0] = *v;
        } else if (k == 1u) {
            pv[1] = *v;
        } else {
            pv[0] = pv[1];
            pv[1] = *v;
        }
        return;
    case GL_TRIANGLE_FAN:
        if (k == 0) {
            pv[0] = *v;
        } else {
            if (k >= 2u) {
                fgl_vertex t[3] = {pv[0], pv[1], *v};
                face(t, 3, v);
            }
            pv[1] = *v;
        }
        return;
    case GL_QUADS:
        if (k % 4u == 3u) {
            fgl_vertex q[4] = {pv[0], pv[1], pv[2], *v};
            face(q, 4, v);
        } else {
            pv[k % 4u] = *v;
        }
        return;
    case GL_QUAD_STRIP:
        /* Quad i is (2i, 2i+1, 2i+3, 2i+2). */
        if (k >= 3u && (k & 1u)) {
            fgl_vertex q[4] = {pv[0], pv[1], *v, pv[2]};
            face(q, 4, v);
            pv[0] = pv[2];
            pv[1] = *v;
        } else if (k < 2u) {
            pv[k] = *v;
        } else {
            pv[2] = *v;
        }
        return;
    default: /* GL_POLYGON */
        if (c->polygon_mode[0] == GL_FILL && c->polygon_mode[1] == GL_FILL) {
            /* A fan from the first vertex; the first vertex is the flat one. */
            if (k == 0) c->prim_first = *v;
            else if (k >= 2u) {
                fgl_vertex t[3] = {c->prim_first, pv[0], *v};
                face(t, 3, &c->prim_first);
            }
            pv[0] = *v;
        } else if (k < 64u) {
            polygon[k] = *v;
        }
        return;
    }
}

void fgl_exec_end(void) {
    fgl_context *c = CTX;
    if (!c->in_begin) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (c->prim == GL_LINE_LOOP && c->prim_count >= 2u) line(&c->prim_v[0], &c->prim_first);
    if (c->prim == GL_POLYGON && !(c->polygon_mode[0] == GL_FILL && c->polygon_mode[1] == GL_FILL) &&
        c->prim_count >= 3u)
        face(polygon, c->prim_count < 64u ? c->prim_count : 64u, &polygon[0]);
    c->in_begin = 0;
}

static uint32_t unit_byte(float x) {
    x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
    return (uint32_t)(x * 255.0f + 0.5f);
}

void fgl_exec_vertex(const float *p) {
    fgl_context *c = CTX;
    if (!c->in_begin) return; /* undefined in GL: ignored */
    fgl_vertex v;
    for (int i = 0; i < 4; ++i) v.pos[i] = p[i];
    for (int i = 0; i < 3; ++i) v.nrm[i] = c->normal[i];
    v.color = unit_byte(c->color[0]) << 24 | unit_byte(c->color[1]) << 16 | unit_byte(c->color[2]) << 8 |
              unit_byte(c->color[3]);
    float q = c->texcoord[3] != 0.0f ? c->texcoord[3] : 1.0f;
    v.tex[0] = c->texcoord[0] / q;
    v.tex[1] = c->texcoord[1] / q;
    fgl_emit_vertex(&v);
}

void fgl_end_primitive(void) { fgl_exec_end(); }

/* ---- Clear, flush, finish ------------------------------------------------------------ */

void fgl_exec_clear(GLbitfield mask) {
    fgl_context *c = CTX;
    if (mask & ~(uint32_t)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_ACCUM_BUFFER_BIT)) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    uint32_t flags = ((mask & GL_COLOR_BUFFER_BIT) ? 1u : 0u) | ((mask & GL_DEPTH_BUFFER_BIT) ? 2u : 0u);
    if (!flags) return;
    fgl_change();
    GLint rect[4];
    if (!fgl_clear_rect(rect) || !fgl_send_rect(rect)) return;
    set_state(7, (c->flags & FNDGL_DITHER) ? 0u : 1u); /* CLEAR dithers in RGB555 mode */
    /* Alpha is always 255: a transparent VPU pixel would show the console. */
    uint32_t rgba = unit_byte(c->clear_color[0]) << 24 | unit_byte(c->clear_color[1]) << 16 |
                    unit_byte(c->clear_color[2]) << 8 | 255u;
    uint32_t w[4] = {FND_VPU_OP_CLEAR | 3u, flags, rgba, fgl_float_bits(c->clear_depth)};
    fgl_cmd(w, 4);
}

void glFlush(void) {
    if (!CTX->open) return;
    fgl_change();
    fgl_submit();
}

void glFinish(void) {
    if (!CTX->open) return;
    fgl_change();
    fgl_wait_idle();
}

/* ---- Vertex arrays ----------------------------------------------------------------- */

static int type_size(GLenum type) {
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    default: return 0;
    }
}

static void set_array(fgl_array *a, GLint size, GLenum type, GLsizei stride, const GLvoid *p, int min, int max,
                      int byte_ok) {
    if (size < min || size > max || stride < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!type_size(type) || (!byte_ok && (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT ||
                                          type == GL_UNSIGNED_INT))) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    a->size = size;
    a->type = type;
    a->stride = stride ? stride : size * type_size(type);
    a->pointer = p;
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p) {
    if (type == GL_BYTE) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    set_array(&CTX->vertex_array, size, type, stride, p, 2, 4, 0);
}
void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *p) { set_array(&CTX->normal_array, 3, type, stride, p, 3, 3, 0); }
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p) {
    set_array(&CTX->color_array, size, type, stride, p, 3, 4, 1);
}
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *p) {
    if (type == GL_BYTE) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    set_array(&CTX->texcoord_array, size, type, stride, p, 1, 4, 0);
}

static uint32_t client_bit(GLenum array) {
    switch (array) {
    case GL_VERTEX_ARRAY: return 1;
    case GL_NORMAL_ARRAY: return 2;
    case GL_COLOR_ARRAY: return 4;
    case GL_TEXTURE_COORD_ARRAY: return 8;
    case GL_INDEX_ARRAY: case GL_EDGE_FLAG_ARRAY: return 0x80000000u; /* accepted, unused */
    default: return 0;
    }
}

void glEnableClientState(GLenum array) {
    uint32_t b = client_bit(array);
    if (!b) fgl_error(GL_INVALID_ENUM);
    else CTX->client_state |= b & 15u;
}

void glDisableClientState(GLenum array) {
    uint32_t b = client_bit(array);
    if (!b) fgl_error(GL_INVALID_ENUM);
    else CTX->client_state &= ~(b & 15u);
}

/* Component k of element i; normalized maps integers to [-1, 1] or [0, 1] (GL 1.1 Table 2.6). */
static float component(const fgl_array *a, GLint i, int k, int normalized) {
    const uint8_t *p = a->pointer + (uint32_t)i * (uint32_t)a->stride;
    switch (a->type) {
    case GL_BYTE: {
        float x = (float)((const int8_t *)p)[k];
        return normalized ? (2.0f * x + 1.0f) / 255.0f : x;
    }
    case GL_UNSIGNED_BYTE: return normalized ? (float)p[k] / 255.0f : (float)p[k];
    case GL_SHORT: {
        float x = (float)((const int16_t *)p)[k];
        return normalized ? (2.0f * x + 1.0f) / 65535.0f : x;
    }
    case GL_UNSIGNED_SHORT: return normalized ? (float)((const uint16_t *)p)[k] / 65535.0f : (float)((const uint16_t *)p)[k];
    case GL_INT: {
        float x = (float)((const int32_t *)p)[k];
        return normalized ? (2.0f * x + 1.0f) / 4294967295.0f : x;
    }
    case GL_UNSIGNED_INT: return normalized ? (float)((const uint32_t *)p)[k] / 4294967295.0f : (float)((const uint32_t *)p)[k];
    case GL_DOUBLE: return (float)((const double *)p)[k];
    default: return ((const float *)p)[k];
    }
}

void glArrayElement(GLint i) {
    fgl_context *c = CTX;
    uint32_t s = c->client_state;
    if (s & 2u) {
        const fgl_array *a = &c->normal_array;
        float n[3] = {component(a, i, 0, 1), component(a, i, 1, 1), component(a, i, 2, 1)};
        glNormal3fv(n);
    }
    if (s & 4u) {
        const fgl_array *a = &c->color_array;
        float col[4] = {component(a, i, 0, 1), component(a, i, 1, 1), component(a, i, 2, 1),
                        a->size == 4 ? component(a, i, 3, 1) : 1.0f};
        glColor4fv(col);
    }
    if (s & 8u) {
        const fgl_array *a = &c->texcoord_array;
        float t[4] = {component(a, i, 0, 0), a->size > 1 ? component(a, i, 1, 0) : 0.0f,
                      a->size > 2 ? component(a, i, 2, 0) : 0.0f, a->size > 3 ? component(a, i, 3, 0) : 1.0f};
        fgl_TexCoord4(fgl_float_bits(t[0]), fgl_float_bits(t[1]), fgl_float_bits(t[2]), fgl_float_bits(t[3]));
    }
    if (s & 1u) {
        const fgl_array *a = &c->vertex_array;
        float v[4] = {component(a, i, 0, 0), component(a, i, 1, 0), a->size > 2 ? component(a, i, 2, 0) : 0.0f,
                      a->size > 3 ? component(a, i, 3, 0) : 1.0f};
        glVertex4fv(v);
    }
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (count < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (CTX->program) {
        fgl_program_draw(mode, first, count, 0, 0);
        return;
    }
    glBegin(mode);
    for (GLsizei k = 0; k < count; ++k) glArrayElement(first + k);
    glEnd();
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    if (count < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (CTX->program) {
        fgl_program_draw(mode, 0, count, type, indices);
        return;
    }
    glBegin(mode);
    for (GLsizei k = 0; k < count; ++k) {
        GLint i = type == GL_UNSIGNED_BYTE    ? ((const uint8_t *)indices)[k]
                  : type == GL_UNSIGNED_SHORT ? ((const uint16_t *)indices)[k]
                                              : (GLint)((const uint32_t *)indices)[k];
        glArrayElement(i);
    }
    glEnd();
}
