/* libgl textures (doc/spec_Foundation_gl.md §5): RGBA8888 images in the
 * /dev/vpu client heap above the vertex ring, one VPU texture per GL name. */
#include "gl_internal.h"

#define TEX_ID_BASE 0x474C2000u

static fgl_texture *tex(GLuint name) { return name < MAX_TEXTURES ? &CTX->textures[name] : 0; }

static void tex_defaults(fgl_texture *t) {
    t->used = 1;
    t->base = t->bytes = 0;
    t->width = t->height = 0;
    t->levels = 0;
    t->defined = 0;
    t->base_format = FK_TEX_RGB | FK_TEX_ALPHA;
    t->internal_format = 1;
    t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
    t->mag_filter = GL_LINEAR;
    t->wrap_s = t->wrap_t = GL_REPEAT;
    t->generate_mipmap = 0;
    t->registered = 0;
}

static uint32_t level_size(uint32_t v, uint32_t l) {
    v >>= l;
    return v ? v : 1u;
}

static uint32_t chain_levels(uint32_t w, uint32_t h) {
    uint32_t m = w > h ? w : h, n = 1;
    while (m > 1u) m >>= 1, ++n;
    return n;
}

/* Byte offset of level l in a block of a w x h texture (RGBA8888 rows are 4-byte aligned). */
static uint32_t level_offset(const fgl_texture *t, uint32_t l) {
    uint32_t off = 0;
    for (uint32_t k = 0; k < l; ++k) off += level_size(t->width, k) * level_size(t->height, k) * 4u;
    return off;
}

/* ---- Heap allocator: first fit over [heap_ring, heap_size) ---------------------- */

static uint32_t find_space(uint32_t bytes) {
    uint32_t start = CTX->heap_ring, end = CTX->info.heap_size;
    for (;;) {
        if (start + bytes > end || start + bytes < start) return ~0u;
        uint32_t moved = 0;
        for (GLuint n = 0; n < MAX_TEXTURES; ++n) {
            const fgl_texture *o = &CTX->textures[n];
            if (!o->bytes) continue;
            if (o->base < start + bytes && start < o->base + o->bytes) {
                start = o->base + o->bytes;
                moved = 1;
            }
        }
        if (!moved) return start;
    }
}

static void release(fgl_texture *t) {
    t->base = t->bytes = 0;
    t->levels = 0;
    t->defined = 0;
    t->registered = 0;
}

/* Storage for a w x h texture: the whole mipmap chain when it fits, else level 0 only. */
static int allocate(fgl_texture *t, uint32_t w, uint32_t h) {
    release(t);
    uint32_t levels = chain_levels(w, h);
    t->width = w;
    t->height = h;
    for (;;) {
        uint32_t bytes = level_offset(t, levels);
        uint32_t base = find_space(bytes);
        if (base != ~0u) {
            t->base = base;
            t->bytes = bytes;
            t->levels = levels;
            return 1;
        }
        if (levels == 1u) return 0;
        levels = 1u;
    }
}

void fgl_free_textures(void) {
    if (!CTX->textures) return;
    for (GLuint n = 0; n < MAX_TEXTURES; ++n) CTX->textures[n].used = 0, release(&CTX->textures[n]);
}

/* ---- Names ------------------------------------------------------------------- */

void glGenTextures(GLsizei n, GLuint *names) {
    if (!CTX->open) return;
    if (n < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    GLuint next = 1;
    for (GLsizei i = 0; i < n; ++i) {
        while (next < MAX_TEXTURES && CTX->textures[next].used) ++next;
        if (next >= MAX_TEXTURES) {
            fgl_error(GL_OUT_OF_MEMORY);
            for (; i < n; ++i) names[i] = 0;
            return;
        }
        tex_defaults(&CTX->textures[next]);
        names[i] = next++;
    }
}

void glDeleteTextures(GLsizei n, const GLuint *names) {
    if (!CTX->open) return;
    if (n < 0) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; ++i) {
        GLuint name = names[i];
        fgl_texture *t = tex(name);
        if (!name || !t || !t->used) continue;
        for (int u = 0; u < TEXTURE_UNITS; ++u)
            if (CTX->bound[u] == name) {
                fgl_change();
                CTX->bound[u] = 0;
            }
        /* Queued draws may still sample it; its space is reused only after
         * the wait that precedes every heap write. */
        t->used = 0;
        release(t);
    }
}

