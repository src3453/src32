/* OpenGL 1.1 on the CPT32 VPU: the Foundation WAL "gl" 1.0 (/lib/gl.1.wal).
 * doc/spec_Foundation_gl.md lists what is implemented and how it differs.
 *
 * A WAL call cannot carry float, double, char or short arguments, so the
 * functions that take them are static inline wrappers here: they pass the
 * binary32 bits of each value to an fgl_* export. The functions whose
 * arguments are all ints and pointers are exported under their GL names.
 * Create the context with fndglInit (<GL/fndgl.h>) before any GL call. */
#ifndef FOUNDATION_GL_GL_H
#define FOUNDATION_GL_GL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;

#define GL_VERSION_1_1 1

#define GL_FALSE 0
#define GL_TRUE 1

/* Primitives */
#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_LOOP 0x0002
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_TRIANGLE_FAN 0x0006
#define GL_QUADS 0x0007
#define GL_QUAD_STRIP 0x0008
#define GL_POLYGON 0x0009

/* Data types */
#define GL_BYTE 0x1400
#define GL_UNSIGNED_BYTE 0x1401
#define GL_SHORT 0x1402
#define GL_UNSIGNED_SHORT 0x1403
#define GL_INT 0x1404
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_DOUBLE 0x140A

/* Errors */
#define GL_NO_ERROR 0
#define GL_INVALID_ENUM 0x0500
#define GL_INVALID_VALUE 0x0501
#define GL_INVALID_OPERATION 0x0502
#define GL_STACK_OVERFLOW 0x0503
#define GL_STACK_UNDERFLOW 0x0504
#define GL_OUT_OF_MEMORY 0x0505

/* Buffers */
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_ACCUM_BUFFER_BIT 0x00000200
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_COLOR_BUFFER_BIT 0x00004000

/* Comparison */
#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207

/* Blending */
#define GL_ZERO 0
#define GL_ONE 1
#define GL_SRC_COLOR 0x0300
#define GL_ONE_MINUS_SRC_COLOR 0x0301
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_DST_ALPHA 0x0304
#define GL_ONE_MINUS_DST_ALPHA 0x0305
#define GL_DST_COLOR 0x0306
#define GL_ONE_MINUS_DST_COLOR 0x0307
#define GL_SRC_ALPHA_SATURATE 0x0308

/* Faces and winding */
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_CW 0x0900
#define GL_CCW 0x0901

/* Capabilities */
#define GL_POINT_SMOOTH 0x0B10
#define GL_LINE_SMOOTH 0x0B20
#define GL_LINE_STIPPLE 0x0B24
#define GL_POLYGON_SMOOTH 0x0B41
#define GL_POLYGON_STIPPLE 0x0B42
#define GL_CULL_FACE 0x0B44
#define GL_LIGHTING 0x0B50
#define GL_COLOR_MATERIAL 0x0B57
#define GL_FOG 0x0B60
#define GL_DEPTH_TEST 0x0B71
#define GL_STENCIL_TEST 0x0B90
#define GL_NORMALIZE 0x0BA1
#define GL_ALPHA_TEST 0x0BC0
#define GL_DITHER 0x0BD0
#define GL_BLEND 0x0BE2
#define GL_INDEX_LOGIC_OP 0x0BF1
#define GL_COLOR_LOGIC_OP 0x0BF2
#define GL_SCISSOR_TEST 0x0C11
#define GL_TEXTURE_GEN_S 0x0C60
#define GL_TEXTURE_GEN_T 0x0C61
#define GL_TEXTURE_GEN_R 0x0C62
#define GL_TEXTURE_GEN_Q 0x0C63
#define GL_AUTO_NORMAL 0x0D80
#define GL_TEXTURE_1D 0x0DE0
#define GL_TEXTURE_2D 0x0DE1
#define GL_CLIP_PLANE0 0x3000
#define GL_LIGHT0 0x4000
#define GL_LIGHT1 0x4001
#define GL_LIGHT2 0x4002
#define GL_LIGHT3 0x4003
#define GL_LIGHT4 0x4004
#define GL_LIGHT5 0x4005
#define GL_LIGHT6 0x4006
#define GL_LIGHT7 0x4007
#define GL_POLYGON_OFFSET_FILL 0x8037
#define GL_RESCALE_NORMAL 0x803A

