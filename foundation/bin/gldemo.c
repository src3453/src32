/* gldemo: a libgl (OpenGL 1.1 on the VPU) sample (doc/spec_Foundation_gl.md).
 *
 *   gldemo [-h] [-t]
 *
 * A lit, textured, fogged cube spins until q or Esc. -h uses 640x480. -t draws
 * one fixed test picture instead (foundation/tests/gl checks its pixels):
 * a display list, depth test, blending, alpha test, a textured vertex array,
 * wide lines, a point and a lit cube in its own viewport. */
#include "cmd.h"
#include <GL/fndgl.h>
#include <foundation/keyboard.h>

#define USAGE "gldemo [-h] [-t]\n"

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

static int32_t gldemo(uint32_t argc) {
    uint32_t flags = FNDGL_DOUBLE;
    int test = 0;
    for (uint32_t i = 1; i < argc; ++i) {
        const char *a = fnd_argv(i);
        if (equal(a, "-h")) flags |= FNDGL_HIGH;
        else if (equal(a, "-t")) test = 1;
        else return cmd_usage(USAGE);
    }
    fnd_status st = fndglInit(flags);
    if (st != FND_OK) return cmd_report("gldemo", "/dev/vpu", st);
    GLint width, height;
    fndglGetSize(&width, &height);
    GLuint texture = 0;
    float yaw = 0.0f;
    if (test) {
        test_picture();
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
