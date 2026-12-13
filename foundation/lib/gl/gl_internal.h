/* libgl internals (doc/spec_Foundation_gl.md). One context per process. */
#ifndef FGL_INTERNAL_H
#define FGL_INTERNAL_H
#include <GL/fndgl.h>
#include <foundation/vpu.h>
#include <stdint.h>
#include <foundation/abi.h>

/* ---- VPU layout ------------------------------------------------------------ */

/* One vertex in the heap ring: the attribute layout of every draw. For the
 * pre-transformed points and lines, pos is the clip position and nrm[0] the
 * eye distance used by fog. */
typedef struct {
    float pos[4];   /* slot 0, F32 x4 */
    float nrm[3];   /* slot 2, F32 x3 */
    uint32_t color; /* slot 1, U8N x4, R in the high byte */
    float tex[2];   /* slot 3, F32 x2 */
} fgl_vertex;
#define FGL_STRIDE 40u

/* VS constants (c index). */
#define C_MVP 0
#define C_MV 4
#define C_NRM 8
#define C_TEX 11
#define C_K 13      /* (0, 1, 0.5, -log2 e) */
#define C_BASE 14   /* emission + ambient that does not depend on the vertex colour */
#define C_AMBSUM 15 /* scene and directional ambient, times the vertex colour */
#define C_FOG 16    /* (end * scale, scale, -density * log2 e, density) */
#define C_MAT_D 17  /* material diffuse (w = alpha) */
#define C_SHIN 21   /* x = shininess */
#define C_Z 22      /* (0, 0, 1, 0) */
#define C_LIGHT 24  /* 8 per light */
#define L_POS 0     /* eye position (w 1), or the unit direction */
#define L_AMB 1
#define L_DIF 2
#define L_SPE 3
#define L_HALF 4    /* half vector of a directional light, infinite viewer */
#define L_SPOT 5    /* unit spot direction, w = cos(cutoff) */
#define L_ATT 6     /* (k0, k1, k2, spot exponent) */
#define VS_CONSTANTS (C_LIGHT + 8 * 8)

/* FS constants. */
#define F_ENV 0  /* texture environment colour */
#define F_FOG 1  /* fog colour */
#define F_K 2    /* (alpha reference, 0.5, 0, 1) */
#define FS_CONSTANTS 3

/* Shader keys. */
enum {
    VK_LIGHTING = 1 << 0,
    VK_PRE = 1 << 1,          /* pre-transformed: points and lines */
    VK_TEX = 1 << 2,
    VK_TEX_IDENTITY = 1 << 3,
    VK_FOG_SHIFT = 4,         /* 2 bits: 0 none, 1 linear, 2 exp, 3 exp2 */
    VK_NORMALIZE = 1 << 6,
    VK_LOCAL_VIEWER = 1 << 7,
    VK_SHIN_ZERO = 1 << 8,
    VK_TRACK_AMB = 1 << 9,
    VK_TRACK_DIF = 1 << 10,
    VK_TRACK_SPE = 1 << 11,
    VK_TRACK_EMI = 1 << 12,
};
/* Per light: 0 off, 1 directional, 2 positional; flags above. */
enum { LK_TYPE = 3, LK_ATT = 4, LK_SPOT = 8, LK_SPOT_EXP = 16 };

typedef struct {
    uint32_t flags;
    uint8_t light[8];
} fgl_vs_key;

enum {
    FK_TEX = 1 << 0,
    FK_ENV_SHIFT = 1,         /* 3 bits: 0 modulate, 1 replace, 2 decal, 3 blend, 4 add */
    FK_TEX_RGB = 1 << 4,      /* the texture has colour */
    FK_TEX_ALPHA = 1 << 5,    /* the texture has alpha */
    FK_ALPHA_SHIFT = 6,       /* 3 bits: GL func - GL_NEVER, 7 = off */
    FK_FOG = 1 << 9,
};

typedef struct {
    uint32_t words[256 * 4];
    uint32_t count; /* instructions */
    uint32_t textures;
} fgl_program;