/* Client arrays */
#define GL_VERTEX_ARRAY 0x8074
#define GL_NORMAL_ARRAY 0x8075
#define GL_COLOR_ARRAY 0x8076
#define GL_INDEX_ARRAY 0x8077
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_EDGE_FLAG_ARRAY 0x8079

/* Matrices */
#define GL_MATRIX_MODE 0x0BA0
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_TEXTURE 0x1702

/* Queries */
#define GL_CURRENT_COLOR 0x0B00
#define GL_CURRENT_NORMAL 0x0B02
#define GL_CURRENT_TEXTURE_COORDS 0x0B03
#define GL_POINT_SIZE 0x0B11
#define GL_LINE_WIDTH 0x0B21
#define GL_LIST_MODE 0x0B30
#define GL_MAX_LIST_NESTING 0x0B31
#define GL_LIST_BASE 0x0B32
#define GL_LIST_INDEX 0x0B33
#define GL_POLYGON_MODE 0x0B40
#define GL_CULL_FACE_MODE 0x0B45
#define GL_FRONT_FACE 0x0B46
#define GL_LIGHT_MODEL_LOCAL_VIEWER 0x0B51
#define GL_LIGHT_MODEL_TWO_SIDE 0x0B52
#define GL_LIGHT_MODEL_AMBIENT 0x0B53
#define GL_SHADE_MODEL 0x0B54
#define GL_COLOR_MATERIAL_FACE 0x0B55
#define GL_COLOR_MATERIAL_PARAMETER 0x0B56
#define GL_FOG_INDEX 0x0B61
#define GL_FOG_DENSITY 0x0B62
#define GL_FOG_START 0x0B63
#define GL_FOG_END 0x0B64
#define GL_FOG_MODE 0x0B65
#define GL_FOG_COLOR 0x0B66
#define GL_DEPTH_RANGE 0x0B70
#define GL_DEPTH_WRITEMASK 0x0B72
#define GL_DEPTH_CLEAR_VALUE 0x0B73
#define GL_DEPTH_FUNC 0x0B74
#define GL_ALPHA_TEST_FUNC 0x0BC1
#define GL_ALPHA_TEST_REF 0x0BC2
#define GL_VIEWPORT 0x0BA2
#define GL_MODELVIEW_STACK_DEPTH 0x0BA3
#define GL_PROJECTION_STACK_DEPTH 0x0BA4
#define GL_TEXTURE_STACK_DEPTH 0x0BA5
#define GL_MODELVIEW_MATRIX 0x0BA6
#define GL_PROJECTION_MATRIX 0x0BA7
#define GL_TEXTURE_MATRIX 0x0BA8
#define GL_BLEND_DST 0x0BE0
#define GL_BLEND_SRC 0x0BE1
#define GL_SCISSOR_BOX 0x0C10
#define GL_COLOR_CLEAR_VALUE 0x0C22
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_DOUBLEBUFFER 0x0C32
#define GL_UNPACK_SWAP_BYTES 0x0CF0
#define GL_UNPACK_LSB_FIRST 0x0CF1
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_SKIP_ROWS 0x0CF3
#define GL_UNPACK_SKIP_PIXELS 0x0CF4
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_PACK_SWAP_BYTES 0x0D00
#define GL_PACK_LSB_FIRST 0x0D01
#define GL_PACK_ROW_LENGTH 0x0D02
#define GL_PACK_SKIP_ROWS 0x0D03
#define GL_PACK_SKIP_PIXELS 0x0D04
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_MAX_LIGHTS 0x0D31
#define GL_MAX_CLIP_PLANES 0x0D32
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_MAX_MODELVIEW_STACK_DEPTH 0x0D36
#define GL_MAX_PROJECTION_STACK_DEPTH 0x0D38
#define GL_MAX_TEXTURE_STACK_DEPTH 0x0D39
#define GL_MAX_VIEWPORT_DIMS 0x0D3A
#define GL_SUBPIXEL_BITS 0x0D50
#define GL_RED_BITS 0x0D52
#define GL_GREEN_BITS 0x0D53
#define GL_BLUE_BITS 0x0D54
#define GL_ALPHA_BITS 0x0D55
#define GL_DEPTH_BITS 0x0D56
#define GL_STENCIL_BITS 0x0D57
#define GL_TEXTURE_BINDING_2D 0x8069

/* Display lists */
#define GL_COMPILE 0x1300
#define GL_COMPILE_AND_EXECUTE 0x1301

