/* objview [-h] [-s] [-g] [-f] [-n] file.obj: shows a Wavefront OBJ model
 * (doc/spec_Foundation_shell.md §10.3). The file is read by the WAL "obj"
 * (libobj: MTL materials); texture images are decoded by stb_image from the
 * WAL "stb".
 *
 * The model is drawn with physically based shaders through libgl
 * (objview_pbr.c). -g and -f draw it with the VPU's own lighting instead, as
 * does a VPU or a memory size the shaders do not fit: the whole model is then
 * uploaded once with MODEL_UPLOAD, so a frame is a CLEAR, three matrices and
 * one DRAW_MODEL in a single write. Builds for a machine without an MMU and for
 * the FPGA define OBJVIEW_NO_PBR and have only this view (boot/build.py).
 * The console is switched to a matching screen size while the model is shown.
 *   -h  640x480      -s  smooth normals when the file has none      -n  no spin
 *   -g  Gouraud shading      -f  flat shading (g switches between the two)
 */
#include "cmd.h"
#include "objview.h"
#include <foundation/keyboard.h>
#include <foundation/libobj.h>
#include <foundation/libstb.h>
#include <foundation/vpu.h>

#define USAGE "objview [-h] [-s] [-g] [-f] [-n] file.obj"
#define MAX_TRIANGLES 18000u /* MODEL_UPLOAD is at most 3 + 512 Ki words */
#define MAX_MATERIALS 64u
#define MODEL_ID 0x216u
#define TEXTURE_BASE 0x2160u /* + material index */
#define WHITE_TEXTURE (TEXTURE_BASE + MAX_MATERIALS) /* 1x1, for untextured faces */
#define DEFAULT_COLOR 0xC8C8C8FFu /* faces without a material */

/* HID page 7 usages. */
#define KEY_RIGHT 0x4Fu
#define KEY_LEFT 0x50u
#define KEY_DOWN 0x51u
#define KEY_UP 0x52u

static fnd_handle vpu;
static const char *failed; /* what an error message is about */
/* The first file that was skipped. Reported after the view, because switching
 * the console's screen size clears it. */
static char warning_path[CPT_OBJ_PATH_CAP];
static fnd_status warning;

void warn(const char *path, fnd_status status) {
    if (warning != FND_OK) return;
    warning = status;
    for (uint32_t i = 0; i + 1u < sizeof warning_path && path[i]; ++i) warning_path[i] = path[i];
}

/* ---- math --------------------------------------------------------------- */

float inverse_sqrt(float x) {
    if (!(x > 1e-20f)) return 0.0f;
    union { float f; uint32_t u; } v = {x};
    v.u = 0x5F3759DFu - (v.u >> 1);
    for (int i = 0; i < 3; ++i) v.f *= 1.5f - 0.5f * x * v.f * v.f;
    return v.f;
}

float sine(float a) {
    while (a > PI) a -= 2.0f * PI;
    while (a < -PI) a += 2.0f * PI;
    if (a > PI / 2) a = PI - a;
    if (a < -PI / 2) a = -PI - a;
    float s = a * a;
    return a * (1.0f - s / 6.0f * (1.0f - s / 20.0f * (1.0f - s / 42.0f * (1.0f - s / 72.0f))));
}

float cosine(float a) { return sine(a + PI / 2); }

vec3 sub(vec3 a, vec3 b) { return (vec3){a.x - b.x, a.y - b.y, a.z - b.z}; }

