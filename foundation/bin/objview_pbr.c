/* The default view of objview: physically based shaders through libgl
 * (doc/spec_Foundation_shell.md §10.3). The materials are Kd and map_Kd plus
 * the PBR statements of MTL (cpt_obj_pbr). The fragment shader is longer than
 * VSIv1 allows, so the VPU needs VSIv2.
 *
 * Triangles are grouped by material into one vertex array; a frame is one
 * glDrawArrays per material. */
#include "cmd.h"
#include "objview.h"
#include "pbr_glsl.h"
#include <GL/fndgl.h>

#define DEFAULT_GRAY (200.0f / 255.0f) /* faces without a material */

typedef struct {
    float position[3], normal[3], tangent[4], uv[2];
} vertex_t;

/* One material as it is drawn; the last group has no material. */
typedef struct {
    uint32_t first, count; /* vertices */
    float color[3], metallic, roughness;
    GLuint albedo, normal, orm;
} group_t;

static const char *const VERTEX =
    "attribute vec3 position;\n"
    "attribute vec3 normal;\n"
    "attribute vec4 tangent;\n"
    "attribute vec2 uv;\n"
    "uniform mat4 viewproj;\n"
    "uniform mat4 model;\n"
    "varying vec3 vNormal;\n"
    "varying vec4 vTangent;\n"
    "varying vec3 vPosition;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  vec4 p = model * vec4(position, 1.0);\n"
    "  vPosition = p.xyz;\n"
    "  vNormal = (model * vec4(normal, 0.0)).xyz;\n"
    "  vTangent = vec4((model * vec4(tangent.xyz, 0.0)).xyz, tangent.w);\n"
    "  vUv = uv;\n"
    "  gl_Position = viewproj * p;\n"
    "}\n";

static const char *const FRAGMENT =
    "uniform sampler2D albedoMap;\n"
    "uniform sampler2D normalMap;\n"
    "uniform sampler2D ormMap;\n"
    "uniform vec3 color;\n"
    "uniform vec2 material;\n"
    "varying vec3 vNormal;\n"
    "varying vec4 vTangent;\n"
    "varying vec3 vPosition;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  vec3 base = texture2D(albedoMap, vUv).rgb * color;\n"
    "  vec3 m = texture2D(normalMap, vUv).rgb * 2.0 - 1.0;\n"
    "  vec2 orm = texture2D(ormMap, vUv).gb * material;\n"
    "  vec3 n = normalize(vNormal);\n"
    "  vec3 t = normalize(vTangent.xyz);\n"
    "  vec3 b = cross(n, t) * vTangent.w;\n"
    "  n = normalize(t * m.x + b * m.y + n * m.z);\n"
    "  gl_FragColor = vec4(shade(n, vPosition, base * base, orm.y, max(orm.x, 0.05), 1.0), 1.0);\n"
    "}\n";

static GLuint build_program(void) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram();
    const char *fragments[2] = {PBR_LIGHTING, FRAGMENT};
    glShaderSource(vs, 1, &VERTEX, 0);
    glShaderSource(fs, 2, fragments, 0);
    glCompileShader(vs);
    glCompileShader(fs);
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "position");
    glBindAttribLocation(program, 1, "normal");
    glBindAttribLocation(program, 2, "tangent");
    glBindAttribLocation(program, 3, "uv");
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    return ok ? program : 0;
}

/* ---- textures ----------------------------------------------------------- */

/* RGBA8 pixels to a texture with mipmaps. NO_MEMORY when the VPU heap has no
 * room for all of them. */
static fnd_status make_texture(const uint8_t *pixels, int w, int h, GLuint *name) {
    glGenTextures(1, name);
    glBindTexture(GL_TEXTURE_2D, *name);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    if (glGetError() != GL_NO_ERROR) return FND_E_NO_MEMORY;
    GLint level1 = 0;
    if (w > 1 || h > 1) glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, GL_TEXTURE_WIDTH, &level1);
    else level1 = 1;
    return level1 ? FND_OK : FND_E_NO_MEMORY;
}

/* The image of a material map. A missing or unreadable one is reported and
 * leaves *pixels 0. */
static fnd_status optional_image(const char *path, int w, int h, int limit, uint8_t **pixels, int *out_w,
                                 int *out_h) {
    *pixels = 0;
    if (!path[0]) return FND_OK;
    fnd_status status = load_image(path, w, h, limit, pixels, out_w, out_h);
    if (status == FND_E_NOT_FOUND || status == FND_E_FORMAT) {
        warn(path, status);
        return FND_OK;
    }
    return status;
}