/* Shading and polygons */
#define GL_FLAT 0x1D00
#define GL_SMOOTH 0x1D01
#define GL_POINT 0x1B00
#define GL_LINE 0x1B01
#define GL_FILL 0x1B02

/* Lights and materials */
#define GL_AMBIENT 0x1200
#define GL_DIFFUSE 0x1201
#define GL_SPECULAR 0x1202
#define GL_POSITION 0x1203
#define GL_SPOT_DIRECTION 0x1204
#define GL_SPOT_EXPONENT 0x1205
#define GL_SPOT_CUTOFF 0x1206
#define GL_CONSTANT_ATTENUATION 0x1207
#define GL_LINEAR_ATTENUATION 0x1208
#define GL_QUADRATIC_ATTENUATION 0x1209
#define GL_EMISSION 0x1600
#define GL_SHININESS 0x1601
#define GL_AMBIENT_AND_DIFFUSE 0x1602
#define GL_COLOR_INDEXES 0x1603

/* Fog */
#define GL_EXP 0x0800
#define GL_EXP2 0x0801

/* Hints */
#define GL_PERSPECTIVE_CORRECTION_HINT 0x0C50
#define GL_POINT_SMOOTH_HINT 0x0C51
#define GL_LINE_SMOOTH_HINT 0x0C52
#define GL_POLYGON_SMOOTH_HINT 0x0C53
#define GL_FOG_HINT 0x0C54
#define GL_DONT_CARE 0x1100
#define GL_FASTEST 0x1101
#define GL_NICEST 0x1102

/* Pixel formats */
#define GL_COLOR_INDEX 0x1900
#define GL_STENCIL_INDEX 0x1901
#define GL_DEPTH_COMPONENT 0x1902
#define GL_RED 0x1903
#define GL_GREEN 0x1904
#define GL_BLUE 0x1905
#define GL_ALPHA 0x1906
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_LUMINANCE 0x1909
#define GL_LUMINANCE_ALPHA 0x190A
#define GL_BGR 0x80E0
#define GL_BGRA 0x80E1
#define GL_R3_G3_B2 0x2A10
#define GL_ALPHA8 0x803C
#define GL_LUMINANCE8 0x8040
#define GL_LUMINANCE8_ALPHA8 0x8045
#define GL_INTENSITY 0x8049
#define GL_INTENSITY8 0x804B
#define GL_RGB4 0x804F
#define GL_RGB5 0x8050
#define GL_RGB8 0x8051
#define GL_RGBA4 0x8056
#define GL_RGB5_A1 0x8057
#define GL_RGBA8 0x8058

/* Textures */
#define GL_TEXTURE_WIDTH 0x1000
#define GL_TEXTURE_HEIGHT 0x1001
#define GL_TEXTURE_INTERNAL_FORMAT 0x1003
#define GL_TEXTURE_COMPONENTS 0x1003
#define GL_TEXTURE_BORDER_COLOR 0x1004
#define GL_TEXTURE_BORDER 0x1005
#define GL_TEXTURE_PRIORITY 0x8066
#define GL_TEXTURE_RESIDENT 0x8067
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_NEAREST_MIPMAP_LINEAR 0x2702
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_CLAMP 0x2900
#define GL_REPEAT 0x2901
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_MIRRORED_REPEAT 0x8370
#define GL_GENERATE_MIPMAP 0x8191
#define GL_TEXTURE_ENV 0x2300
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_TEXTURE_ENV_COLOR 0x2201
#define GL_MODULATE 0x2100
#define GL_DECAL 0x2101
#define GL_REPLACE 0x1E01
#define GL_ADD 0x0104

/* Strings */
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03

/* ---- WAL exports (foundation/lib/gl/gl.exports) -------------------------- */

