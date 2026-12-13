#ifndef FOUNDATION_LIBOBJ_H
#define FOUNDATION_LIBOBJ_H
#include <foundation/fnd.h>

/* libobj: the WAL "obj" 1.1 (/lib/obj.1.wal), a Wavefront OBJ/MTL loader
 * (doc/spec_Foundation_API.md "libobj"). It reads the files with fnd and
 * allocates from the fnd heap; programs import both "fnd" and "obj". It does
 * not decode images: a material only names its texture file. */

#define CPT_OBJ_PATH_CAP 512u
#define CPT_OBJ_NAME_CAP 64u
#define CPT_OBJ_FACE_CORNERS 64u /* vertices of one face */
#define CPT_OBJ_FILE_LIMIT (8u * 1024u * 1024u)
#define CPT_OBJ_NO_MATERIAL 0xFFFFFFFFu

typedef struct { float x, y, z; } cpt_obj_vec3;
typedef struct { float u, v; } cpt_obj_vec2; /* as in the file: v grows upwards */

/* Zero-based indices; t and n are -1 when absent. */
typedef struct { int32_t v, t, n; } cpt_obj_corner;

typedef struct {
    char name[CPT_OBJ_NAME_CAP];     /* newmtl, cut to fit */
    cpt_obj_vec3 diffuse;            /* Kd, (1, 1, 1) if not given */
    char diffuse_map[CPT_OBJ_PATH_CAP]; /* map_Kd resolved beside the MTL, "" if none */
} cpt_obj_material;

/* The PBR extension of an MTL material (Pr, Pm, map_Pr, map_Pm, norm). */
typedef struct {
    float roughness;                       /* Pr, else from Ns, else 0.5 */
    float metallic;                        /* Pm, else 0 */
    char normal_map[CPT_OBJ_PATH_CAP];     /* norm, else map_Bump or bump; "" if none */
    char roughness_map[CPT_OBJ_PATH_CAP];  /* map_Pr */
    char metallic_map[CPT_OBJ_PATH_CAP];   /* map_Pm */
} cpt_obj_pbr;

typedef struct {
    uint32_t position_count, texcoord_count, normal_count, triangle_count, material_count;
    const cpt_obj_vec3 *positions;
    const cpt_obj_vec2 *texcoords;
    const cpt_obj_vec3 *normals;      /* as in the file, not normalized */
    const cpt_obj_corner *corners;    /* 3 * triangle_count */
    const uint32_t *materials_of;     /* per triangle: material index or CPT_OBJ_NO_MATERIAL */
    const cpt_obj_material *materials;
    /* The first mtllib that does not exist ("" if none); loading goes on. */
    char missing_library[CPT_OBJ_PATH_CAP];
    const cpt_obj_pbr *pbr; /* one per material (WAL "obj" 1.1) */
} cpt_obj;

typedef struct {
    char path[CPT_OBJ_PATH_CAP]; /* the file the error is about */
    uint32_t line;               /* 1-based, 0 when not about one line */
} cpt_obj_error;

/* Loads path and the libraries it names. Faces become triangle fans (they are
 * assumed convex). max_triangles limits the result (0: no limit).
 * FND_E_FORMAT: a face with a bad vertex index, or no face at all.
 * FND_E_LIMIT: too many triangles or corners of a face, a file over
 * CPT_OBJ_FILE_LIMIT. error may be 0; it is only written on failure.
 * On success *out is released with cpt_obj_free. */
fnd_status cpt_obj_load(const char *path, uint32_t max_triangles, cpt_obj **out, cpt_obj_error *error);
void cpt_obj_free(cpt_obj *model); /* 0 is allowed */

#endif