int fgl_build_vs(const fgl_vs_key *key, fgl_program *p);
int fgl_build_fs(uint32_t key, fgl_program *p);

/* ---- GL state ---------------------------------------------------------------- */

typedef struct {
    float m[16]; /* column major, as GL */
} fgl_mat;

typedef struct {
    float ambient[4], diffuse[4], specular[4];
    float position[4];  /* eye space */
    float spot_dir[3];  /* eye space */
    float spot_exponent, spot_cutoff;
    float att[3];
} fgl_light;

typedef struct {
    float ambient[4], diffuse[4], specular[4], emission[4];
    float shininess;
} fgl_material;

typedef struct {
    GLint size;
    GLenum type;
    GLsizei stride;
    const uint8_t *pointer;
} fgl_array;

typedef struct {
    uint32_t used;
    uint32_t base, bytes;    /* heap block, bytes 0 = no storage */
    uint32_t width, height;  /* level 0 */
    uint32_t levels;         /* levels the block holds */
    uint32_t defined;        /* bit l: level l was specified */
    uint32_t base_format;    /* FK_TEX_RGB | FK_TEX_ALPHA */
    GLint internal_format;
    GLenum min_filter, mag_filter, wrap_s, wrap_t;
    uint32_t generate_mipmap;
    uint32_t registered;     /* levels of the last SET_TEXTURE for this storage, 0 = none */
} fgl_texture;

typedef struct {
    GLint size;
    GLenum type;
    uint32_t normalized, enabled;
    GLsizei stride; /* in bytes, never 0 */
    const uint8_t *pointer;
} fgl_attrib;

typedef struct fgl_object fgl_object; /* a shader or a program (shader.c) */

typedef struct {
    uint32_t *ops;
    uint32_t count, capacity;
    uint32_t defined;
} fgl_list;

#define MAX_MODELVIEW 32
#define MAX_PROJECTION 4
#define MAX_TEXTURE_STACK 4
#define MAX_TEXTURES 512
#define MAX_LISTS 4096
#define MAX_PROGRAMS 16
#define BATCH_VERTICES 1536
#define TEXTURE_UNITS 4
#define VERTEX_ATTRIBS 16

enum { BATCH_NONE, BATCH_TRIANGLES, BATCH_PRE };

/* Dirty bits. */
enum {
    D_MATRIX = 1 << 0,
    D_LIGHT = 1 << 1,
    D_FOG = 1 << 2,
    D_FS = 1 << 3,
    D_FIXED = 1 << 4,
};

/* Enable bits. */
enum {
    E_DEPTH_TEST = 1 << 0,
    E_CULL_FACE = 1 << 1,
    E_BLEND = 1 << 2,
    E_TEXTURE_2D = 1 << 3,
    E_LIGHTING = 1 << 4,
    E_FOG = 1 << 5,
    E_ALPHA_TEST = 1 << 6,
    E_COLOR_MATERIAL = 1 << 7,
    E_NORMALIZE = 1 << 8,
    E_RESCALE_NORMAL = 1 << 9,
    E_DITHER = 1 << 10,
    E_SCISSOR_TEST = 1 << 11,
    E_POLYGON_OFFSET_FILL = 1 << 12,
    E_LINE_SMOOTH = 1 << 13,
    E_POINT_SMOOTH = 1 << 14,
    E_POLYGON_SMOOTH = 1 << 15,
    E_LIGHT0 = 1 << 16, /* 8 bits */
};