/* Exported under their GL names: int and pointer arguments only. */
void glBegin(GLenum mode);
void glEnd(void);
void glEnable(GLenum cap);
void glDisable(GLenum cap);
GLenum glGetError(void);
const GLubyte *glGetString(GLenum name);
void glGetIntegerv(GLenum pname, GLint *params);
void glGetFloatv(GLenum pname, GLfloat *params);
void glHint(GLenum target, GLenum mode);
void glFlush(void);
void glFinish(void);
void glClear(GLbitfield mask);
void glMatrixMode(GLenum mode);
void glLoadIdentity(void);
void glLoadMatrixf(const GLfloat *m);
void glMultMatrixf(const GLfloat *m);
void glPushMatrix(void);
void glPopMatrix(void);
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void glShadeModel(GLenum mode);
void glCullFace(GLenum mode);
void glFrontFace(GLenum mode);
void glDepthFunc(GLenum func);
void glBlendFunc(GLenum sfactor, GLenum dfactor);
void glPolygonMode(GLenum face, GLenum mode);
void glColorMaterial(GLenum face, GLenum mode);
void glLightfv(GLenum light, GLenum pname, const GLfloat *params);
void glLightiv(GLenum light, GLenum pname, const GLint *params);
void glLightModelfv(GLenum pname, const GLfloat *params);
void glLightModeliv(GLenum pname, const GLint *params);
void glMaterialfv(GLenum face, GLenum pname, const GLfloat *params);
void glMaterialiv(GLenum face, GLenum pname, const GLint *params);
void glGetLightfv(GLenum light, GLenum pname, GLfloat *params);
void glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params);
void glFogfv(GLenum pname, const GLfloat *params);
void glFogiv(GLenum pname, const GLint *params);
void glGenTextures(GLsizei n, GLuint *textures);
void glDeleteTextures(GLsizei n, const GLuint *textures);
void glBindTexture(GLenum target, GLuint texture);
void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels);
void glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height,
                     GLenum format, GLenum type, const GLvoid *pixels);
void glTexParameteri(GLenum target, GLenum pname, GLint param);
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params);
void glTexParameteriv(GLenum target, GLenum pname, const GLint *params);
void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params);
void glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params);
void glTexEnvi(GLenum target, GLenum pname, GLint param);
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params);
void glTexEnviv(GLenum target, GLenum pname, const GLint *params);
void glGetTexEnviv(GLenum target, GLenum pname, GLint *params);
void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params);
void glPixelStorei(GLenum pname, GLint param);
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *pointer);
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
void glEnableClientState(GLenum array);
void glDisableClientState(GLenum array);
void glArrayElement(GLint i);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
GLuint glGenLists(GLsizei range);
void glNewList(GLuint list, GLenum mode);
void glEndList(void);
void glCallList(GLuint list);
void glCallLists(GLsizei n, GLenum type, const GLvoid *lists);
void glDeleteLists(GLuint list, GLsizei range);
void glListBase(GLuint base);
void glVertex2iv(const GLint *v);
void glVertex3iv(const GLint *v);
void glVertex2fv(const GLfloat *v);
void glVertex3fv(const GLfloat *v);
void glVertex4fv(const GLfloat *v);
void glColor3fv(const GLfloat *v);
void glColor4fv(const GLfloat *v);
void glColor3ubv(const GLubyte *v);
void glColor4ubv(const GLubyte *v);
void glNormal3fv(const GLfloat *v);
void glTexCoord2fv(const GLfloat *v);
void glVertex2i(GLint x, GLint y);
void glVertex3i(GLint x, GLint y, GLint z);
void glTexCoord2i(GLint s, GLint t);
void glRecti(GLint x1, GLint y1, GLint x2, GLint y2);
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height);

/* Bit-pattern exports behind the inline wrappers below. */
void fgl_Vertex4(GLuint x, GLuint y, GLuint z, GLuint w);
void fgl_Color4(GLuint r, GLuint g, GLuint b, GLuint a);
void fgl_Color4ub(GLuint r, GLuint g, GLuint b, GLuint a);
void fgl_Normal3(GLuint x, GLuint y, GLuint z);
void fgl_TexCoord4(GLuint s, GLuint t, GLuint r, GLuint q);
void fgl_Rect(GLuint x1, GLuint y1, GLuint x2, GLuint y2);
void fgl_ClearColor(GLuint r, GLuint g, GLuint b, GLuint a);
void fgl_ClearDepth(GLuint depth);
void fgl_DepthRange(GLuint n, GLuint f);
void fgl_Rotate(GLuint angle, GLuint x, GLuint y, GLuint z);
void fgl_Translate(GLuint x, GLuint y, GLuint z);
void fgl_Scale(GLuint x, GLuint y, GLuint z);
void fgl_Frustum(const GLfloat *planes);
void fgl_Ortho(const GLfloat *planes);
void fgl_DepthMask(GLuint flag);
void fgl_ColorMask(GLuint r, GLuint g, GLuint b, GLuint a);
void fgl_AlphaFunc(GLenum func, GLuint ref);
void fgl_LineWidth(GLuint width);
void fgl_PointSize(GLuint size);
void fgl_Lightf(GLenum light, GLenum pname, GLuint param);
void fgl_LightModelf(GLenum pname, GLuint param);
void fgl_Materialf(GLenum face, GLenum pname, GLuint param);
void fgl_Fogf(GLenum pname, GLuint param);
void fgl_TexParameterf(GLenum target, GLenum pname, GLuint param);
void fgl_TexEnvf(GLenum target, GLenum pname, GLuint param);
GLuint fgl_IsEnabled(GLenum cap);
GLuint fgl_IsTexture(GLuint texture);
GLuint fgl_IsList(GLuint list);
void fgl_GetBooleanv(GLenum pname, GLubyte *params);
GLuint fgl_GetFloatn(GLenum pname, GLfloat *params); /* glGetFloatv that returns the value count */

