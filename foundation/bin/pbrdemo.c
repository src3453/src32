/* pbrdemo: physically based rendering with libgl's GLSL ES shaders
 * (doc/spec_Foundation_shell.md).
 *
 *   pbrdemo [-h] [-m] [-t]
 *
 * A Cook-Torrance BRDF (GGX distribution, approximated height-correlated
 * Smith visibility, Schlick Fresnel), one directional light and an analytic
 * sky/ground environment. The first scene is the usual material chart: rows
 * gold, silver and red plastic, columns roughness 0.1 to 0.9. The second (-m,
 * or the m key) is a torus with albedo, normal and occlusion/roughness/
 * metallic textures. Space pauses; q or Esc quits and prints the number
 * of frames drawn. -h uses 640x480. -t draws
 * one still frame and reports GL errors.
 *
 * The fragment shaders are longer than the 64 instructions of VSIv1, so they
 * need a VPU with VSIv2. */
#include "cmd.h"
#include <GL/fndgl.h>
#include <foundation/keyboard.h>

#define USAGE "pbrdemo [-h] [-m] [-t]\n"
#define PI 3.14159265f

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

static void number(uint32_t v) {
    char text[11];
    int at = 10;
    text[at] = 0;
    do text[--at] = (char)('0' + v % 10);
    while (v /= 10);
    cmd_out(text + at);
}

/* ---- shaders ------------------------------------------------------------ */

/* Colors are linear inside the shader; the output is Reinhard tone mapped and
 * encoded with gamma 2 (a square root), so textures hold square roots too. */
static const char *const LIGHTING =
    "precision mediump float;\n"
    "uniform vec3 eye;\n"
    "uniform vec3 lightDir;\n"
    "uniform vec3 lightColor;\n"
    "vec3 shade(vec3 n, vec3 p, vec3 albedo, float metal, float rough, float ao) {\n"
    "  vec3 v = normalize(eye - p);\n"
    "  vec3 h = normalize(v + lightDir);\n"
    "  float nl = max(dot(n, lightDir), 0.0);\n"
    "  float nv = max(dot(n, v), 0.001);\n"
    "  float nh = max(dot(n, h), 0.0);\n"
    "  float a = rough * rough;\n"
    "  float a2 = a * a;\n"
    "  float d = nh * nh * (a2 - 1.0) + 1.0;\n"
    "  float spec = a2 / (d * d) * 0.5 / mix(2.0 * nl * nv, nl + nv, a);\n"
    "  float t = 1.0 - max(dot(v, h), 0.0);\n"
    "  float t2 = t * t;\n"
    "  vec3 f0 = mix(vec3(0.04), albedo, metal);\n"
    "  vec3 f = f0 + (1.0 - f0) * (t2 * t2 * t);\n"
    "  vec3 diffuse = albedo * (1.0 - metal);\n"
    "  vec3 color = (diffuse * (1.0 - f) + f * spec) * lightColor * nl;\n"
    /* The environment: a sky over a ground, sharper for smoother surfaces,
     * with Lazarov's fit of the split-sum BRDF table. */
    "  vec3 sky = vec3(0.45, 0.55, 0.75);\n"
    "  vec3 ground = vec3(0.16, 0.12, 0.09);\n"
    "  vec3 r = reflect(-v, n);\n"
    "  vec3 irradiance = mix(ground, sky, n.y * 0.5 + 0.5);\n"
    "  vec3 env = mix(ground, sky, clamp(r.y * (1.0 - a) * 4.0 + 0.5, 0.0, 1.0));\n"
    "  env = mix(env, irradiance, a);\n"
    "  vec4 k = vec4(-1.0, -0.0275, -0.572, 0.022) * rough + vec4(1.0, 0.0425, 1.04, -0.04);\n"
    "  float a004 = min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y;\n"
    "  vec2 ab = vec2(-1.04, 1.04) * a004 + k.zw;\n"
    "  color += (diffuse * irradiance + env * (f0 * ab.x + ab.y)) * ao;\n"
    "  color = color / (color + 1.0);\n"
    "  return sqrt(color);\n"
    "}\n";

static const char *const BALL_VERTEX =
    "attribute vec3 position;\n"
    "attribute vec3 normal;\n"
    "uniform mat4 viewproj;\n"
    "uniform vec4 placement;\n"
    "varying vec3 vNormal;\n"
    "varying vec3 vPosition;\n"
    "void main() {\n"
    "  vPosition = position * placement.w + placement.xyz;\n"
    "  vNormal = normal;\n"
    "  gl_Position = viewproj * vec4(vPosition, 1.0);\n"
    "}\n";