typedef struct {
    fnd_handle vpu, fb;
    uint32_t has_fb, open, flags, vsync_last;
    uint32_t width, height;
    uint32_t restore_console, old_display;
    fnd_vpu_info info;
    GLenum error;

    /* Matrices */
    fgl_mat modelview[MAX_MODELVIEW], projection[MAX_PROJECTION], texture[MAX_TEXTURE_STACK];
    uint32_t mv_depth, proj_depth, tex_depth;
    GLenum matrix_mode;
    GLint viewport[4];
    float depth_range[2];
    fgl_mat mvp;        /* viewport adjust x projection x modelview */
    uint32_t mvp_valid;
    /* The VPU target rectangle (GL window coordinates, y up): the viewport,
     * cut by the screen and the scissor box. mvp maps the view volume into it. */
    GLint rect[4];
    uint32_t rect_empty;
    GLint sent_rect[4];  /* the last VPU_SET_RECT, [2] = -1 unknown */

    /* Current vertex attributes */
    float color[4], normal[3], texcoord[4];

    /* Server state */
    uint32_t enables;
    GLenum depth_func, cull_face, front_face, shade_model, polygon_mode[2];
    GLuint depth_mask, color_mask;
    GLenum blend_src, blend_dst, alpha_func;
    float alpha_ref;
    float clear_color[4], clear_depth;
    float line_width, point_size;
    GLint scissor[4];

    fgl_light lights[8];
    fgl_material material;
    float light_model_ambient[4];
    GLuint local_viewer, two_side;
    GLenum color_material_face, color_material_mode;

    GLenum fog_mode;
    float fog_density, fog_start, fog_end, fog_color[4];

    fgl_texture *textures; /* MAX_TEXTURES; index = name */
    GLuint bound[TEXTURE_UNITS];
    uint32_t active_unit;
    GLenum env_mode;
    float env_color[4];
    GLint unpack_alignment, unpack_row_length, unpack_skip_rows, unpack_skip_pixels, pack_alignment;

    fgl_array vertex_array, normal_array, color_array, texcoord_array;
    uint32_t client_state; /* bit 0 vertex, 1 normal, 2 color, 3 texcoord */

    /* Shaders and programs */
    fgl_object *objects;
    GLuint program;           /* in use, 0 = fixed function */
    GLuint constants_owner;   /* the program whose constants the VPU holds, 0 none */
    fgl_attrib attrib[VERTEX_ATTRIBS];
    float generic[VERTEX_ATTRIBS][4];
    uint32_t dummy_texture;   /* heap offset of the 1x1 black texel */
    uint32_t dummy_registered;

    /* Display lists */
    fgl_list *lists; /* MAX_LISTS; index = name */
    GLuint compiling;  /* list being compiled, 0 none */
    GLenum list_mode;
    GLuint list_base;
    uint32_t call_depth;

    /* Primitive assembly */
    uint32_t in_begin;
    GLenum prim;
    uint32_t prim_count;
    fgl_vertex prim_v[4];
    fgl_vertex prim_first;

    /* Batch */
    fgl_vertex *batch;
    uint32_t batch_count, batch_kind, batch_swap;

    /* VPU state */
    uint32_t dirty;
    uint8_t light_key[8]; /* from the last lighting update */
    uint32_t light_flags; /* VK_TRACK_*, VK_SHIN_ZERO */
    uint32_t heap_ring, ring_pos; /* ring: heap offsets [0, heap_ring) */
    float vsc[VS_CONSTANTS][4];
    float fsc[FS_CONSTANTS][4];
    fgl_vs_key vs_keys[MAX_PROGRAMS];
    uint32_t fs_keys[MAX_PROGRAMS];
    uint32_t vs_valid, fs_valid, vs_next, fs_next;
    uint32_t vs_current, fs_current; /* slot, or ~0 */
    uint32_t sent_state[8];  /* SET_STATE 0..7, ~0 unknown */
    uint32_t sent_blend[2];  /* enable | equation, ~0 unknown */
    uint32_t sent_sampler[2];
    uint32_t sent_layout;
    fgl_program scratch;

    /* Command buffer */
    uint32_t cmd[1100];
    uint32_t cmd_count;
} fgl_context;

extern fgl_context fgl_ctx;
#define CTX (&fgl_ctx)

void fgl_error(GLenum error);
void fgl_flush_batch(void);       /* draws the queued vertices */
void fgl_change(void);            /* call before changing state that affects drawing */
void fgl_wait_idle(void);
void fgl_submit(void);             /* sends cmd[] */
void fgl_cmd(const uint32_t *words, uint32_t count);
void fgl_emit_vertex(const fgl_vertex *v); /* primitive assembly */
void fgl_end_primitive(void);
void fgl_update_matrices(void);
float fgl_sin(float a);
float fgl_cos(float a);
float fgl_sqrt(float a);