GLuint fgl_IsTexture(GLuint name) { return CTX->open && name && name < MAX_TEXTURES && CTX->textures[name].used; }

void fgl_exec_bind_texture(GLenum target, GLuint name) {
    if (target != GL_TEXTURE_2D) {
        if (target != GL_TEXTURE_1D) fgl_error(GL_INVALID_ENUM);
        return;
    }
    fgl_texture *t = tex(name);
    if (!t) {
        fgl_error(GL_INVALID_VALUE); /* names are below MAX_TEXTURES (doc) */
        return;
    }
    if (!t->used) tex_defaults(t);
    if (CTX->bound[CTX->active_unit] != name) {
        fgl_change();
        CTX->bound[CTX->active_unit] = name;
    }
}

void glBindTexture(GLenum target, GLuint name) {
    uint32_t a[2] = {target, name};
    fgl_api(OP_BIND_TEXTURE, 2, a);
}

/* ---- Completeness and the VPU view ------------------------------------------ */

static int mipmapped(GLenum min) { return min != GL_NEAREST && min != GL_LINEAR; }

uint32_t fgl_texture_levels(const fgl_texture *t) {
    if (!t->bytes || !(t->defined & 1u)) return 0;
    if (!mipmapped(t->min_filter)) return 1;
    uint32_t want = chain_levels(t->width, t->height);
    if (t->levels < want) return 0;
    uint32_t all = want >= 32u ? ~0u : (1u << want) - 1u;
    return (t->defined & all) == all ? want : 0;
}

fgl_texture *fgl_bound_texture(void) {
    if (!(CTX->enables & E_TEXTURE_2D)) return 0;
    fgl_texture *t = tex(CTX->bound[0]);
    return t && fgl_texture_levels(t) ? t : 0;
}

fgl_texture *fgl_unit_texture(uint32_t unit) {
    fgl_texture *t = unit < TEXTURE_UNITS ? tex(CTX->bound[unit]) : 0;
    return t && fgl_texture_levels(t) ? t : 0;
}

void glActiveTexture(GLenum texture) {
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + TEXTURE_UNITS) fgl_error(GL_INVALID_ENUM);
    else CTX->active_unit = texture - GL_TEXTURE0;
}

uint32_t fgl_texture_id(GLuint name) { return TEX_ID_BASE + name; }

static uint32_t wrap_mode(GLenum w) {
    switch (w) {
    case GL_MIRRORED_REPEAT: return 2u;
    case GL_CLAMP: case GL_CLAMP_TO_EDGE: return 1u;
    default: return 0u;
    }
}

/* SET_SAMPLER mode (spec_VPU.md §11.5). GL_CLAMP samples like CLAMP_TO_EDGE (no border). */
uint32_t fgl_sampler_mode(const fgl_texture *t) {
    uint32_t m = wrap_mode(t->wrap_s) | wrap_mode(t->wrap_t) << 2;
    if (t->mag_filter == GL_LINEAR) m |= 1u << 4;
    switch (t->min_filter) {
    case GL_LINEAR: m |= 1u << 5; break;
    case GL_NEAREST_MIPMAP_NEAREST: m |= 1u << 6; break;
    case GL_LINEAR_MIPMAP_NEAREST: m |= 1u << 5 | 1u << 6; break;
    case GL_NEAREST_MIPMAP_LINEAR: m |= 2u << 6; break;
    case GL_LINEAR_MIPMAP_LINEAR: m |= 1u << 5 | 2u << 6; break;
    default: break;
    }
    return m;
}

/* ---- Pixel unpacking ---------------------------------------------------------- */

static int components(GLenum format) {
    switch (format) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: return 4;
    default: return 0;
    }
}

/* Internal format -> FK_TEX_RGB / FK_TEX_ALPHA and the expansion kind. */
enum { K_L, K_LA, K_A, K_I, K_RGB, K_RGBA };

static int internal_kind(GLint f) {
    switch (f) {
    case 1: case GL_LUMINANCE: case GL_LUMINANCE8: return K_L;
    case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE8_ALPHA8: return K_LA;
    case GL_ALPHA: case GL_ALPHA8: return K_A;
    case GL_INTENSITY: case GL_INTENSITY8: return K_I;
    case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: return K_RGB;
    case 4: case GL_RGBA: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: return K_RGBA;
    default: return -1;
    }
}