static const char *const BALL_FRAGMENT =
    "uniform vec3 albedo;\n"
    "uniform vec2 material;\n"
    "varying vec3 vNormal;\n"
    "varying vec3 vPosition;\n"
    "void main() {\n"
    "  gl_FragColor = vec4(shade(normalize(vNormal), vPosition, albedo, material.x, material.y, 1.0), 1.0);\n"
    "}\n";

static const char *const MAPPED_VERTEX =
    "attribute vec3 position;\n"
    "attribute vec3 normal;\n"
    "attribute vec3 tangent;\n"
    "attribute vec2 uv;\n"
    "uniform mat4 viewproj;\n"
    "uniform mat4 model;\n"
    "varying vec3 vNormal;\n"
    "varying vec3 vTangent;\n"
    "varying vec3 vPosition;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  vec4 p = model * vec4(position, 1.0);\n"
    "  vPosition = p.xyz;\n"
    "  vNormal = (model * vec4(normal, 0.0)).xyz;\n"
    "  vTangent = (model * vec4(tangent, 0.0)).xyz;\n"
    "  vUv = uv;\n"
    "  gl_Position = viewproj * p;\n"
    "}\n";

static const char *const MAPPED_FRAGMENT =
    "uniform sampler2D albedoMap;\n"
    "uniform sampler2D normalMap;\n"
    "uniform sampler2D ormMap;\n"
    "varying vec3 vNormal;\n"
    "varying vec3 vTangent;\n"
    "varying vec3 vPosition;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  vec3 base = texture2D(albedoMap, vUv).rgb;\n"
    "  vec3 m = texture2D(normalMap, vUv).rgb * 2.0 - 1.0;\n"
    "  vec3 orm = texture2D(ormMap, vUv).rgb;\n"
    "  vec3 n = normalize(vNormal);\n"
    "  vec3 t = normalize(vTangent);\n"
    "  vec3 b = cross(n, t);\n"
    "  n = normalize(t * m.x + b * m.y + n * m.z);\n"
    "  gl_FragColor = vec4(shade(n, vPosition, base * base, orm.b, orm.g, orm.r), 1.0);\n"
    "}\n";

static GLchar build_log[256];

static GLuint build_program(const char *vertex, const char *fragment) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram();
    const char *fragments[2] = {LIGHTING, fragment};
    glShaderSource(vs, 1, &vertex, 0);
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
    if (!ok) { /* kept: fndglTerminate clears the screen */
        glGetShaderInfoLog(vs, sizeof build_log, 0, build_log);
        if (!build_log[0]) glGetShaderInfoLog(fs, sizeof build_log, 0, build_log);
        if (!build_log[0]) glGetProgramInfoLog(program, sizeof build_log, 0, build_log);
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return ok ? program : 0;
}

/* ---- math --------------------------------------------------------------- */

/* sin without libm: reduce to [-pi/2, pi/2], then a Taylor series. */
static float sine(float x) {
    float turns = x / (2.0f * PI);
    x -= 2.0f * PI * (float)(int)(turns + (turns >= 0.0f ? 0.5f : -0.5f));
    if (x > PI / 2) x = PI - x;
    if (x < -PI / 2) x = -PI - x;
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}
static float cosine(float x) { return sine(x + PI / 2); }

/* Column-major, as glUniformMatrix4fv takes it. */
static void multiply(float *out, const float *a, const float *b) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + r] * b[c * 4 + k];
            out[c * 4 + r] = s;
        }
}

/* The camera looks down -z from (0, 0, distance). */
static void camera(float *out, float distance) {
    const float near = 1.0f, far = 30.0f, half_height = 0.28f, half_width = half_height * 4.0f / 3.0f;
    const float projection[16] = {near / half_width, 0, 0, 0, 0, near / half_height, 0, 0,
                                  0, 0, -(far + near) / (far - near), -1,
                                  0, 0, -2.0f * far * near / (far - near), 0};
    const float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, -distance, 1};
    multiply(out, projection, view);
}

/* ---- meshes ------------------------------------------------------------- */

typedef struct {
    float position[3], normal[3], tangent[3], uv[2];
} vertex_t;

#define BALL_SLICES 20
#define BALL_STACKS 12
#define TORUS_MAJOR 48
#define TORUS_MINOR 24

#define BALL_INDICES (BALL_SLICES * BALL_STACKS * 6)
#define TORUS_INDICES (TORUS_MAJOR * TORUS_MINOR * 6)

