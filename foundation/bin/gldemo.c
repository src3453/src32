/* gldemo: a libgl (OpenGL 1.1 on the VPU) sample (doc/spec_Foundation_gl.md).
 *
 *   gldemo [-h] [-t | -s]
 *
 * A lit, textured, fogged cube spins until q or Esc. -h uses 640x480. -t draws
 * one fixed test picture instead (foundation/tests/gl checks its pixels):
 * a display list, depth test, blending, alpha test, a textured vertex array,
 * wide lines, a point and a lit cube in its own viewport. -s draws a second
 * fixed picture with GLSL ES shaders. */
#include "cmd.h"
#include <GL/fndgl.h>
#include <foundation/keyboard.h>

#define USAGE "gldemo [-h] [-t | -s]\n"

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

static void hex(uint32_t v) {
    char text[11] = "0x";
    for (int i = 0; i < 8; ++i) text[2 + i] = "0123456789abcdef"[v >> (28 - 4 * i) & 15u];
    text[10] = 0;
    cmd_out(text);
}

/* A unit cube: per face the normal, then 4 corners counter-clockwise from outside. */
static const float FACES[6][5][3] = {
    {{0, 0, 1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},
    {{0, 0, -1}, {1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
    {{1, 0, 0}, {1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},
    {{-1, 0, 0}, {-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
    {{0, 1, 0}, {-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},
    {{0, -1, 0}, {-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
};
static const float FACE_COLORS[6][3] = {{1, 0.3f, 0.3f}, {0.3f, 1, 0.3f}, {0.3f, 0.3f, 1},
                                        {1, 1, 0.3f}, {0.3f, 1, 1}, {1, 0.3f, 1}};
static const float CORNER_UV[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

static void cube(void) {
    glBegin(GL_QUADS);
    for (int f = 0; f < 6; ++f) {
        glNormal3fv(FACES[f][0]);
        glColor3fv(FACE_COLORS[f]);
        for (int k = 0; k < 4; ++k) {
            glTexCoord2fv(CORNER_UV[k]);
            glVertex3fv(FACES[f][1 + k]);
        }
    }
    glEnd();
}

static GLuint checker_texture(void) {
    static GLubyte pixels[16 * 16 * 3];
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            GLubyte v = ((x >> 2) ^ (y >> 2)) & 1 ? 255 : 96;
            for (int c = 0; c < 3; ++c) pixels[(y * 16 + x) * 3 + c] = v;
        }
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pixels);
    return name;
}

static void lights(void) {
    static const float position[4] = {1, 1, 1, 0}, white[4] = {1, 1, 1, 1}, spec[4] = {0.6f, 0.6f, 0.6f, 1};
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glLightfv(GL_LIGHT0, GL_POSITION, position);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, white);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 24.0f);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
}

static void lit_cube(float yaw, float pitch, float distance) {
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_NORMALIZE);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.5, 0.5, -0.5, 0.5, 1.0, 20.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -distance);
    glRotatef(pitch, 1.0f, 0.0f, 0.0f);
    glRotatef(yaw, 0.0f, 1.0f, 0.0f);
    cube();
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
}

/* The fixed picture of -t (coordinates in pixels, y up). */
static void test_picture(void) {
    glClearColor(0.0f, 0.0f, 0.25f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 320.0, 0.0, 240.0, -10.0, 10.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);

    /* A red square from a display list, then a blue one behind it (eye z -5 < -0.5) drawn later. */
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    glColor3f(1.0f, 0.0f, 0.0f);
    glBegin(GL_QUADS);
    glVertex3f(20, 150, -0.5f);
    glVertex3f(100, 150, -0.5f);
    glVertex3f(100, 230, -0.5f);
    glVertex3f(20, 230, -0.5f);
    glEnd();
    glEndList();
    glCallList(list);
    glColor3f(0.0f, 0.0f, 1.0f);
    glBegin(GL_TRIANGLE_STRIP);
    glVertex3f(60, 110, -5.0f);
    glVertex3f(140, 110, -5.0f);
    glVertex3f(60, 190, -5.0f);
    glVertex3f(140, 190, -5.0f);
    glEnd();

    /* Half-transparent yellow over the red square. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1.0f, 1.0f, 0.0f, 0.5f);
    glRectf(20, 190, 60, 230);
    glDisable(GL_BLEND);

    /* Alpha test removes a faint magenta square. */
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glColor4f(1.0f, 0.0f, 1.0f, 0.2f);
    glRectf(150, 20, 190, 60);
    glDisable(GL_ALPHA_TEST);

    /* A 2x2 texture: white, red on the first row (t = 0), green, blue on the second. */
    static const GLubyte texels[12] = {
        255, 255, 255, /* white */
        255, 0,   0,   /* red */
        0,   255, 0,   /* green */
        0,   0,   255, /* blue */
    };
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    static const float positions[8] = {210, 20, 310, 20, 310, 120, 210, 120};
    static const float uvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, positions);
    glTexCoordPointer(2, GL_FLOAT, 0, uvs);
    glDrawArrays(GL_QUADS, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisable(GL_TEXTURE_2D);

    /* A green frame of 3-pixel lines and a white point. */
    glDisable(GL_DEPTH_TEST);
    glLineWidth(3.0f);
    glColor3f(0.0f, 1.0f, 0.0f);
    glBegin(GL_LINE_LOOP);
    glVertex2f(5, 5);
    glVertex2f(315, 5);
    glVertex2f(315, 235);
    glVertex2f(5, 235);
    glEnd();
    glPointSize(6.0f);
    glColor3f(1.0f, 1.0f, 1.0f);
    glBegin(GL_POINTS);
    glVertex2f(260, 200);
    glEnd();

    /* A lit cube in an 80x80 viewport at (150, 130). */
    glViewport(150, 130, 80, 80);
    glClear(GL_DEPTH_BUFFER_BIT);
    lights();
    lit_cube(40.0f, 30.0f, 3.2f);
    glViewport(0, 0, 320, 240);
}

/* -s: the same screen through GLSL ES programs. Positions are in pixels. */
static const char *const VERTEX_SOURCE =
    "attribute vec3 position;\n"
    "attribute vec4 extra;\n"
    "uniform vec2 screen;\n"
    "varying vec4 v;\n"
    "void main() {\n"
    "  v = extra;\n"
    "  gl_Position = vec4(position.xy / screen * 2.0 - 1.0, position.z, 1.0);\n"
    "}\n";

static const char *const FRAGMENT_SOURCE[] = {
    /* 0: a uniform times the varying */
    "precision mediump float;\n"
    "uniform vec4 tint;\n"
    "varying vec4 v;\n"
    "void main() { gl_FragColor = v * tint; }\n",
    /* 1: a texture on unit 1; blue texels are discarded */
    "precision mediump float;\n"
    "uniform sampler2D image;\n"
    "varying vec4 v;\n"
    "void main() {\n"
    "  vec4 c = texture2D(image, v.xy);\n"
    "  if (c.b > 0.5 && c.r < 0.5) discard;\n"
    "  gl_FragColor = c;\n"
    "}\n",
    /* 2: stripes from gl_FragCoord and a loop */
    "precision mediump float;\n"
    "varying vec4 v;\n"
    "void main() {\n"
    "  float level = 0.0;\n"
    "  for (int i = 0; i < 4; ++i) if (gl_FragCoord.x > 180.0 + 10.0 * float(i)) level += 0.25;\n"
    "  gl_FragColor = vec4(level, gl_FragCoord.y > 200.0 ? 1.0 : 0.0, v.b, 1.0);\n"
    "}\n",
    /* 3: per-pixel diffuse and specular light on a bumped normal */
    "precision mediump float;\n"
    "uniform vec3 light;\n"
    "varying vec4 v;\n"
    "void main() {\n"
    "  vec3 n = normalize(vec3(v.xy, 1.0));\n"
    "  vec3 l = normalize(light);\n"
    "  float diffuse = max(dot(n, l), 0.0);\n"
    "  float spec = pow(max(dot(reflect(-l, n), vec3(0.0, 0.0, 1.0)), 0.0), 16.0);\n"
    "  gl_FragColor = vec4(vec3(0.1, 0.1, 0.4) * diffuse + vec3(spec), 1.0);\n"
    "}\n",
};

static GLuint build_program(const char *fragment) {
    GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram();
    glShaderSource(vs, 1, &VERTEX_SOURCE, 0);
    glShaderSource(fs, 1, &fragment, 0);
    glCompileShader(vs);
    glCompileShader(fs);
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "position");
    glBindAttribLocation(program, 1, "extra");
    glLinkProgram(program);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        static GLchar log[512];
        glGetShaderInfoLog(vs, sizeof log, 0, log);
        cmd_out(log);
        glGetShaderInfoLog(fs, sizeof log, 0, log);
        cmd_out(log);
        glGetProgramInfoLog(program, sizeof log, 0, log);
        cmd_out(log);
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return ok ? program : 0;
}

/* A rectangle as a strip: positions in pixels, extra from (u0, v0) to (u1, v1). */
static void rectangle(float x0, float y0, float x1, float y1, float z, float u0, float v0, float u1, float v1,
                      float b, float a) {
    const float positions[12] = {x0, y0, z, x1, y0, z, x0, y1, z, x1, y1, z};
    const float extra[16] = {u0, v0, b, a, u1, v0, b, a, u0, v1, b, a, u1, v1, b, a};
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, positions);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, extra);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static GLuint use(GLuint program) {
    glUseProgram(program);
    glUniform2f(glGetUniformLocation(program, "screen"), 320.0f, 240.0f);
    return program;
}

static int shader_picture(void) {
    GLuint programs[4];
    for (int i = 0; i < 4; ++i)
        if (!(programs[i] = build_program(FRAGMENT_SOURCE[i]))) return 0;

    glClearColor(0.0f, 0.0f, 0.25f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);

    /* A red square, then a green one behind it; the uniform tints them. */
    GLuint p = use(programs[0]);
    glUniform4f(glGetUniformLocation(p, "tint"), 1.0f, 1.0f, 1.0f, 1.0f);
    rectangle(20, 150, 100, 230, -0.5f, 1, 0, 1, 0, 0, 1);
    rectangle(60, 110, 140, 190, 0.5f, 0, 1, 0, 1, 0, 1);
    /* Half-transparent yellow over the red square, by index. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glUniform4f(glGetUniformLocation(p, "tint"), 1.0f, 1.0f, 0.0f, 0.5f);
    static const float corners[12] = {20, 190, 0, 60, 190, 0, 60, 230, 0, 20, 230, 0};
    static const GLubyte white[16] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
    static const GLubyte order[6] = {0, 1, 2, 0, 2, 3};
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, corners);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, white);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, order);
    glDisable(GL_BLEND);

    /* White, red / green, blue texels; the blue one is discarded. */
    static const GLubyte texels[12] = {255, 255, 255, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    GLuint texture;
    glActiveTexture(GL_TEXTURE1);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE0);
    p = use(programs[1]);
    glUniform1i(glGetUniformLocation(p, "image"), 1);
    rectangle(210, 20, 310, 120, 0, 0, 0, 1, 1, 0, 1);

    use(programs[2]);
    rectangle(180, 180, 220, 220, 0, 0, 0, 0, 0, 1, 1);

    /* Light from the front over normals that tilt left to right. */
    p = use(programs[3]);
    glUniform3f(glGetUniformLocation(p, "light"), 0.0f, 0.0f, 1.0f);
    rectangle(20, 20, 120, 80, 0, -1, 0, 1, 0, 0, 1);

    /* The fixed function again, after the programs. */
    glUseProgram(0);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 320.0, 0.0, 240.0, -10.0, 10.0);
    glColor3f(1.0f, 0.0f, 1.0f);
    glRectf(150, 20, 190, 60);
    return 1;
}

static int32_t gldemo(uint32_t argc) {
    uint32_t flags = FNDGL_DOUBLE;
    int test = 0, shaders = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *a = fnd_argv(i);
        if (equal(a, "-h")) flags |= FNDGL_HIGH;
        else if (equal(a, "-t")) test = 1;
        else if (equal(a, "-s")) test = shaders = 1;
        else return cmd_usage(USAGE);
    }
    fnd_status st = fndglInit(flags);
    if (st != FND_OK) return cmd_report("gldemo", "/dev/vpu", st);
    GLint width, height;
    fndglGetSize(&width, &height);
    GLuint texture = 0;
    float yaw = 0.0f;
    if (test) {
        if (!shaders) test_picture();
        else if (!shader_picture()) cmd_out("gldemo: shader build failed\n");
        st = fndglSwapBuffers();
        GLenum error = glGetError();
        GLuint device = fndglDeviceErrors();
        if (error || device) {
            cmd_out("gldemo: GL error ");
            hex(error);
            cmd_out(" device ");
            hex(device);
            cmd_out("\n");
        } else {
            cmd_out("gldemo: ok\n");
        }
    } else {
        texture = checker_texture();
        lights();
        static const float fog_color[4] = {0.05f, 0.05f, 0.15f, 1.0f};
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogf(GL_FOG_START, 2.0f);
        glFogf(GL_FOG_END, 8.0f);
        glFogfv(GL_FOG_COLOR, fog_color);
        glClearColor(fog_color[0], fog_color[1], fog_color[2], 1.0f);
    }
    for (;;) {
        fnd_key_t key;
        fnd_status k;
        int quit = 0;
        while ((k = fnd_con_pollkey(&key)) == FND_OK)
            if (key.code == FND_KEY_ESC || (key.code == FND_KEY_CHAR && key.ch == 'q')) quit = 1;
        if (quit || (k != FND_OK && k != FND_END)) break;
        if (test) {
            fnd_sys_sleep(2);
            continue;
        }
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_FOG);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        float distance = 4.5f + 2.0f * (yaw < 180.0f ? yaw : 360.0f - yaw) / 180.0f;
        lit_cube(yaw, 25.0f, distance);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_FOG);
        st = fndglSwapBuffers();
        if (st != FND_OK) break;
        yaw += 2.0f;
        if (yaw >= 360.0f) yaw -= 360.0f;
    }
    fndglTerminate();
    return st == FND_OK ? FND_OK : cmd_report("gldemo", "/dev/vpu", st);
}

CMD_MAIN(gldemo)