static uint32_t kind_flags(int kind) {
    switch (kind) {
    case K_A: return FK_TEX_ALPHA;
    case K_L: case K_RGB: return FK_TEX_RGB;
    default: return FK_TEX_RGB | FK_TEX_ALPHA;
    }
}

/* One source pixel to RGBA, then to the texel of the internal format. An
 * ALPHA texture's colour is white so that MODULATE leaves the fragment colour. */
static uint32_t texel(const uint8_t *p, GLenum format, int kind) {
    uint32_t r = 0, g = 0, b = 0, a = 255;
    switch (format) {
    case GL_RED: r = p[0]; break;
    case GL_GREEN: g = p[0]; break;
    case GL_BLUE: b = p[0]; break;
    case GL_ALPHA: a = p[0]; break;
    case GL_LUMINANCE: r = g = b = p[0]; break;
    case GL_LUMINANCE_ALPHA: r = g = b = p[0], a = p[1]; break;
    case GL_RGB: r = p[0], g = p[1], b = p[2]; break;
    case GL_BGR: b = p[0], g = p[1], r = p[2]; break;
    case GL_RGBA: r = p[0], g = p[1], b = p[2], a = p[3]; break;
    default: b = p[0], g = p[1], r = p[2], a = p[3]; break; /* BGRA */
    }
    switch (kind) {
    case K_L: g = b = r, a = 255; break;
    case K_LA: g = b = r; break;
    case K_A: r = g = b = 255; break;
    case K_I: g = b = a = r; break;
    case K_RGB: a = 255; break;
    default: break;
    }
    return r << 24 | g << 16 | b << 8 | a;
}

/* Converts a w x h client image to RGBA8888 words (big-endian: R first). */
static uint32_t *unpack(int w, int h, GLenum format, int kind, const uint8_t *pixels) {
    uint32_t *out = fnd_mem_alloc((uint32_t)w * (uint32_t)h * 4u);
    if (!out) return 0;
    int n = components(format);
    uint32_t row_pixels = CTX->unpack_row_length > 0 ? (uint32_t)CTX->unpack_row_length : (uint32_t)w;
    uint32_t align = (uint32_t)CTX->unpack_alignment;
    uint32_t stride = (row_pixels * (uint32_t)n + align - 1u) / align * align;
    const uint8_t *src = pixels + (uint32_t)CTX->unpack_skip_rows * stride + (uint32_t)CTX->unpack_skip_pixels * (uint32_t)n;
    for (int y = 0; y < h; ++y) {
        const uint8_t *p = src + (uint32_t)y * stride;
        uint32_t *o = out + (uint32_t)y * (uint32_t)w;
        for (int x = 0; x < w; ++x) o[x] = texel(p + x * n, format, kind);
    }
    return out;
}

/* The VPU may still read the heap for queued draws: wait before writing. */
static void heap_write(uint32_t offset, const uint32_t *data, uint32_t bytes) {
    fgl_change();
    fgl_flush_batch();
    fgl_wait_idle();
    if (fnd_vpu_heap_write(CTX->vpu, offset, data, bytes) != FND_OK) fgl_error(GL_OUT_OF_MEMORY);
}

/* 2x2 box filter of a w x h RGBA8888 image into dst (max(1,w/2) x max(1,h/2)). */
static void downsample(uint32_t *dst, const uint32_t *src, uint32_t w, uint32_t h) {
    uint32_t dw = w > 1u ? w / 2u : 1u, dh = h > 1u ? h / 2u : 1u;
    for (uint32_t y = 0; y < dh; ++y)
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = x * 2u < w ? x * 2u : w - 1u, x1 = x * 2u + 1u < w ? x * 2u + 1u : x0;
            uint32_t y0 = y * 2u < h ? y * 2u : h - 1u, y1 = y * 2u + 1u < h ? y * 2u + 1u : y0;
            uint32_t p[4] = {src[y0 * w + x0], src[y0 * w + x1], src[y1 * w + x0], src[y1 * w + x1]};
            uint32_t v = 0;
            for (uint32_t s = 0; s < 32u; s += 8u) {
                uint32_t sum = 2u;
                for (int k = 0; k < 4; ++k) sum += p[k] >> s & 255u;
                v |= (sum / 4u) << s;
            }
            dst[y * dw + x] = v;
        }
}

