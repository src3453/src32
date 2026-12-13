/* libobj (<foundation/libobj.h>): the WAL "obj". No static data holds an
 * address and there is no mutable static data: all state is in struct loader. */
#include <foundation/libobj.h>

typedef struct {
    uint32_t count, cap, size; /* elements, capacity, bytes per element */
    void *data;
} array;

struct loader {
    array positions, texcoords, normals, corners, materials_of, materials, pbr;
    uint32_t current, max_triangles;
    cpt_obj_error error;
    char missing[CPT_OBJ_PATH_CAP];
};

static void copy(void *to, const void *from, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
}

static uint32_t length(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static void set_text(char *to, const char *from, uint32_t cap) {
    uint32_t i = 0;
    for (; from[i] && i + 1u < cap; ++i) to[i] = from[i];
    to[i] = 0;
}

/* A new element at the end, or 0 without memory. */
static void *push(array *a) {
    if (a->count == a->cap) {
        uint32_t cap = a->cap ? a->cap * 2u : 64u;
        void *data = fnd_mem_alloc(cap * a->size);
        if (!data) return 0;
        copy(data, a->data, a->count * a->size);
        fnd_mem_free(a->data);
        a->data = data;
        a->cap = cap;
    }
    return (uint8_t *)a->data + a->size * a->count++;
}

/* ---- text --------------------------------------------------------------- */

/* The word at *p, NUL terminated in place; "" at the end of the line. */
static char *word(char **p) {
    char *s = *p;
    while (*s == ' ' || *s == '\t') ++s;
    char *e = s;
    while (*e && *e != ' ' && *e != '\t') ++e;
    if (*e) *e++ = 0;
    *p = e;
    return s;
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

/* Decimal text to float with one multiplication or division (SoftFloat). */
static float number(const char *s) {
    int negative = *s == '-', exponent = 0, digits = 0;
    uint32_t mantissa = 0;
    if (*s == '-' || *s == '+') ++s;
    for (int fraction = 0;; ++s) {
        if (*s >= '0' && *s <= '9') {
            if (digits < 9) {
                mantissa = mantissa * 10u + (uint32_t)(*s - '0');
                if (mantissa) ++digits;
                exponent -= fraction;
            } else {
                exponent += !fraction;
            }
        } else if (*s == '.' && !fraction) {
            fraction = 1;
        } else {
            break;
        }
    }
    if (*s == 'e' || *s == 'E') {
        int sign = 1, e = 0;
        ++s;
        if (*s == '-' || *s == '+') sign = *s++ == '-' ? -1 : 1;
        while (*s >= '0' && *s <= '9' && e < 100) e = e * 10 + (*s++ - '0');
        exponent += sign * e;
    }
    float value = (float)mantissa, scale = 1.0f;
    for (int i = exponent < 0 ? -exponent : exponent; i > 0 && i < 64; --i) scale *= 10.0f;
    value = exponent < 0 ? value / scale : value * scale;
    return negative ? -value : value;
}

static cpt_obj_vec3 triple(char **line) {
    cpt_obj_vec3 v;
    v.x = number(word(line));
    v.y = number(word(line));
    v.z = number(word(line));
    return v;
}

/* An OBJ index: 1-based, negative counts from the end. -1: absent or invalid. */
static int32_t index_of(const char **p, uint32_t count) {
    const char *s = *p;
    int negative = *s == '-';
    uint32_t value = 0;
    if (negative) ++s;
    while (*s >= '0' && *s <= '9') {
        if (value < 100000000u) value = value * 10u + (uint32_t)(*s - '0');
        ++s;
    }
    *p = s;
    if (!value || value > count) return -1;
    return (int32_t)(negative ? count - value : value - 1u);
}

/* Cuts text into lines: returns the next one without CR and comments. */
static char *next_line(char **cursor) {
    char *line = *cursor, *p = line;
    if (!*line) return 0;
    while (*p && *p != '\n') ++p;
    *cursor = *p ? p + 1 : p;
    *p = 0;
    for (char *c = line; c < p; ++c)
        if (*c == '\r' || *c == '#') {
            *c = 0;
            break;
        }
    return line;
}

/* ---- files -------------------------------------------------------------- */

/* The whole file with a NUL after it. */
static fnd_status read_file(const char *path, char **data) {
    fnd_stat_t st;
    fnd_status status = fnd_path_stat(path, &st);
    if (status != FND_OK) return status;
    if (st.type == FND_TYPE_DIR) return FND_E_IS_DIR;
    if (st.size_hi || st.size_lo > CPT_OBJ_FILE_LIMIT) return FND_E_LIMIT;
    char *buf = fnd_mem_alloc(st.size_lo + 1u);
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
    buf[at] = 0;
    *data = buf;
    return FND_OK;
}

/* name beside the file base, unless name is absolute. */
static int resolve(char *out, const char *base, const char *name) {
    uint32_t n = 0;
    if (name[0] != '/') {
        for (uint32_t i = 0; base[i]; ++i)
            if (base[i] == '/') n = i + 1u;
        if (n >= CPT_OBJ_PATH_CAP) return 0;
        copy(out, base, n);
    }
    uint32_t size = length(name);
    if (n + size >= CPT_OBJ_PATH_CAP) return 0;
    for (uint32_t i = 0; i <= size; ++i) out[n + i] = name[i] == '\\' ? '/' : name[i];
    return 1;
}

static fnd_status fail(struct loader *l, const char *path, uint32_t line, fnd_status status) {
    set_text(l->error.path, path, sizeof l->error.path);
    l->error.line = line;
    return status;
}

/* ---- MTL ---------------------------------------------------------------- */

/* The file of a map statement. Options such as -s come before the file name:
 * take the last word. */
static void map_path(char *out, const char *library, char **line) {
    char *name = word(line);
    for (char *w = word(line); *w; w = word(line)) name = w;
    if (!*name || !resolve(out, library, name)) out[0] = 0;
}

static fnd_status load_library(struct loader *l, const char *path) {
    char *file;
    fnd_status status = read_file(path, &file);
    if (status != FND_OK) return fail(l, path, 0, status);
    char *cursor = file, *line;
    cpt_obj_material *m = 0;
    cpt_obj_pbr *p = 0;
    int has_pr = 0;
    uint32_t number_of_line = 0;
    while ((line = next_line(&cursor)) != 0) {
        ++number_of_line;
        char *key = word(&line);
        if (equal(key, "newmtl")) {
            m = push(&l->materials);
            p = m ? push(&l->pbr) : 0;
            if (!p) {
                status = fail(l, path, number_of_line, FND_E_NO_MEMORY);
                break;
            }
            set_text(m->name, word(&line), sizeof m->name);
            m->diffuse = (cpt_obj_vec3){1.0f, 1.0f, 1.0f};
            m->diffuse_map[0] = 0;
            p->roughness = 0.5f;
            p->metallic = 0.0f;
            p->normal_map[0] = p->roughness_map[0] = p->metallic_map[0] = 0;
            has_pr = 0;
        } else if (m && equal(key, "Kd")) {
            m->diffuse = triple(&line);
        } else if (m && equal(key, "map_Kd")) {
            map_path(m->diffuse_map, path, &line);
        } else if (m && equal(key, "Pr")) {
            p->roughness = number(word(&line));
            has_pr = 1;
        } else if (m && equal(key, "Pm")) {
            p->metallic = number(word(&line));
        } else if (m && equal(key, "Ns") && !has_pr) {
            /* The Blinn exponent: alpha = sqrt(2 / (Ns + 2)), roughness = sqrt(alpha). */
            float ns = number(word(&line));
            if (ns >= 0.0f) p->roughness = __builtin_sqrtf(__builtin_sqrtf(2.0f / (ns + 2.0f)));
        } else if (m && equal(key, "map_Pr")) {
            map_path(p->roughness_map, path, &line);
        } else if (m && equal(key, "map_Pm")) {
            map_path(p->metallic_map, path, &line);
        } else if (m && equal(key, "norm")) {
            map_path(p->normal_map, path, &line);
        } else if (m && !p->normal_map[0] && (equal(key, "map_Bump") || equal(key, "map_bump") || equal(key, "bump"))) {
            map_path(p->normal_map, path, &line);
        }
    }
    fnd_mem_free(file);
    return status;
}

static uint32_t find_material(const struct loader *l, const char *name) {
    const cpt_obj_material *m = l->materials.data;
    for (uint32_t i = 0; i < l->materials.count; ++i) {
        uint32_t k = 0;
        while (m[i].name[k] && m[i].name[k] == name[k]) ++k;
        /* Names are cut to CPT_OBJ_NAME_CAP - 1 bytes. */
        if (!m[i].name[k] && (!name[k] || k + 1u == CPT_OBJ_NAME_CAP)) return i;
    }
    return CPT_OBJ_NO_MATERIAL;
}

/* ---- OBJ ---------------------------------------------------------------- */

static fnd_status add_face(struct loader *l, char *line) {
    cpt_obj_corner face[CPT_OBJ_FACE_CORNERS];
    uint32_t n = 0;
    for (char *w = word(&line); *w; w = word(&line)) {
        const char *p = w;
        if (n == CPT_OBJ_FACE_CORNERS) return FND_E_LIMIT;
        cpt_obj_corner c = {index_of(&p, l->positions.count), -1, -1};
        if (*p == '/') {
            ++p;
            c.t = index_of(&p, l->texcoords.count);
            if (*p == '/') {
                ++p;
                c.n = index_of(&p, l->normals.count);
            }
        }
        if (c.v < 0) return FND_E_FORMAT;
        face[n++] = c;
    }
    for (uint32_t i = 2; i < n; ++i) { /* fan: faces are assumed convex */
        if (l->max_triangles && l->materials_of.count == l->max_triangles) return FND_E_LIMIT;
        cpt_obj_corner pick[3] = {face[0], face[i - 1u], face[i]};
        for (uint32_t k = 0; k < 3u; ++k) {
            cpt_obj_corner *slot = push(&l->corners);
            if (!slot) return FND_E_NO_MEMORY;
            *slot = pick[k];
        }
        uint32_t *material = push(&l->materials_of);
        if (!material) return FND_E_NO_MEMORY;
        *material = l->current;
    }
    return FND_OK;
}

static fnd_status parse_line(struct loader *l, const char *path, char *line) {
    char *key = word(&line);
    if (equal(key, "v") || equal(key, "vn")) {
        cpt_obj_vec3 *v = push(key[1] ? &l->normals : &l->positions);
        if (!v) return FND_E_NO_MEMORY;
        *v = triple(&line);
    } else if (equal(key, "vt")) {
        cpt_obj_vec2 *t = push(&l->texcoords);
        if (!t) return FND_E_NO_MEMORY;
        t->u = number(word(&line));
        t->v = number(word(&line));
    } else if (equal(key, "f")) {
        return add_face(l, line);
    } else if (equal(key, "usemtl")) {
        l->current = find_material(l, word(&line));
    } else if (equal(key, "mtllib")) {
        char *name = word(&line), beside[CPT_OBJ_PATH_CAP];
        if (!*name || !resolve(beside, path, name)) return FND_OK;
        fnd_status status = load_library(l, beside);
        if (status != FND_E_NOT_FOUND) return status;
        if (!l->missing[0]) set_text(l->missing, beside, sizeof l->missing);
    }
    return FND_OK;
}

static fnd_status parse(struct loader *l, const char *path) {
    char *file;
    fnd_status status = read_file(path, &file);
    if (status != FND_OK) return fail(l, path, 0, status);
    char *cursor = file, *line;
    uint32_t number_of_line = 0;
    while (status == FND_OK && (line = next_line(&cursor)) != 0) {
        ++number_of_line;
        l->error.path[0] = 0;
        status = parse_line(l, path, line);
        /* An error inside an MTL already names it. */
        if (status != FND_OK && !l->error.path[0]) fail(l, path, number_of_line, status);
    }
    fnd_mem_free(file);
    if (status == FND_OK && !l->materials_of.count) status = fail(l, path, 0, FND_E_FORMAT);
    return status;
}

/* ---- interface ---------------------------------------------------------- */

static void release(struct loader *l) {
    array *all[] = {&l->positions, &l->texcoords, &l->normals, &l->corners, &l->materials_of, &l->materials, &l->pbr};
    for (uint32_t i = 0; i < sizeof all / sizeof *all; ++i) fnd_mem_free(all[i]->data);
}

fnd_status cpt_obj_load(const char *path, uint32_t max_triangles, cpt_obj **out, cpt_obj_error *error) {
    struct loader *l = fnd_mem_alloc(sizeof *l);
    cpt_obj *model = fnd_mem_alloc(sizeof *model);
    fnd_status status = FND_E_NO_MEMORY;
    if (l && model) {
        l->positions = (array){0, 0, sizeof(cpt_obj_vec3), 0};
        l->texcoords = (array){0, 0, sizeof(cpt_obj_vec2), 0};
        l->normals = (array){0, 0, sizeof(cpt_obj_vec3), 0};
        l->corners = (array){0, 0, sizeof(cpt_obj_corner), 0};
        l->materials_of = (array){0, 0, sizeof(uint32_t), 0};
        l->materials = (array){0, 0, sizeof(cpt_obj_material), 0};
        l->pbr = (array){0, 0, sizeof(cpt_obj_pbr), 0};
        l->current = CPT_OBJ_NO_MATERIAL;
        l->max_triangles = max_triangles;
        l->error.path[0] = 0;
        l->error.line = 0;
        l->missing[0] = 0;
        status = parse(l, path);
        if (status == FND_OK) {
            model->position_count = l->positions.count;
            model->texcoord_count = l->texcoords.count;
            model->normal_count = l->normals.count;
            model->triangle_count = l->materials_of.count;
            model->material_count = l->materials.count;
            model->positions = l->positions.data;
            model->texcoords = l->texcoords.data;
            model->normals = l->normals.data;
            model->corners = l->corners.data;
            model->materials_of = l->materials_of.data;
            model->materials = l->materials.data;
            model->pbr = l->pbr.data;
            set_text(model->missing_library, l->missing, sizeof model->missing_library);
            *out = model;
        } else {
            if (error) copy(error, &l->error, sizeof *error);
            release(l);
        }
    } else if (error) {
        set_text(error->path, path, sizeof error->path);
        error->line = 0;
    }
    if (status != FND_OK) fnd_mem_free(model);
    fnd_mem_free(l);
    return status;
}

void cpt_obj_free(cpt_obj *model) {
    if (!model) return;
    fnd_mem_free((void *)model->positions);
    fnd_mem_free((void *)model->texcoords);
    fnd_mem_free((void *)model->normals);
    fnd_mem_free((void *)model->corners);
    fnd_mem_free((void *)model->materials_of);
    fnd_mem_free((void *)model->materials);
    fnd_mem_free((void *)model->pbr);
    fnd_mem_free(model);
}