/* ---- Inline wrappers ------------------------------------------------------ */

static inline GLuint fgl__bits(GLfloat f) {
    union {
        GLfloat f;
        GLuint u;
    } v;
    v.f = f;
    return v.u;
}
#define FGL__F(x) fgl__bits((GLfloat)(x))
#define FGL__ONE 0x3F800000u
#define FGL__ZERO 0u

static inline GLboolean glIsEnabled(GLenum cap) { return (GLboolean)fgl_IsEnabled(cap); }
static inline GLboolean glIsTexture(GLuint texture) { return (GLboolean)fgl_IsTexture(texture); }
static inline GLboolean glIsList(GLuint list) { return (GLboolean)fgl_IsList(list); }
static inline void glGetBooleanv(GLenum pname, GLboolean *params) { fgl_GetBooleanv(pname, params); }
static inline void glGetDoublev(GLenum pname, GLdouble *params) {
    GLfloat v[16];
    GLuint n = fgl_GetFloatn(pname, v);
    for (GLuint i = 0; i < n; ++i) params[i] = v[i];
}

static inline void glVertex2f(GLfloat x, GLfloat y) { fgl_Vertex4(FGL__F(x), FGL__F(y), FGL__ZERO, FGL__ONE); }
static inline void glVertex3f(GLfloat x, GLfloat y, GLfloat z) { fgl_Vertex4(FGL__F(x), FGL__F(y), FGL__F(z), FGL__ONE); }
static inline void glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    fgl_Vertex4(FGL__F(x), FGL__F(y), FGL__F(z), FGL__F(w));
}
static inline void glVertex2d(GLdouble x, GLdouble y) { glVertex2f((GLfloat)x, (GLfloat)y); }
static inline void glVertex3d(GLdouble x, GLdouble y, GLdouble z) { glVertex3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }
static inline void glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) {
    glVertex4f((GLfloat)x, (GLfloat)y, (GLfloat)z, (GLfloat)w);
}
static inline void glVertex2s(GLshort x, GLshort y) { glVertex2i(x, y); }
static inline void glVertex3s(GLshort x, GLshort y, GLshort z) { glVertex3i(x, y, z); }
static inline void glVertex4i(GLint x, GLint y, GLint z, GLint w) {
    glVertex4f((GLfloat)x, (GLfloat)y, (GLfloat)z, (GLfloat)w);
}
static inline void glVertex2dv(const GLdouble *v) { glVertex2d(v[0], v[1]); }
static inline void glVertex3dv(const GLdouble *v) { glVertex3d(v[0], v[1], v[2]); }
static inline void glVertex4dv(const GLdouble *v) { glVertex4d(v[0], v[1], v[2], v[3]); }
static inline void glVertex2sv(const GLshort *v) { glVertex2i(v[0], v[1]); }
static inline void glVertex3sv(const GLshort *v) { glVertex3i(v[0], v[1], v[2]); }
static inline void glVertex4iv(const GLint *v) { glVertex4i(v[0], v[1], v[2], v[3]); }