/* The meshes and the texture work buffer come from the heap after the shaders
 * are linked, so the memory the compiler needs is free while it runs. */
static vertex_t *ball, *torus;
static GLushort *ball_indices, *torus_indices;

/* A grid of (columns + 1) x (rows + 1) vertices as triangles, counter-clockwise
 * from outside when u runs right and v runs up. */
static void grid_indices(GLushort *out, int columns, int rows) {
    for (int j = 0; j < rows; ++j)
        for (int i = 0; i < columns; ++i) {
            GLushort a = (GLushort)(j * (columns + 1) + i), b = (GLushort)(a + 1),
                     c = (GLushort)(a + columns + 1), d = (GLushort)(c + 1);
            *out++ = a, *out++ = b, *out++ = d;
            *out++ = a, *out++ = d, *out++ = c;
        }
}

static int build_meshes(void) {
    ball = fnd_mem_alloc((BALL_SLICES + 1) * (BALL_STACKS + 1) * sizeof *ball);
    torus = fnd_mem_alloc((TORUS_MAJOR + 1) * (TORUS_MINOR + 1) * sizeof *torus);
    ball_indices = fnd_mem_alloc(BALL_INDICES * sizeof *ball_indices);
    torus_indices = fnd_mem_alloc(TORUS_INDICES * sizeof *torus_indices);
    if (!ball || !torus || !ball_indices || !torus_indices) return 0;
    for (int j = 0; j <= BALL_STACKS; ++j)
        for (int i = 0; i <= BALL_SLICES; ++i) {
            float theta = 2.0f * PI * i / BALL_SLICES, phi = PI * j / BALL_STACKS - PI / 2;
            vertex_t *v = &ball[j * (BALL_SLICES + 1) + i];
            v->position[0] = v->normal[0] = cosine(phi) * sine(theta);
            v->position[1] = v->normal[1] = sine(phi);
            v->position[2] = v->normal[2] = cosine(phi) * cosine(theta);
        }
    grid_indices(ball_indices, BALL_SLICES, BALL_STACKS);
    for (int j = 0; j <= TORUS_MINOR; ++j)
        for (int i = 0; i <= TORUS_MAJOR; ++i) {
            float theta = 2.0f * PI * i / TORUS_MAJOR, phi = 2.0f * PI * j / TORUS_MINOR;
            float st = sine(theta), ct = cosine(theta), sp = sine(phi), cp = cosine(phi);
            vertex_t *v = &torus[j * (TORUS_MAJOR + 1) + i];
            float ring = 1.25f + 0.55f * cp;
            v->position[0] = ring * st, v->position[1] = ring * ct * -1.0f, v->position[2] = 0.55f * sp;
            v->normal[0] = cp * st, v->normal[1] = -cp * ct, v->normal[2] = sp;
            v->tangent[0] = ct, v->tangent[1] = st, v->tangent[2] = 0.0f;
            v->uv[0] = 6.0f * i / TORUS_MAJOR, v->uv[1] = 2.0f * j / TORUS_MINOR;
        }
    grid_indices(torus_indices, TORUS_MAJOR, TORUS_MINOR);
    return 1;
}

/* ---- textures ----------------------------------------------------------- */

#define TEXTURE 128

static uint32_t hash(uint32_t x, uint32_t y) {
    uint32_t h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h = (h ^ h >> 15) * 0x2C1B3C6Du;
    return h ^ h >> 13;
}

/* Height of a 2x2 set of bevelled plates, 0 in the groove to 8 on top. */
static int height(int x, int y) {
    int cx = (x + TEXTURE) % (TEXTURE / 2), cy = (y + TEXTURE) % (TEXTURE / 2);
    int edge = cx < cy ? cx : cy;
    if (TEXTURE / 2 - 1 - cx < edge) edge = TEXTURE / 2 - 1 - cx;
    if (TEXTURE / 2 - 1 - cy < edge) edge = TEXTURE / 2 - 1 - cy;
    edge -= 2;
    return edge < 0 ? 0 : edge > 8 ? 8 : edge;
}

enum { ALBEDO_MAP, NORMAL_MAP, ORM_MAP };