/* Writes the levels below level 0 from its image (GL_GENERATE_MIPMAP). */
static void generate_mipmaps(fgl_texture *t, uint32_t *image) {
    uint32_t w = t->width, h = t->height;
    for (uint32_t l = 1; l < t->levels; ++l) {
        downsample(image, image, w, h); /* in place: each output texel reads texels at or after it */
        w = level_size(t->width, l);
        h = level_size(t->height, l);
        heap_write(t->base + level_offset(t, l), image, w * h * 4u);
        t->defined |= 1u << l;
    }
}

static int check_image(GLenum target, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type) {
    if (target != GL_TEXTURE_2D) {
        fgl_error(GL_INVALID_ENUM);
        return 0;
    }
    if (!components(format) || type != GL_UNSIGNED_BYTE) {
        fgl_error(GL_INVALID_ENUM);
        return 0;
    }
    if (level < 0 || level > 10 || w < 0 || h < 0 || w > 1024 || h > 1024) {
        fgl_error(GL_INVALID_VALUE);
        return 0;
    }
    if (CTX->in_begin) {
        fgl_error(GL_INVALID_OPERATION);
        return 0;
    }
    return 1;
}

void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei w, GLsizei h, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels) {
    if (!CTX->open) return;
    if (target == GL_TEXTURE_1D) return; /* accepted and ignored (doc) */
    if (!check_image(target, level, w, h, format, type)) return;
    int kind = internal_kind(internalformat);
    if (kind < 0 || border != 0) {
        fgl_error(kind < 0 ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return;
    }
    fgl_texture *t = tex(CTX->bound[CTX->active_unit]);
    if (!t->used) tex_defaults(t);
    fgl_change();
    if (level == 0) {
        if (!w || !h) { /* a zero-sized image removes the texture's storage */
            release(t);
            t->width = t->height = 0;
            return;
        }
        if (!t->bytes || t->width != (uint32_t)w || t->height != (uint32_t)h) {
            if (!allocate(t, (uint32_t)w, (uint32_t)h)) {
                release(t);
                fgl_error(GL_OUT_OF_MEMORY);
                return;
            }
        }
        t->internal_format = internalformat;
        t->base_format = kind_flags(kind);
        t->defined = 1u;
    } else {
        /* A mipmap level must match the chain of level 0 to be used. */
        if (!t->bytes || (uint32_t)level >= t->levels || level_size(t->width, (uint32_t)level) != (uint32_t)w ||
            level_size(t->height, (uint32_t)level) != (uint32_t)h)
            return;
        t->defined |= 1u << level;
    }
    if (!pixels) return;
    uint32_t *image = unpack(w, h, format, kind, pixels);
    if (!image) {
        fgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    heap_write(t->base + level_offset(t, (uint32_t)level), image, (uint32_t)w * (uint32_t)h * 4u);
    if (level == 0 && t->generate_mipmap) generate_mipmaps(t, image);
    fnd_mem_free(image);
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                     GLenum type, const GLvoid *pixels) {
    if (!CTX->open) return;
    if (target == GL_TEXTURE_1D) return;
    if (!check_image(target, level, w, h, format, type)) return;
    fgl_texture *t = tex(CTX->bound[CTX->active_unit]);
    if (!t->bytes || !(t->defined >> level & 1u)) {
        fgl_error(GL_INVALID_OPERATION);
        return;
    }
    uint32_t lw = level_size(t->width, (uint32_t)level), lh = level_size(t->height, (uint32_t)level);
    if (x < 0 || y < 0 || (uint32_t)x + (uint32_t)w > lw || (uint32_t)y + (uint32_t)h > lh) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!w || !h || !pixels) return;
    uint32_t *image = unpack(w, h, format, internal_kind(t->internal_format), pixels);
    if (!image) {
        fgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    uint32_t base = t->base + level_offset(t, (uint32_t)level);
    if ((uint32_t)w == lw) {
        heap_write(base + (uint32_t)y * lw * 4u, image, (uint32_t)w * (uint32_t)h * 4u);
    } else {
        for (GLsizei r = 0; r < h; ++r)
            heap_write(base + (((uint32_t)y + (uint32_t)r) * lw + (uint32_t)x) * 4u, image + (uint32_t)r * (uint32_t)w,
                       (uint32_t)w * 4u);
    }
    fnd_mem_free(image);
}

/* ---- Parameters ------------------------------------------------------------- */

void fgl_exec_tex_parameter(GLenum target, GLenum pname, const float *v) {
    if (target == GL_TEXTURE_1D) return;
    if (target != GL_TEXTURE_2D) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    fgl_texture *t = tex(CTX->bound[CTX->active_unit]);
    if (!t->used) tex_defaults(t);
    GLenum e = (GLenum)(int)v[0];
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR && (e < GL_NEAREST_MIPMAP_NEAREST || e > GL_LINEAR_MIPMAP_LINEAR)) break;
        fgl_change();
        t->min_filter = e;
        return;
    case GL_TEXTURE_MAG_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR) break;
        fgl_change();
        t->mag_filter = e;
        return;
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_T:
        if (e != GL_CLAMP && e != GL_REPEAT && e != GL_CLAMP_TO_EDGE && e != GL_MIRRORED_REPEAT) break;
        fgl_change();
        if (pname == GL_TEXTURE_WRAP_S) t->wrap_s = e;
        else t->wrap_t = e;
        return;
    case GL_GENERATE_MIPMAP: t->generate_mipmap = v[0] != 0.0f; return;
    case GL_TEXTURE_BORDER_COLOR: case GL_TEXTURE_PRIORITY: return; /* no borders; one priority */
    default: break;
    }
    fgl_error(GL_INVALID_ENUM);
}