static inline void glColor3f(GLfloat r, GLfloat g, GLfloat b) { fgl_Color4(FGL__F(r), FGL__F(g), FGL__F(b), FGL__ONE); }
static inline void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    fgl_Color4(FGL__F(r), FGL__F(g), FGL__F(b), FGL__F(a));
}
static inline void glColor3d(GLdouble r, GLdouble g, GLdouble b) { glColor3f((GLfloat)r, (GLfloat)g, (GLfloat)b); }
static inline void glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) {
    glColor4f((GLfloat)r, (GLfloat)g, (GLfloat)b, (GLfloat)a);
}
static inline void glColor3ub(GLubyte r, GLubyte g, GLubyte b) { fgl_Color4ub(r, g, b, 255u); }
static inline void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { fgl_Color4ub(r, g, b, a); }
static inline void glColor3dv(const GLdouble *v) { glColor3d(v[0], v[1], v[2]); }
static inline void glColor4dv(const GLdouble *v) { glColor4d(v[0], v[1], v[2], v[3]); }

static inline void glNormal3f(GLfloat x, GLfloat y, GLfloat z) { fgl_Normal3(FGL__F(x), FGL__F(y), FGL__F(z)); }
static inline void glNormal3d(GLdouble x, GLdouble y, GLdouble z) { glNormal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }
static inline void glNormal3i(GLint x, GLint y, GLint z) { glNormal3f((GLfloat)x, (GLfloat)y, (GLfloat)z); }
static inline void glNormal3dv(const GLdouble *v) { glNormal3d(v[0], v[1], v[2]); }

static inline void glTexCoord1f(GLfloat s) { fgl_TexCoord4(FGL__F(s), FGL__ZERO, FGL__ZERO, FGL__ONE); }
static inline void glTexCoord2f(GLfloat s, GLfloat t) { fgl_TexCoord4(FGL__F(s), FGL__F(t), FGL__ZERO, FGL__ONE); }
static inline void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r) {
    fgl_TexCoord4(FGL__F(s), FGL__F(t), FGL__F(r), FGL__ONE);
}
static inline void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) {
    fgl_TexCoord4(FGL__F(s), FGL__F(t), FGL__F(r), FGL__F(q));
}
static inline void glTexCoord2d(GLdouble s, GLdouble t) { glTexCoord2f((GLfloat)s, (GLfloat)t); }
static inline void glTexCoord2dv(const GLdouble *v) { glTexCoord2d(v[0], v[1]); }
static inline void glTexCoord2iv(const GLint *v) { glTexCoord2i(v[0], v[1]); }

static inline void glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2) {
    fgl_Rect(FGL__F(x1), FGL__F(y1), FGL__F(x2), FGL__F(y2));
}
static inline void glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) {
    glRectf((GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2);
}

static inline void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    fgl_ClearColor(FGL__F(r), FGL__F(g), FGL__F(b), FGL__F(a));
}
static inline void glClearDepth(GLclampd depth) { fgl_ClearDepth(FGL__F(depth)); }
static inline void glClearDepthf(GLclampf depth) { fgl_ClearDepth(FGL__F(depth)); }
static inline void glDepthRange(GLclampd n, GLclampd f) { fgl_DepthRange(FGL__F(n), FGL__F(f)); }
static inline void glDepthRangef(GLclampf n, GLclampf f) { fgl_DepthRange(FGL__F(n), FGL__F(f)); }

static inline void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    fgl_Rotate(FGL__F(angle), FGL__F(x), FGL__F(y), FGL__F(z));
}
static inline void glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z) {
    glRotatef((GLfloat)angle, (GLfloat)x, (GLfloat)y, (GLfloat)z);
}
static inline void glTranslatef(GLfloat x, GLfloat y, GLfloat z) { fgl_Translate(FGL__F(x), FGL__F(y), FGL__F(z)); }
static inline void glTranslated(GLdouble x, GLdouble y, GLdouble z) {
    glTranslatef((GLfloat)x, (GLfloat)y, (GLfloat)z);
}
static inline void glScalef(GLfloat x, GLfloat y, GLfloat z) { fgl_Scale(FGL__F(x), FGL__F(y), FGL__F(z)); }
static inline void glScaled(GLdouble x, GLdouble y, GLdouble z) { glScalef((GLfloat)x, (GLfloat)y, (GLfloat)z); }
static inline void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    GLfloat p[6] = {(GLfloat)l, (GLfloat)r, (GLfloat)b, (GLfloat)t, (GLfloat)n, (GLfloat)f};
    fgl_Frustum(p);
}
static inline void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    GLfloat p[6] = {(GLfloat)l, (GLfloat)r, (GLfloat)b, (GLfloat)t, (GLfloat)n, (GLfloat)f};
    fgl_Ortho(p);
}
static inline void glLoadMatrixd(const GLdouble *m) {
    GLfloat f[16];
    for (int i = 0; i < 16; ++i) f[i] = (GLfloat)m[i];
    glLoadMatrixf(f);
}
static inline void glMultMatrixd(const GLdouble *m) {
    GLfloat f[16];
    for (int i = 0; i < 16; ++i) f[i] = (GLfloat)m[i];
    glMultMatrixf(f);
}