static fnd_status albedo_texture(const char *path, int limit, GLuint *name) {
    uint8_t *pixels;
    int w, h;
    fnd_status status = optional_image(path, 0, 0, limit, &pixels, &w, &h);
    if (status != FND_OK || !pixels) return status;
    for (int i = 0; i < w * h; ++i) pixels[i * 4 + 3] = 255;
    status = make_texture(pixels, w, h, name);
    fnd_mem_free(pixels);
    return status;
}

/* A grey image is a height map, which the shader does not use. */
static fnd_status normal_texture(const char *path, int limit, GLuint *name) {
    uint8_t *pixels;
    int w, h, grey = 1;
    fnd_status status = optional_image(path, 0, 0, limit, &pixels, &w, &h);
    if (status != FND_OK || !pixels) return status;
    for (int i = 0; i < w * h; ++i) {
        const uint8_t *p = pixels + i * 4;
        if (p[0] != p[1] || p[1] != p[2]) grey = 0;
    }
    if (grey) warn(path, FND_E_FORMAT);
    else status = make_texture(pixels, w, h, name);
    fnd_mem_free(pixels);
    return status;
}

/* map_Pr and map_Pm packed as glTF's ORM: roughness in G, metallic in B. A map
 * replaces the factor. */
static fnd_status orm_texture(const cpt_obj_pbr *p, int limit, group_t *g) {
    uint8_t *rough, *metal = 0;
    int w = 0, h = 0;
    fnd_status status = optional_image(p->roughness_map, 0, 0, limit, &rough, &w, &h);
    if (status != FND_OK) return status;
    status = optional_image(p->metallic_map, w, h, limit, &metal, &w, &h);
    if (status == FND_OK && (rough || metal)) {
        uint8_t *orm = fnd_mem_alloc((uint32_t)(w * h) * 4u);
        if (!orm) status = FND_E_NO_MEMORY;
        else {
            for (int i = 0; i < w * h; ++i) {
                orm[i * 4] = 255;
                orm[i * 4 + 1] = rough ? rough[i * 4] : 255;
                orm[i * 4 + 2] = metal ? metal[i * 4] : 255;
                orm[i * 4 + 3] = 255;
            }
            status = make_texture(orm, w, h, &g->orm);
            fnd_mem_free(orm);
            if (rough) g->roughness = 1.0f;
            if (metal) g->metallic = 1.0f;
        }
    }
    if (rough) fnd_mem_free(rough);
    if (metal) fnd_mem_free(metal);
    return status;
}

static fnd_status try_materials(const cpt_obj *obj, group_t *groups, int limit, GLuint white, GLuint flat) {
    for (uint32_t i = 0; i < obj->material_count; ++i) {
        group_t *g = &groups[i];
        const cpt_obj_material *m = &obj->materials[i];
        const cpt_obj_pbr *p = &obj->pbr[i];
        g->color[0] = m->diffuse.x, g->color[1] = m->diffuse.y, g->color[2] = m->diffuse.z;
        g->roughness = p->roughness;
        g->metallic = p->metallic;
        g->albedo = g->orm = white;
        g->normal = flat;
        fnd_status status = albedo_texture(m->diffuse_map, limit, &g->albedo);
        if (status == FND_OK) status = normal_texture(p->normal_map, limit, &g->normal);
        if (status == FND_OK) status = orm_texture(p, limit, g);
        if (status != FND_OK) return status;
    }
    return FND_OK;
}

/* All material textures, halving their size until they fit in the VPU heap. */
static fnd_status load_materials(const cpt_obj *obj, group_t *groups) {
    static const uint8_t white_pixel[4] = {255, 255, 255, 255}, flat_pixel[4] = {128, 128, 255, 255};
    for (int limit = TEXTURE_LIMIT;; limit /= 2) {
        GLuint white = 0, flat = 0;
        fnd_status status = make_texture(white_pixel, 1, 1, &white);
        if (status == FND_OK) status = make_texture(flat_pixel, 1, 1, &flat);
        if (status == FND_OK) status = try_materials(obj, groups, limit, white, flat);
        if (status != FND_E_NO_MEMORY || limit <= 16) {
            group_t *none = &groups[obj->material_count];
            none->color[0] = none->color[1] = none->color[2] = DEFAULT_GRAY;
            none->roughness = 0.5f;
            none->metallic = 0.0f;
            none->albedo = none->orm = white;
            none->normal = flat;
            return status;
        }
        for (GLuint name = 1; name < 512; ++name) glDeleteTextures(1, &name);
    }
}

/* ---- mesh --------------------------------------------------------------- */

static void put3(float *to, vec3 v) { to[0] = v.x, to[1] = v.y, to[2] = v.z; }

static float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