static void tex_parameter(GLenum target, GLenum pname, const float *v) {
    uint32_t a[6] = {target, pname, 0, 0, 0, 0};
    for (int i = 0; i < 4; ++i) a[2 + i] = fgl_float_bits(v[i]);
    fgl_api(OP_TEX_PARAMETER, 6, a);
}

void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    float v[4] = {(float)param, 0, 0, 0};
    tex_parameter(target, pname, v);
}
void fgl_TexParameterf(GLenum target, GLenum pname, GLuint param) {
    float v[4] = {fgl_bits_float(param), 0, 0, 0};
    tex_parameter(target, pname, v);
}
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params) {
    float v[4] = {params[0], 0, 0, 0};
    if (pname == GL_TEXTURE_BORDER_COLOR)
        for (int i = 1; i < 4; ++i) v[i] = params[i];
    tex_parameter(target, pname, v);
}
void glTexParameteriv(GLenum target, GLenum pname, const GLint *params) {
    float v[4] = {(float)params[0], 0, 0, 0};
    tex_parameter(target, pname, v);
}

void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params) {
    if (!CTX->open) return;
    if (target != GL_TEXTURE_2D) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    fgl_texture *t = tex(CTX->bound[CTX->active_unit]);
    if (!t->used) tex_defaults(t);
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: params[0] = (GLint)t->min_filter; return;
    case GL_TEXTURE_MAG_FILTER: params[0] = (GLint)t->mag_filter; return;
    case GL_TEXTURE_WRAP_S: params[0] = (GLint)t->wrap_s; return;
    case GL_TEXTURE_WRAP_T: params[0] = (GLint)t->wrap_t; return;
    case GL_GENERATE_MIPMAP: params[0] = (GLint)t->generate_mipmap; return;
    case GL_TEXTURE_PRIORITY: params[0] = 1; return;
    case GL_TEXTURE_RESIDENT: params[0] = t->bytes != 0; return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
}

void glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params) {
    if (!CTX->open) return;
    if (target != GL_TEXTURE_2D) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level > 10) {
        fgl_error(GL_INVALID_VALUE);
        return;
    }
    fgl_texture *t = tex(CTX->bound[CTX->active_unit]);
    int defined = t->used && t->bytes && (t->defined >> level & 1u);
    switch (pname) {
    case GL_TEXTURE_WIDTH: params[0] = defined ? (GLint)level_size(t->width, (uint32_t)level) : 0; return;
    case GL_TEXTURE_HEIGHT: params[0] = defined ? (GLint)level_size(t->height, (uint32_t)level) : 0; return;
    case GL_TEXTURE_INTERNAL_FORMAT: params[0] = defined ? t->internal_format : 1; return;
    case GL_TEXTURE_BORDER: params[0] = 0; return;
    default: fgl_error(GL_INVALID_ENUM); return;
    }
}