vec3 cross(vec3 a, vec3 b) {
    return (vec3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

vec3 normalized(vec3 a) {
    float k = inverse_sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return k == 0.0f ? (vec3){0.0f, 0.0f, 1.0f} : (vec3){a.x * k, a.y * k, a.z * k};
}

/* ---- textures ----------------------------------------------------------- */

/* The whole file; stb_image reads from memory. */
static fnd_status load(const char *path, uint8_t **data, uint32_t *size) {
    fnd_stat_t st;
    failed = path;
    fnd_status status = fnd_path_stat(path, &st);
    if (status != FND_OK) return status;
    if (st.type == FND_TYPE_DIR) return FND_E_IS_DIR;
    if (st.size_hi || !st.size_lo || st.size_lo > CPT_OBJ_FILE_LIMIT) return FND_E_LIMIT;
    uint8_t *buf = fnd_mem_alloc(st.size_lo);
    if (!buf) return FND_E_NO_MEMORY;
    fnd_handle h;
    status = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    uint32_t at = 0;
    if (status == FND_OK) {
        while (at < st.size_lo) {
            uint32_t got = 0;
            status = fnd_read(h, buf + at, st.size_lo - at, &got);
            if (status != FND_OK || !got) break;
            at += got;
        }
        fnd_close(h);
    }
    if (status != FND_OK) {
        fnd_mem_free(buf);
        return status;
    }
    *data = buf;
    *size = at;
    return FND_OK;
}

static fnd_status check_vpu(void) {
    fnd_vpu_status st;
    fnd_status status = fnd_vpu_wait_idle(vpu, FND_FOREVER);
    if (status == FND_OK) status = fnd_vpu_get_status(vpu, 0, &st);
    if (status != FND_OK) return status;
    return st.status & (FND_VPU_STATUS_STICKY & ~FND_VPU_STATUS_DONE) ? FND_E_IO : FND_OK;
}

/* RGBA bytes to TEXTURE_UPLOAD. Alpha is forced opaque: the VPU does not blend,
 * and a transparent texel would show the console through the model. */
static fnd_status upload_texture(uint32_t id, const uint8_t *rgba, uint32_t w, uint32_t h) {
    uint32_t pixels = w * h, count = 4u + (pixels + 1u) / 2u;
    uint32_t *words = fnd_mem_alloc(count * 4u);
    if (!words) return FND_E_NO_MEMORY;
    words[0] = FND_VPU_OP_TEXTURE_UPLOAD | (count - 1u);
    words[1] = id;
    words[2] = w;
    words[3] = h;
    for (uint32_t i = 0; i < pixels; i += 2u) {
        uint32_t packed = 0;
        for (uint32_t k = 0; k < 2u; ++k) {
            uint32_t texel = 0;
            if (i + k < pixels) {
                const uint8_t *p = rgba + (i + k) * 4u;
                texel = (uint32_t)(p[0] >> 4) << 12 | (uint32_t)(p[1] >> 4) << 8 | (uint32_t)(p[2] >> 4) << 4 | 15u;
            }
            packed = packed << 16 | texel;
        }
        words[4u + i / 2u] = packed;
    }
    fnd_status status = fnd_vpu_upload(vpu, words, count);
    fnd_mem_free(words);
    return status;
}

fnd_status load_image(const char *path, int width, int height, int limit, uint8_t **out, int *out_width,
                      int *out_height) {
    uint8_t *file;
    uint32_t size;
    fnd_status status = load(path, &file, &size);
    if (status != FND_OK) return status;
    int w = 0, h = 0, channels = 0;
    uint8_t *image = stbi_load_from_memory(file, (int)size, &w, &h, &channels, 4);
    fnd_mem_free(file);
    if (!image) {
        failed = path;
        return FND_E_FORMAT;
    }
    int tw = width ? width : w > limit ? limit : w, th = height ? height : h > limit ? limit : h;
    /* Nearest samples: the VPU samples nearest too, and this stays integer. */
    uint8_t *scaled = fnd_mem_alloc((uint32_t)(tw * th) * 4u);
    if (!scaled) {
        stbi_image_free(image);
        return FND_E_NO_MEMORY;
    }
    for (int y = 0; y < th; ++y) {
        const uint32_t *row = (const uint32_t *)image + (uint32_t)((y * h + h / 2) / th) * (uint32_t)w;
        for (int x = 0; x < tw; ++x) ((uint32_t *)scaled)[y * tw + x] = row[(x * w + w / 2) / tw];
    }
    stbi_image_free(image);
    *out = scaled;
    *out_width = tw;
    *out_height = th;
    return FND_OK;
}

static fnd_status load_texture(const char *path, uint32_t id) {
    uint8_t *pixels;
    int w, h;
    fnd_status status = load_image(path, 0, 0, TEXTURE_LIMIT, &pixels, &w, &h);
    if (status != FND_OK) return status;
    status = upload_texture(id, pixels, (uint32_t)w, (uint32_t)h);
    fnd_mem_free(pixels);
    return status;
}

/* ---- materials ---------------------------------------------------------- */

static uint32_t channel(float v) { return v <= 0.0f ? 0u : v >= 1.0f ? 255u : (uint32_t)(v * 255.0f + 0.5f); }

/* Vertex colour and texture ID of each material. A missing or unreadable image
 * is reported and the material stays untextured. */
static fnd_status load_materials(const cpt_obj *obj, uint32_t *colors, uint32_t *textures) {
    if (obj->material_count > MAX_MATERIALS) return FND_E_LIMIT;
    for (uint32_t i = 0; i < obj->material_count; ++i) {
        const cpt_obj_material *m = &obj->materials[i];
        colors[i] = channel(m->diffuse.x) << 24 | channel(m->diffuse.y) << 16 | channel(m->diffuse.z) << 8 | 255u;
        textures[i] = WHITE_TEXTURE;
        if (!m->diffuse_map[0]) continue;
        fnd_status status = load_texture(m->diffuse_map, TEXTURE_BASE + i);
        if (status == FND_OK) {
            textures[i] = TEXTURE_BASE + i;
        } else if (status == FND_E_NOT_FOUND || status == FND_E_FORMAT) {
            warn(m->diffuse_map, status);
        } else {
            return status;
        }
    }
    return FND_OK;
}

/* The positions centred and scaled into the unit sphere, or 0 without memory. */
static vec3 *normalize_model(const cpt_obj *obj) {
    const vec3 *p = obj->positions;
    const cpt_obj_corner *c = obj->corners;
    vec3 *out = fnd_mem_alloc(obj->position_count * sizeof(vec3));
    if (!out) return 0;
    vec3 low = p[c[0].v], high = low;
    for (uint32_t i = 1; i < obj->triangle_count * 3u; ++i) {
        vec3 v = p[c[i].v];
        if (v.x < low.x) low.x = v.x;
        if (v.y < low.y) low.y = v.y;
        if (v.z < low.z) low.z = v.z;
        if (v.x > high.x) high.x = v.x;
        if (v.y > high.y) high.y = v.y;
        if (v.z > high.z) high.z = v.z;
    }
    vec3 mid = {(low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f, (low.z + high.z) * 0.5f};
    vec3 half = sub(high, mid);
    float scale = inverse_sqrt(half.x * half.x + half.y * half.y + half.z * half.z);
    if (scale == 0.0f) scale = 1.0f;
    for (uint32_t i = 0; i < obj->position_count; ++i) {
        vec3 v = sub(p[i], mid);
        out[i] = (vec3){v.x * scale, v.y * scale, v.z * scale};
    }
    return out;
}

/* ---- upload ------------------------------------------------------------- */

static uint32_t bits(float f) {
    union { float f; uint32_t u; } v = {f};
    return v.u;
}

static float floor_of(float v) {
    if (!(v > -1e6f && v < 1e6f)) return 0.0f;
    int32_t i = (int32_t)v;
    return (float)(i > v ? i - 1 : i);
}

/* One MODEL_UPLOAD for all triangles: texture ID, then three vertices of
 * position, normal, UV and colour (spec_VPU.md §6.6). */
static fnd_status upload_model(const cpt_obj *obj, const vec3 *p, const uint32_t *colors,
                               const uint32_t *textures, int smooth) {
    const vec3 *vn = obj->normals;
    const cpt_obj_vec2 *vt = obj->texcoords;
    const cpt_obj_corner *c = obj->corners;
    uint32_t triangles = obj->triangle_count, count = 3u + triangles * 28u;
    vec3 *vertex_normals = 0;
    if (smooth) { /* area weighted face normals summed per position */
        vertex_normals = fnd_mem_alloc(obj->position_count * sizeof(vec3));
        if (!vertex_normals) return FND_E_NO_MEMORY;
        for (uint32_t i = 0; i < obj->position_count; ++i) vertex_normals[i] = (vec3){0.0f, 0.0f, 0.0f};
        for (uint32_t i = 0; i < triangles * 3u; i += 3u) {
            vec3 face = cross(sub(p[c[i + 1u].v], p[c[i].v]), sub(p[c[i + 2u].v], p[c[i].v]));
            for (uint32_t k = 0; k < 3u; ++k) {
                vec3 *sum = &vertex_normals[c[i + k].v];
                sum->x += face.x;
                sum->y += face.y;
                sum->z += face.z;
            }
        }
    }
    uint32_t *words = fnd_mem_alloc(count * 4u);
    if (!words) return FND_E_NO_MEMORY;
    uint32_t *out = words;
    *out++ = FND_VPU_OP_MODEL_UPLOAD | (count - 1u);
    *out++ = MODEL_ID;
    *out++ = triangles;
    for (uint32_t i = 0; i < triangles; ++i, c += 3) {
        uint32_t m = obj->materials_of[i];
        uint32_t color = m == CPT_OBJ_NO_MATERIAL ? DEFAULT_COLOR : colors[m];
        uint32_t texture = m == CPT_OBJ_NO_MATERIAL ? WHITE_TEXTURE : textures[m];
        vec3 face = normalized(cross(sub(p[c[1].v], p[c[0].v]), sub(p[c[2].v], p[c[0].v])));
        int textured = texture != WHITE_TEXTURE && c[0].t >= 0 && c[1].t >= 0 && c[2].t >= 0;
        /* The VPU clamps UVs: shift repeated coordinates back to the first tile. */
        float du = 0.0f, dv = 0.0f;
        if (textured) {
            float u = vt[c[0].t].u, v = vt[c[0].t].v;
            for (uint32_t k = 1; k < 3u; ++k) {
                if (vt[c[k].t].u < u) u = vt[c[k].t].u;
                if (vt[c[k].t].v < v) v = vt[c[k].t].v;
            }
            du = floor_of(u);
            dv = floor_of(v);
        }
        *out++ = textured ? texture : WHITE_TEXTURE;
        for (uint32_t k = 0; k < 3u; ++k) {
            vec3 at = p[c[k].v];
            vec3 n = c[k].n >= 0 ? vn[c[k].n] : vertex_normals ? normalized(vertex_normals[c[k].v]) : face;
            *out++ = bits(at.x);
            *out++ = bits(at.y);
            *out++ = bits(at.z);
            *out++ = bits(n.x);
            *out++ = bits(n.y);
            *out++ = bits(n.z);
            /* OBJ's v grows upwards, texture rows grow downwards. */
            *out++ = bits(textured ? vt[c[k].t].u - du : 0.0f);
            *out++ = bits(textured ? 1.0f - (vt[c[k].t].v - dv) : 0.0f);
            *out++ = color;
        }
    }
    fnd_status status = fnd_vpu_upload(vpu, words, count);
    fnd_mem_free(words);
    if (vertex_normals) fnd_mem_free(vertex_normals);
    return status;
}

/* ---- view --------------------------------------------------------------- */

static fnd_status submit(const uint32_t *words, uint32_t count) {
    uint32_t at = 0;
    while (at < count) {
        uint32_t done = 0;
        fnd_status status = fnd_vpu_submit(vpu, words + at, count - at, &done);
        if (status != FND_OK && status != FND_E_WOULD_BLOCK) return status;
        at += done;
    }
    return FND_OK;
}

static uint32_t *put_matrix(uint32_t *out, uint32_t id, const float m[16]) {
    *out++ = FND_VPU_OP_SET_MATRIX | 17u;
    *out++ = id;
    for (uint32_t i = 0; i < 16u; ++i) *out++ = bits(m[i]);
    return out;
}

/* Lighting on, one white light up and to the right of the viewer. */
static fnd_status setup(void) {
    uint32_t words[3 + 8 * 18], *out = words;
    *out++ = FND_VPU_OP_SET_STATE | 2u;
    *out++ = 1u; /* lighting */
    *out++ = 1u;
    for (uint32_t light = 0; light < 8u; ++light) {
        *out++ = FND_VPU_OP_SET_LIGHT | 17u;
        *out++ = light;
        *out++ = light == 0;
        for (uint32_t i = 0; i < 3u; ++i) *out++ = bits(0.3f);  /* ambient */
        for (uint32_t i = 0; i < 3u; ++i) *out++ = bits(0.75f); /* diffuse */
        for (uint32_t i = 0; i < 3u; ++i) *out++ = bits(0.08f); /* specular */
        for (uint32_t i = 0; i < 3u; ++i) *out++ = bits(0.0f);  /* emission */
        *out++ = bits(20.0f);
        *out++ = bits(30.0f);
        *out++ = bits(40.0f);
    }
    return submit(words, (uint32_t)(out - words));
}

static fnd_status draw(float yaw, float pitch, float distance, uint32_t mode) {
    float sy = sine(yaw), cy = cosine(yaw), sx = sine(pitch), cx = cosine(pitch);
    /* model = Rx(pitch) * Ry(yaw), row major */
    float model[16] = {cy, 0, sy, 0, sx * sy, cx, -sx * cy, 0, -cx * sy, sx, cx * cy, 0, 0, 0, 0, 1};
    float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -distance, 0, 0, 0, 1};
    /* 45 degrees vertically, 4:3, depth 0..1 from near 0.05 to far 100 */
    float near = 0.05f, far = 100.0f, f = 2.41421356f;
    float projection[16] = {f * 0.75f, 0, 0, 0, 0, f, 0, 0,
                            0, 0, far / (near - far), near * far / (near - far), 0, 0, -1, 0};
    uint32_t words[4 + 3 * 18 + 3], *out = words;
    *out++ = FND_VPU_OP_CLEAR | 3u;
    *out++ = 3u;
    *out++ = 0x182030FFu;
    *out++ = bits(1.0f);
    out = put_matrix(out, FND_VPU_MATRIX_MODEL, model);
    out = put_matrix(out, FND_VPU_MATRIX_VIEW, view);
    out = put_matrix(out, FND_VPU_MATRIX_PROJECTION, projection);
    *out++ = FND_VPU_OP_DRAW_MODEL | 2u;
    *out++ = MODEL_ID;
    *out++ = mode;
    return submit(words, (uint32_t)(out - words));
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

static int held(const fnd_keyboard *keys, uint32_t usage) {
    return (int)((keys->down[usage / 32u] | keys->pressed[usage / 32u]) >> (usage % 32u) & 1u);
}

/* Arrows turn, + and - zoom, space starts and stops the spin, g changes between
 * Gouraud and flat shading, r resets, q or Esc quits. */
fnd_status view_input(view_state *view) {
    fnd_key_t key;
    fnd_status status;
    while ((status = fnd_con_pollkey(&key)) == FND_OK) {
        uint32_t ch = key.code == FND_KEY_CHAR ? key.ch : 0u;
        if (key.code == FND_KEY_ESC || ch == 'q') {
            view->quit = 1;
            return FND_OK;
        }
        if (ch == ' ') view->spin = !view->spin;
        if (ch == 'g') view->flat = !view->flat;
        if (ch == 'r') view->yaw = 0.6f, view->pitch = 0.4f, view->distance = 3.0f;
        if ((ch == '+' || ch == '=') && view->distance > 1.3f) view->distance *= 0.9f;
        if (ch == '-' && view->distance < 30.0f) view->distance *= 1.1f;
        view->dirty = 1;
    }
    if (status != FND_END) return status;
    fnd_keyboard keys;
    status = fnd_con_key_state(&keys);
    if (status != FND_OK) return status;
    float turn = 0.0f, tilt = 0.0f;
    if (held(&keys, KEY_LEFT)) turn -= 0.08f;
    if (held(&keys, KEY_RIGHT)) turn += 0.08f;
    if (held(&keys, KEY_UP)) tilt -= 0.08f;
    if (held(&keys, KEY_DOWN)) tilt += 0.08f;
    if (view->spin) turn += 0.03f;
    if (turn != 0.0f || tilt != 0.0f) view->dirty = 1;
    view->yaw += turn;
    view->pitch += tilt;
    return FND_OK;
}

static fnd_status view_loop(int spin, int flat) {
    view_state view = {0.6f, 0.4f, 3.0f, spin, flat, 1, 0};
    for (;;) {
        fnd_status status = view_input(&view);
        if (status != FND_OK || view.quit) return status;
        if (view.dirty) {
            status = draw(view.yaw, view.pitch, view.distance, view.flat ? 1u : 2u); /* FLAT or GOURAUD */
            if (status == FND_OK) status = check_vpu();
            if (status != FND_OK) return status;
            view.dirty = 0;
        }
        fnd_sys_sleep(1);
    }
}

/* The console picks the screen size: 320x240 or 640x480 to match the VPU, so
 * the picture fills the display. Failures (a UART console) are ignored. */
static fnd_status console_display(uint32_t op, uint32_t mode, uint32_t *old) {
    uint32_t args[4] = {mode, 0, 0, 0};
    fnd_msg reply;
    fnd_status status = fnd_call(fnd_console(), op, args, 0, 0, 0, 0, &reply);
    if (status == FND_OK && old) *old = reply.a0;
    return status;
}

static int32_t objview(uint32_t argc) {
    const char *path = 0;
    uint32_t high = 0;
    int smooth = 0, spin = 1, flat = 0, pbr = 1;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *a = fnd_argv(i);
        if (equal(a, "-h")) high = 1u;
        else if (equal(a, "-s")) smooth = 1;
        else if (equal(a, "-g")) pbr = 0;
        else if (equal(a, "-f")) pbr = 0, flat = 1;
        else if (equal(a, "-n")) spin = 0;
        else if (a[0] == '-' || path) return cmd_usage(USAGE);
        else path = a;
    }
    if (!path) return cmd_usage(USAGE);

    static cpt_obj_error error;
    cpt_obj *obj = 0;
    fnd_status status = cpt_obj_load(path, MAX_TRIANGLES, &obj, &error);
    if (status != FND_OK) {
        cmd_err("objview: ");
        cmd_err(error.path);
        if (error.line) {
            char text[12];
            uint32_t n = sizeof text - 1u, line = error.line;
            text[n] = 0;
            do text[--n] = (char)('0' + line % 10u);
            while (line /= 10u);
            cmd_err(":");
            cmd_err(text + n);
        }
        cmd_err(": ");
        cmd_err(fnd_strerror(status));
        cmd_err("\n");
        return status;
    }
    if (obj->missing_library[0]) warn(obj->missing_library, FND_E_NOT_FOUND);

    if (obj->material_count > MAX_MATERIALS) {
        cpt_obj_free(obj);
        return cmd_report("objview", path, FND_E_LIMIT);
    }
#ifdef OBJVIEW_NO_PBR
    (void)pbr;
#else
    if (pbr) { /* libgl opens /dev/vpu itself */
        int shown = 0;
        vec3 *positions = normalize_model(obj);
        failed = path;
        status = positions ? objview_pbr(obj, positions, smooth, spin, high, &shown, &failed) : FND_E_NO_MEMORY;
        fnd_mem_free(positions);
        if (!shown && (status == FND_E_UNSUPPORTED || status == FND_E_NO_MEMORY)) {
            warn("PBR", status); /* the plain view needs less */
        } else {
            cpt_obj_free(obj);
            if (warning != FND_OK) cmd_report("objview", warning_path, warning);
            return status == FND_OK ? FND_OK : cmd_report("objview", failed, status);
        }
    }
#endif
    status = fnd_file_open("/dev/vpu", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &vpu);
    if (status != FND_OK) return cmd_report("objview", "/dev/vpu", status);
    static const uint8_t white[4] = {255, 255, 255, 255};
    uint32_t colors[MAX_MATERIALS], textures[MAX_MATERIALS];
    failed = "/dev/vpu";
    status = upload_texture(WHITE_TEXTURE, white, 1, 1);
    if (status == FND_OK) {
        failed = path;
        status = load_materials(obj, colors, textures);
    }
    if (status == FND_OK) {
        failed = path;
        vec3 *positions = normalize_model(obj);
        status = positions ? upload_model(obj, positions, colors, textures, smooth) : FND_E_NO_MEMORY;
        fnd_mem_free(positions);
    }
    cpt_obj_free(obj);
    if (status == FND_OK) status = check_vpu();
    if (status == FND_OK) {
        failed = "/dev/vpu";
        if (high) status = fnd_vpu_set_resolution(vpu, 1);
        if (status == FND_OK) status = setup();
        if (status == FND_OK) {
            uint32_t old = 0;
            int restore = console_display(FND_CON_GET_DISPLAY, 0, &old) == FND_OK &&
                          console_display(FND_CON_SET_DISPLAY, high ? FND_CON_DISPLAY_8X16 : FND_CON_DISPLAY_40, 0) ==
                              FND_OK;
            status = view_loop(spin, flat);
            if (restore) (void)console_display(FND_CON_SET_DISPLAY, old, 0);
        }
    }
    fnd_close(vpu); /* clears the VPU plane and restores the output GP */
    if (warning != FND_OK) cmd_report("objview", warning_path, warning);
    return status == FND_OK ? FND_OK : cmd_report("objview", failed, status);
}

CMD_MAIN(objview)