/* The direction of increasing u on a triangle, orthogonal to the normal n, and
 * in w the sign that makes cross(n, t) * w point towards increasing v. Without
 * usable texture coordinates, any direction across n. */
static void tangent_of(float out[4], vec3 n, vec3 e1, vec3 e2, float du1, float dv1, float du2, float dv2) {
    float area = du1 * dv2 - du2 * dv1, sign = area < 0.0f ? -1.0f : 1.0f;
    vec3 t = {(e1.x * dv2 - e2.x * dv1) * sign, (e1.y * dv2 - e2.y * dv1) * sign, (e1.z * dv2 - e2.z * dv1) * sign};
    vec3 b = {(e2.x * du1 - e1.x * du2) * sign, (e2.y * du1 - e1.y * du2) * sign, (e2.z * du1 - e1.z * du2) * sign};
    float along = dot(t, n);
    t = (vec3){t.x - n.x * along, t.y - n.y * along, t.z - n.z * along};
    if (!(dot(t, t) > 1e-20f))
        t = cross(n, n.x < 0.9f && n.x > -0.9f ? (vec3){1.0f, 0.0f, 0.0f} : (vec3){0.0f, 1.0f, 0.0f});
    put3(out, normalized(t));
    out[3] = dot(cross(n, t), b) < 0.0f ? -1.0f : 1.0f;
}

/* The vertices of all triangles, grouped by material, or 0 without memory. */
static vertex_t *build_mesh(const cpt_obj *obj, const vec3 *p, group_t *groups, int smooth) {
    const vec3 *vn = obj->normals;
    const cpt_obj_vec2 *vt = obj->texcoords;
    uint32_t triangles = obj->triangle_count, materials = obj->material_count;
    vertex_t *out = fnd_mem_alloc(triangles * 3u * sizeof *out);
    vec3 *sums = 0;
    if (!out) return 0;
    if (smooth) { /* area weighted face normals summed per position */
        sums = fnd_mem_alloc(obj->position_count * sizeof *sums);
        if (!sums) {
            fnd_mem_free(out);
            return 0;
        }
        for (uint32_t i = 0; i < obj->position_count; ++i) sums[i] = (vec3){0.0f, 0.0f, 0.0f};
        for (uint32_t i = 0; i < triangles * 3u; i += 3u) {
            const cpt_obj_corner *c = &obj->corners[i];
            vec3 face = cross(sub(p[c[1].v], p[c[0].v]), sub(p[c[2].v], p[c[0].v]));
            for (uint32_t k = 0; k < 3u; ++k) {
                vec3 *sum = &sums[c[k].v];
                sum->x += face.x, sum->y += face.y, sum->z += face.z;
            }
        }
    }
    uint32_t at = 0;
    for (uint32_t m = 0; m <= materials; ++m) {
        groups[m].first = at;
        for (uint32_t i = 0; i < triangles; ++i) {
            uint32_t used = obj->materials_of[i];
            if ((used == CPT_OBJ_NO_MATERIAL ? materials : used) != m) continue;
            const cpt_obj_corner *c = &obj->corners[i * 3u];
            vec3 e1 = sub(p[c[1].v], p[c[0].v]), e2 = sub(p[c[2].v], p[c[0].v]);
            vec3 face = normalized(cross(e1, e2));
            int textured = c[0].t >= 0 && c[1].t >= 0 && c[2].t >= 0;
            float du1 = 0.0f, dv1 = 0.0f, du2 = 0.0f, dv2 = 0.0f;
            if (textured) {
                du1 = vt[c[1].t].u - vt[c[0].t].u, dv1 = vt[c[1].t].v - vt[c[0].t].v;
                du2 = vt[c[2].t].u - vt[c[0].t].u, dv2 = vt[c[2].t].v - vt[c[0].t].v;
            }
            for (uint32_t k = 0; k < 3u; ++k, ++at) {
                vertex_t *v = &out[at];
                vec3 n = c[k].n >= 0 ? normalized(vn[c[k].n]) : sums ? normalized(sums[c[k].v]) : face;
                put3(v->position, p[c[k].v]);
                put3(v->normal, n);
                tangent_of(v->tangent, n, e1, e2, du1, dv1, du2, dv2);
                /* OBJ's v grows upwards, texture rows grow downwards. */
                v->uv[0] = textured ? vt[c[k].t].u : 0.0f;
                v->uv[1] = textured ? 1.0f - vt[c[k].t].v : 0.0f;
            }
        }
        groups[m].count = at - groups[m].first;
    }
    if (sums) fnd_mem_free(sums);
    return out;
}

/* ---- view --------------------------------------------------------------- */