/* Recordable operations: arguments are u32 words (floats as bits). */
enum {
    OP_BEGIN = 1, OP_END, OP_VERTEX, OP_COLOR, OP_NORMAL, OP_TEXCOORD,
    OP_ENABLE, OP_DISABLE, OP_MATRIX_MODE, OP_LOAD_IDENTITY, OP_LOAD, OP_MULT, OP_PUSH, OP_POP,
    OP_LIGHT, OP_LIGHT_MODEL, OP_MATERIAL, OP_COLOR_MATERIAL, OP_FOG,
    OP_SHADE_MODEL, OP_CULL_FACE, OP_FRONT_FACE, OP_DEPTH_FUNC, OP_DEPTH_MASK, OP_COLOR_MASK,
    OP_BLEND_FUNC, OP_ALPHA_FUNC, OP_POLYGON_MODE, OP_LINE_WIDTH, OP_POINT_SIZE,
    OP_BIND_TEXTURE, OP_TEX_PARAMETER, OP_TEX_ENV, OP_CLEAR, OP_CLEAR_COLOR, OP_CLEAR_DEPTH,
    OP_VIEWPORT, OP_DEPTH_RANGE, OP_CALL_LIST, OP_LIST_BASE, OP_SCISSOR, OP_HINT,
};

/* Records (when compiling a list) and executes (unless GL_COMPILE) one operation. */
void fgl_api(uint32_t op, uint32_t count, const uint32_t *args);
void fgl_dispatch(uint32_t op, const uint32_t *args);

/* Display-list recording. Returns 1 when the call is only compiled. */
int fgl_record(uint32_t op, uint32_t count, const uint32_t *args);
void fgl_execute_list(GLuint name);

uint32_t fgl_float_bits(float f);
float fgl_bits_float(uint32_t u);

/* Exec functions shared by the API and list replay. */
void fgl_exec_begin(GLenum mode);
void fgl_exec_end(void);
void fgl_exec_vertex(const float *v);
void fgl_exec_tex_parameter(GLenum target, GLenum pname, const float *v);
void fgl_exec_tex_env(GLenum target, GLenum pname, const float *v);
void fgl_exec_bind_texture(GLenum target, GLuint name);
void fgl_exec_clear(GLbitfield mask);
void fgl_lighting_constants(void);
void fgl_matrix_constants(void);
void fgl_free_textures(void);
fgl_texture *fgl_bound_texture(void); /* complete 2D texture to sample, or 0 */
uint32_t fgl_texture_levels(const fgl_texture *t);
void fgl_vertex_api(float x, float y, float z, float w);
int fgl_texture_matrix_identity(void);
void fgl_free_lists(void);
uint32_t fgl_texture_id(GLuint name);
int fgl_send_rect(const GLint *rect); /* VPU_SET_RECT in GL window coordinates; 0 on failure */
uint32_t fgl_sampler_mode(const fgl_texture *t);
int fgl_clear_rect(GLint *r);
void fgl_reset_vpu_state(void); /* forget what was sent: the next draw resends everything */

/* draw.c helpers shared with shader.c */
void fgl_fragment_state(int cull);                  /* SET_STATE and SET_BLEND */
void fgl_bind_unit(uint32_t unit, fgl_texture *t);  /* SET_TEXTURE and SET_SAMPLER; t = 0: black */
int fgl_ring_draw(const void *vertices, uint32_t count, uint32_t stride);
void fgl_clip_adjust(float *scale, float *offset);
fgl_texture *fgl_unit_texture(uint32_t unit);       /* complete texture of a unit, or 0 */
void fgl_program_draw(GLenum mode, GLint first, GLsizei count, GLenum index_type, const GLvoid *indices);
void fgl_free_objects(void);
#endif