static inline void glDepthMask(GLboolean flag) { fgl_DepthMask(flag); }
static inline void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { fgl_ColorMask(r, g, b, a); }
static inline void glAlphaFunc(GLenum func, GLclampf ref) { fgl_AlphaFunc(func, FGL__F(ref)); }
static inline void glLineWidth(GLfloat width) { fgl_LineWidth(FGL__F(width)); }
static inline void glPointSize(GLfloat size) { fgl_PointSize(FGL__F(size)); }

static inline void glLightf(GLenum light, GLenum pname, GLfloat param) { fgl_Lightf(light, pname, FGL__F(param)); }
static inline void glLighti(GLenum light, GLenum pname, GLint param) { glLightf(light, pname, (GLfloat)param); }
static inline void glLightModelf(GLenum pname, GLfloat param) { fgl_LightModelf(pname, FGL__F(param)); }
static inline void glLightModeli(GLenum pname, GLint param) { glLightModelf(pname, (GLfloat)param); }
static inline void glMaterialf(GLenum face, GLenum pname, GLfloat param) { fgl_Materialf(face, pname, FGL__F(param)); }
static inline void glMateriali(GLenum face, GLenum pname, GLint param) { glMaterialf(face, pname, (GLfloat)param); }
static inline void glFogf(GLenum pname, GLfloat param) { fgl_Fogf(pname, FGL__F(param)); }
static inline void glFogi(GLenum pname, GLint param) { glFogf(pname, (GLfloat)param); }
static inline void glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    fgl_TexParameterf(target, pname, FGL__F(param));
}
static inline void glTexEnvf(GLenum target, GLenum pname, GLfloat param) { fgl_TexEnvf(target, pname, FGL__F(param)); }

/* ---- GLSL (the OpenGL ES 2.0 shader API, doc/spec_Foundation_gl.md §5) ----- */

typedef char GLchar;

#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_SHADER_TYPE 0x8B4F
#define GL_DELETE_STATUS 0x8B80
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_VALIDATE_STATUS 0x8B83
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_ATTACHED_SHADERS 0x8B85
#define GL_ACTIVE_UNIFORMS 0x8B86
#define GL_SHADER_SOURCE_LENGTH 0x8B88
#define GL_ACTIVE_ATTRIBUTES 0x8B89
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE1 0x84C1
#define GL_TEXTURE2 0x84C2
#define GL_TEXTURE3 0x84C3
#define GL_MAX_VERTEX_ATTRIBS 0x8869
#define GL_MAX_TEXTURE_IMAGE_UNITS 0x8872
#define GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS 0x8B4C
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#define GL_MAX_VERTEX_UNIFORM_VECTORS 0x8DFB
#define GL_MAX_VARYING_VECTORS 0x8DFC
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS 0x8DFD

void glActiveTexture(GLenum texture);
GLuint glCreateShader(GLenum type);
void glShaderSource(GLuint shader, GLsizei count, const GLchar *const *strings, const GLint *lengths);
void glCompileShader(GLuint shader);
void glDeleteShader(GLuint shader);
void glGetShaderiv(GLuint shader, GLenum pname, GLint *params);
void glGetShaderInfoLog(GLuint shader, GLsizei size, GLsizei *length, GLchar *log);
GLuint glCreateProgram(void);
void glAttachShader(GLuint program, GLuint shader);
void glDetachShader(GLuint program, GLuint shader);
void glBindAttribLocation(GLuint program, GLuint index, const GLchar *name);
void glLinkProgram(GLuint program);
void glUseProgram(GLuint program);
void glDeleteProgram(GLuint program);
void glGetProgramiv(GLuint program, GLenum pname, GLint *params);
void glGetProgramInfoLog(GLuint program, GLsizei size, GLsizei *length, GLchar *log);
GLint glGetAttribLocation(GLuint program, const GLchar *name);
GLint glGetUniformLocation(GLuint program, const GLchar *name);
void glUniform1fv(GLint location, GLsizei count, const GLfloat *value);
void glUniform2fv(GLint location, GLsizei count, const GLfloat *value);
void glUniform3fv(GLint location, GLsizei count, const GLfloat *value);
void glUniform4fv(GLint location, GLsizei count, const GLfloat *value);
void glUniform1iv(GLint location, GLsizei count, const GLint *value);
void glUniform2iv(GLint location, GLsizei count, const GLint *value);
void glUniform3iv(GLint location, GLsizei count, const GLint *value);
void glUniform4iv(GLint location, GLsizei count, const GLint *value);
void glEnableVertexAttribArray(GLuint index);
void glDisableVertexAttribArray(GLuint index);
void glVertexAttrib4fv(GLuint index, const GLfloat *value);