static void draw(GLuint program, const group_t *groups, uint32_t count, const view_state *view) {
    float sy = sine(view->yaw), cy = cosine(view->yaw), sx = sine(view->pitch), cx = cosine(view->pitch);
    /* model = Rx(pitch) * Ry(yaw), column major */
    const float model[16] = {cy, sx * sy, -cx * sy, 0, 0, cx, sx, 0, sy, -sx * cy, cx * cy, 0, 0, 0, 0, 1};
    /* 45 degrees vertically, 4:3, the camera at (0, 0, distance) */
    float near = 0.05f, far = 100.0f, f = 2.41421356f, d = view->distance;
    float a = (far + near) / (near - far), b = 2.0f * far * near / (near - far);
    const float viewproj[16] = {f * 0.75f, 0, 0, 0, 0, f, 0, 0, 0, 0, a, -1, 0, 0, b - a * d, d};
    glClearColor(24.0f / 255.0f, 32.0f / 255.0f, 48.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUniformMatrix4fv(glGetUniformLocation(program, "model"), 1, GL_FALSE, model);
    glUniformMatrix4fv(glGetUniformLocation(program, "viewproj"), 1, GL_FALSE, viewproj);
    glUniform3f(glGetUniformLocation(program, "eye"), 0.0f, 0.0f, d);
    GLint color = glGetUniformLocation(program, "color"), material = glGetUniformLocation(program, "material");
    for (uint32_t i = 0; i < count; ++i) {
        const group_t *g = &groups[i];
        if (!g->count) continue;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g->albedo);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, g->normal);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, g->orm);
        glUniform3f(color, g->color[0], g->color[1], g->color[2]);
        glUniform2f(material, g->roughness, g->metallic);
        glDrawArrays(GL_TRIANGLES, (GLint)g->first, (GLsizei)g->count);
    }
}

static void attribute(GLuint location, int size, const float *first) {
    glEnableVertexAttribArray(location);
    glVertexAttribPointer(location, size, GL_FLOAT, GL_FALSE, sizeof(vertex_t), first);
}

static fnd_status show(const cpt_obj *obj, const vec3 *positions, int smooth, int spin, group_t *groups,
                       int *shown, const char **failed) {
    /* Link first: the compiler needs about 1 MiB of the heap in one piece. */
    GLuint program = build_program();
    if (!program) {
        *failed = "shaders";
        return FND_E_UNSUPPORTED;
    }
    fnd_status status = load_materials(obj, groups);
    if (status != FND_OK) return status;
    vertex_t *mesh = build_mesh(obj, positions, groups, smooth);
    if (!mesh) return FND_E_NO_MEMORY;
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "albedoMap"), 0);
    glUniform1i(glGetUniformLocation(program, "normalMap"), 1);
    glUniform1i(glGetUniformLocation(program, "ormMap"), 2);
    /* A light up and to the right of the viewer, as in the /dev/vpu view. */
    vec3 light = normalized((vec3){20.0f, 30.0f, 40.0f});
    glUniform3f(glGetUniformLocation(program, "lightDir"), light.x, light.y, light.z);
    glUniform3f(glGetUniformLocation(program, "lightColor"), 2.6f, 2.45f, 2.2f);
    attribute(0, 3, mesh->position);
    attribute(1, 3, mesh->normal);
    attribute(2, 4, mesh->tangent);
    attribute(3, 2, mesh->uv);
    glEnable(GL_DEPTH_TEST);

    view_state view = {0.6f, 0.4f, 3.0f, spin, 0, 1, 0};
    while (status == FND_OK) {
        status = view_input(&view);
        if (status != FND_OK || view.quit) break;
        if (view.dirty) {
            draw(program, groups, obj->material_count + 1u, &view);
            status = fndglSwapBuffers();
            if (status == FND_OK && (glGetError() || fndglDeviceErrors())) status = FND_E_IO;
            if (status == FND_OK) *shown = 1;
            view.dirty = 0;
        }
        fnd_sys_sleep(1);
    }
    fnd_mem_free(mesh);
    return status;
}

fnd_status objview_pbr(const cpt_obj *obj, const vec3 *positions, int smooth, int spin, uint32_t high,
                       int *shown, const char **failed) {
    *shown = 0;
    fnd_status status = fndglInit(FNDGL_DOUBLE | (high ? FNDGL_HIGH : 0u));
    if (status != FND_OK) {
        *failed = "/dev/vpu";
        return status;
    }
    group_t *groups = fnd_mem_alloc((obj->material_count + 1u) * sizeof *groups);
    status = groups ? show(obj, positions, smooth, spin, groups, shown, failed) : FND_E_NO_MEMORY;
    if (groups) fnd_mem_free(groups);
    fndglTerminate();
    return status;
}