void fgl_exec_tex_env(GLenum target, GLenum pname, const float *v) {
    if (target != GL_TEXTURE_ENV) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_ENV_MODE) {
        GLenum m = (GLenum)(int)v[0];
        if (m != GL_MODULATE && m != GL_DECAL && m != GL_BLEND && m != GL_REPLACE && m != GL_ADD) {
            fgl_error(GL_INVALID_ENUM);
            return;
        }
        if (CTX->env_mode != m) fgl_change(), CTX->env_mode = m;
    } else if (pname == GL_TEXTURE_ENV_COLOR) {
        fgl_change();
        for (int i = 0; i < 4; ++i) CTX->env_color[i] = v[i] < 0.0f ? 0.0f : v[i] > 1.0f ? 1.0f : v[i];
        CTX->dirty |= D_FS;
    } else {
        fgl_error(GL_INVALID_ENUM);
    }
}

static void tex_env(GLenum target, GLenum pname, const float *v) {
    uint32_t a[6] = {target, pname, 0, 0, 0, 0};
    for (int i = 0; i < 4; ++i) a[2 + i] = fgl_float_bits(v[i]);
    fgl_api(OP_TEX_ENV, 6, a);
}

void glTexEnvi(GLenum target, GLenum pname, GLint param) {
    float v[4] = {(float)param, 0, 0, 0};
    tex_env(target, pname, v);
}
void fgl_TexEnvf(GLenum target, GLenum pname, GLuint param) {
    float v[4] = {fgl_bits_float(param), 0, 0, 0};
    tex_env(target, pname, v);
}
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params) {
    float v[4] = {params[0], 0, 0, 0};
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 1; i < 4; ++i) v[i] = params[i];
    tex_env(target, pname, v);
}
void glTexEnviv(GLenum target, GLenum pname, const GLint *params) {
    float v[4] = {(float)params[0], 0, 0, 0};
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; ++i) v[i] = (float)params[i] / 2147483647.0f;
    tex_env(target, pname, v);
}

void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params) {
    if (target != GL_TEXTURE_ENV) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_ENV_MODE) params[0] = (float)CTX->env_mode;
    else if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; ++i) params[i] = CTX->env_color[i];
    else fgl_error(GL_INVALID_ENUM);
}

void glGetTexEnviv(GLenum target, GLenum pname, GLint *params) {
    if (target != GL_TEXTURE_ENV) {
        fgl_error(GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_ENV_MODE) params[0] = (GLint)CTX->env_mode;
    else if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; ++i) params[i] = (GLint)(CTX->env_color[i] * 2147483647.0f);
    else fgl_error(GL_INVALID_ENUM);
}

void glPixelStorei(GLenum pname, GLint param) {
    switch (pname) {
    case GL_UNPACK_ALIGNMENT:
    case GL_PACK_ALIGNMENT:
        if (param != 1 && param != 2 && param != 4 && param != 8) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        if (pname == GL_UNPACK_ALIGNMENT) CTX->unpack_alignment = param;
        else CTX->pack_alignment = param;
        return;
    case GL_UNPACK_ROW_LENGTH:
    case GL_UNPACK_SKIP_ROWS:
    case GL_UNPACK_SKIP_PIXELS:
        if (param < 0) {
            fgl_error(GL_INVALID_VALUE);
            return;
        }
        if (pname == GL_UNPACK_ROW_LENGTH) CTX->unpack_row_length = param;
        else if (pname == GL_UNPACK_SKIP_ROWS) CTX->unpack_skip_rows = param;
        else CTX->unpack_skip_pixels = param;
        return;
    case GL_UNPACK_SWAP_BYTES: case GL_UNPACK_LSB_FIRST: case GL_PACK_ROW_LENGTH: case GL_PACK_SKIP_ROWS:
    case GL_PACK_SKIP_PIXELS: case GL_PACK_SWAP_BYTES: case GL_PACK_LSB_FIRST:
        return; /* no effect on 8-bit components */
    default: fgl_error(GL_INVALID_ENUM); return;
    }
}