GLuint fgl_IsShader(GLuint name);
GLuint fgl_IsProgram(GLuint name);
void fgl_UniformMatrix(GLuint n, GLint location, GLsizei count, GLuint transpose, const GLfloat *value);
void fgl_VertexAttribPointer(GLuint index, GLint size, GLenum type, GLuint normalized, GLsizei stride,
                             const GLvoid *pointer);

static inline GLboolean glIsShader(GLuint name) { return (GLboolean)fgl_IsShader(name); }
static inline GLboolean glIsProgram(GLuint name) { return (GLboolean)fgl_IsProgram(name); }
static inline void glUniform1f(GLint l, GLfloat x) { glUniform1fv(l, 1, &x); }
static inline void glUniform2f(GLint l, GLfloat x, GLfloat y) {
    GLfloat v[2] = {x, y};
    glUniform2fv(l, 1, v);
}
static inline void glUniform3f(GLint l, GLfloat x, GLfloat y, GLfloat z) {
    GLfloat v[3] = {x, y, z};
    glUniform3fv(l, 1, v);
}
static inline void glUniform4f(GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    GLfloat v[4] = {x, y, z, w};
    glUniform4fv(l, 1, v);
}
static inline void glUniform1i(GLint l, GLint x) { glUniform1iv(l, 1, &x); }
static inline void glUniform2i(GLint l, GLint x, GLint y) {
    GLint v[2] = {x, y};
    glUniform2iv(l, 1, v);
}
static inline void glUniform3i(GLint l, GLint x, GLint y, GLint z) {
    GLint v[3] = {x, y, z};
    glUniform3iv(l, 1, v);
}
static inline void glUniform4i(GLint l, GLint x, GLint y, GLint z, GLint w) {
    GLint v[4] = {x, y, z, w};
    glUniform4iv(l, 1, v);
}
static inline void glUniformMatrix2fv(GLint l, GLsizei count, GLboolean transpose, const GLfloat *v) {
    fgl_UniformMatrix(2, l, count, transpose, v);
}
static inline void glUniformMatrix3fv(GLint l, GLsizei count, GLboolean transpose, const GLfloat *v) {
    fgl_UniformMatrix(3, l, count, transpose, v);
}
static inline void glUniformMatrix4fv(GLint l, GLsizei count, GLboolean transpose, const GLfloat *v) {
    fgl_UniformMatrix(4, l, count, transpose, v);
}
static inline void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized,
                                         GLsizei stride, const GLvoid *pointer) {
    fgl_VertexAttribPointer(index, size, type, normalized, stride, pointer);
}
static inline void glVertexAttrib1f(GLuint i, GLfloat x) {
    GLfloat v[4] = {x, 0, 0, 1};
    glVertexAttrib4fv(i, v);
}
static inline void glVertexAttrib2f(GLuint i, GLfloat x, GLfloat y) {
    GLfloat v[4] = {x, y, 0, 1};
    glVertexAttrib4fv(i, v);
}
static inline void glVertexAttrib3f(GLuint i, GLfloat x, GLfloat y, GLfloat z) {
    GLfloat v[4] = {x, y, z, 1};
    glVertexAttrib4fv(i, v);
}
static inline void glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    GLfloat v[4] = {x, y, z, w};
    glVertexAttrib4fv(i, v);
}
static inline void glVertexAttrib1fv(GLuint i, const GLfloat *v) { glVertexAttrib1f(i, v[0]); }
static inline void glVertexAttrib2fv(GLuint i, const GLfloat *v) { glVertexAttrib2f(i, v[0], v[1]); }
static inline void glVertexAttrib3fv(GLuint i, const GLfloat *v) { glVertexAttrib3f(i, v[0], v[1], v[2]); }

#ifdef __cplusplus
}
#endif
#endif