/* Gold plates and blue lacquer plates on a dark, rough groove. */
static void texel(int map, int x, int y, GLubyte *out) {
    int h = height(x, y);
    int gold = ((x / (TEXTURE / 2)) ^ (y / (TEXTURE / 2))) & 1;
    int grain = (int)(hash((uint32_t)x, (uint32_t)y) & 31u);
    int scratch = (int)(hash((uint32_t)x / 16u, (uint32_t)y) & 63u);
    if (map == NORMAL_MAP) {
        int nx = (height(x - 1, y) - height(x + 1, y)) * 24, ny = (height(x, y - 1) - height(x, y + 1)) * 24;
        float length = __builtin_sqrtf((float)(nx * nx + ny * ny + 96 * 96));
        out[0] = (GLubyte)(128.0f + 127.0f * nx / length);
        out[1] = (GLubyte)(128.0f + 127.0f * ny / length);
        out[2] = (GLubyte)(128.0f + 127.0f * 96.0f / length);
    } else if (map == ALBEDO_MAP) {
        if (h == 0) out[0] = out[1] = out[2] = (GLubyte)(40 + grain);
        else if (gold) out[0] = 255, out[1] = 216, out[2] = 138;
        else out[0] = (GLubyte)(20 + grain / 4), out[1] = (GLubyte)(70 + grain / 4), out[2] = (GLubyte)(160 + grain / 4);
    } else { /* occlusion, roughness, metallic */
        if (h == 0) out[0] = 140, out[1] = 230, out[2] = 0;
        else if (gold) out[0] = 255, out[1] = (GLubyte)(56 + scratch), out[2] = 255;
        else out[0] = 255, out[1] = 48, out[2] = 0;
    }
}

/* Builds the three maps on texture units 0 to 2. */
static int build_textures(void) {
    GLubyte *pixels = fnd_mem_alloc(TEXTURE * TEXTURE * 3); /* one map at a time */
    if (!pixels) return 0;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int map = ALBEDO_MAP; map <= ORM_MAP; ++map) {
        for (int y = 0; y < TEXTURE; ++y)
            for (int x = 0; x < TEXTURE; ++x) texel(map, x, y, &pixels[(y * TEXTURE + x) * 3]);
        GLuint name;
        glActiveTexture(GL_TEXTURE0 + map);
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, TEXTURE, TEXTURE, 0, GL_RGB, GL_UNSIGNED_BYTE, pixels);
    }
    fnd_mem_free(pixels);
    return 1;
}

/* ---- scenes ------------------------------------------------------------- */

static GLuint ball_program, mapped_program;

static void set_light(GLuint program, float angle, float distance) {
    glUseProgram(program);
    float x = sine(angle) * 0.7f, y = 0.55f, z = cosine(angle) * 0.7f;
    float scale = 1.0f / __builtin_sqrtf(x * x + y * y + z * z);
    glUniform3f(glGetUniformLocation(program, "eye"), 0.0f, 0.0f, distance);
    glUniform3f(glGetUniformLocation(program, "lightDir"), x * scale, y * scale, z * scale);
    glUniform3f(glGetUniformLocation(program, "lightColor"), 2.6f, 2.45f, 2.2f);
}

static void attribute(GLuint location, int size, const float *first) {
    glEnableVertexAttribArray(location);
    glVertexAttribPointer(location, size, GL_FLOAT, GL_FALSE, sizeof(vertex_t), first);
}

static void chart(float light) {
    static const float colors[3][3] = {{1.0f, 0.71f, 0.29f}, {0.95f, 0.93f, 0.88f}, {0.55f, 0.02f, 0.02f}};
    static const float metal[3] = {1.0f, 1.0f, 0.0f};
    const float distance = 8.0f;
    float viewproj[16];
    camera(viewproj, distance);
    set_light(ball_program, light, distance);
    glUniformMatrix4fv(glGetUniformLocation(ball_program, "viewproj"), 1, GL_FALSE, viewproj);
    GLint placement = glGetUniformLocation(ball_program, "placement");
    GLint albedo = glGetUniformLocation(ball_program, "albedo");
    GLint material = glGetUniformLocation(ball_program, "material");
    attribute(0, 3, ball[0].position);
    attribute(1, 3, ball[0].normal);
    glDisableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    for (int row = 0; row < 3; ++row) {
        glUniform3f(albedo, colors[row][0], colors[row][1], colors[row][2]);
        for (int column = 0; column < 5; ++column) {
            glUniform4f(placement, (column - 2) * 1.12f, (1 - row) * 1.25f, 0.0f, 0.5f);
            glUniform2f(material, metal[row], 0.1f + 0.2f * column);
            glDrawElements(GL_TRIANGLES, BALL_INDICES, GL_UNSIGNED_SHORT, ball_indices);
        }
    }
}

static void mapped(float spin, float light) {
    const float distance = 7.0f;
    float viewproj[16], model[16];
    camera(viewproj, distance);
    float sx = sine(0.7f * sine(spin)), cx = cosine(0.7f * sine(spin)), sy = sine(spin), cy = cosine(spin);
    const float turn[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
    const float tilt[16] = {1, 0, 0, 0, 0, cx, sx, 0, 0, -sx, cx, 0, 0, 0, 0, 1};
    multiply(model, tilt, turn);
    set_light(mapped_program, light, distance);
    glUniformMatrix4fv(glGetUniformLocation(mapped_program, "viewproj"), 1, GL_FALSE, viewproj);
    glUniformMatrix4fv(glGetUniformLocation(mapped_program, "model"), 1, GL_FALSE, model);
    glUniform1i(glGetUniformLocation(mapped_program, "albedoMap"), 0);
    glUniform1i(glGetUniformLocation(mapped_program, "normalMap"), 1);
    glUniform1i(glGetUniformLocation(mapped_program, "ormMap"), 2);
    attribute(0, 3, torus[0].position);
    attribute(1, 3, torus[0].normal);
    attribute(2, 3, torus[0].tangent);
    attribute(3, 2, torus[0].uv);
    glDrawElements(GL_TRIANGLES, TORUS_INDICES, GL_UNSIGNED_SHORT, torus_indices);
}

static void frame(int scene, float spin, float light) {
    glClearColor(0.16f, 0.18f, 0.22f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (scene) mapped(spin, light);
    else chart(light);
}

static int32_t pbrdemo(uint32_t argc) {
    uint32_t flags = FNDGL_DOUBLE;
    int scene = 0, still = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *a = fnd_argv(i);
        if (equal(a, "-h")) flags |= FNDGL_HIGH;
        else if (equal(a, "-m")) scene = 1;
        else if (equal(a, "-t")) still = 1;
        else return cmd_usage(USAGE);
    }
    fnd_status st = fndglInit(flags);
    if (st != FND_OK) return cmd_report("pbrdemo", "/dev/vpu", st);

    /* Link first: the compiler needs about 1 MiB of the heap in one piece. */
    ball_program = build_program(BALL_VERTEX, BALL_FRAGMENT);
    mapped_program = build_program(MAPPED_VERTEX, MAPPED_FRAGMENT);
    if (!ball_program || !mapped_program) {
        fndglTerminate();
        cmd_out("pbrdemo: shader build failed\n");
        cmd_out(build_log);
        return cmd_report("pbrdemo", "shaders", FND_E_UNSUPPORTED);
    }
    if (!build_meshes() || !build_textures()) {
        fndglTerminate();
        return cmd_report("pbrdemo", "heap", FND_E_NO_MEMORY);
    }
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);

    float spin = 0.6f, light = 0.6f;
    int paused = 0;
    uint32_t frames = 0, start = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    if (still) {
        frame(scene, spin, light);
        st = fndglSwapBuffers();
        cmd_out(glGetError() || fndglDeviceErrors() ? "pbrdemo: GL error\n" : "pbrdemo: ok\n");
    }
    while (st == FND_OK) {
        fnd_key_t key;
        fnd_status k;
        int quit = 0;
        while ((k = fnd_con_pollkey(&key)) == FND_OK) {
            if (key.code == FND_KEY_ESC || (key.code == FND_KEY_CHAR && key.ch == 'q')) quit = 1;
            else if (key.code == FND_KEY_CHAR && key.ch == 'm') scene = !scene;
            else if (key.code == FND_KEY_CHAR && key.ch == ' ') paused = !paused;
        }
        if (quit || (k != FND_OK && k != FND_END)) break;
        if (still || paused) {
            fnd_sys_sleep(2);
            continue;
        }
        frame(scene, spin, light);
        st = fndglSwapBuffers();
        ++frames;
        spin += 0.08f;
        light += 0.13f;
        if (spin > 2.0f * PI) spin -= 2.0f * PI;
        if (light > 2.0f * PI) light -= 2.0f * PI;
    }
    uint32_t ticks = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO) - start;
    fndglTerminate();
    if (!still) {
        number(frames);
        cmd_out(" frames in ");
        number(ticks / (uint32_t)fnd_sys_time_get(FND_TIME_TICK_HZ));
        cmd_out(" s\n");
    }
    return st == FND_OK ? FND_OK : cmd_report("pbrdemo", "/dev/vpu", st);
}

CMD_MAIN(pbrdemo)
