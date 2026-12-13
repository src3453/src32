/* libgl context: fndglInit and friends (<GL/fndgl.h>, doc/spec_Foundation_gl.md §2). */
#include "gl_internal.h"
#include <foundation/fb.h>

static void zero(void *p, uint32_t bytes) {
    uint32_t *w = p;
    for (uint32_t i = 0; i < bytes / 4u; ++i) w[i] = 0;
}

static void set4(float *d, float a, float b, float c, float e) {
    d[0] = a;
    d[1] = b;
    d[2] = c;
    d[3] = e;
}

static void identity(float *m) {
    for (int i = 0; i < 16; ++i) m[i] = (i % 5) == 0 ? 1.0f : 0.0f;
}

static fnd_status console_display(uint32_t op, uint32_t mode, uint32_t *old) {
    uint32_t args[4] = {mode, 0, 0, 0};
    fnd_msg reply;
    fnd_status st = fnd_call(fnd_console(), op, args, 0, 0, 0, 0, &reply);
    if (st == FND_OK && old) *old = reply.a0;
    return st;
}

/* The initial state of GL 1.1 (its state tables, §6.2). */
static void defaults(fgl_context *c) {
    identity(c->modelview[0].m);
    identity(c->projection[0].m);
    identity(c->texture[0].m);
    c->matrix_mode = GL_MODELVIEW;
    c->viewport[2] = (GLint)c->width;
    c->viewport[3] = (GLint)c->height;
    c->scissor[2] = (GLint)c->width;
    c->scissor[3] = (GLint)c->height;
    c->depth_range[1] = 1.0f;
    set4(c->color, 1.0f, 1.0f, 1.0f, 1.0f);
    c->normal[2] = 1.0f;
    c->texcoord[3] = 1.0f;
    for (int i = 0; i < VERTEX_ATTRIBS; ++i) c->generic[i][3] = 1.0f;
    c->enables = E_DITHER;
    c->depth_func = GL_LESS;
    c->cull_face = GL_BACK;
    c->front_face = GL_CCW;
    c->shade_model = GL_SMOOTH;
    c->polygon_mode[0] = c->polygon_mode[1] = GL_FILL;
    c->depth_mask = 1;
    c->color_mask = 15;
    c->blend_src = GL_ONE;
    c->blend_dst = GL_ZERO;
    c->alpha_func = GL_ALWAYS;
    c->clear_depth = 1.0f;
    c->line_width = c->point_size = 1.0f;
    for (int i = 0; i < 8; ++i) {
        fgl_light *l = &c->lights[i];
        set4(l->ambient, 0.0f, 0.0f, 0.0f, 1.0f);
        float one = i == 0 ? 1.0f : 0.0f;
        set4(l->diffuse, one, one, one, 1.0f);
        set4(l->specular, one, one, one, 1.0f);
        set4(l->position, 0.0f, 0.0f, 1.0f, 0.0f);
        l->spot_dir[2] = -1.0f;
        l->spot_cutoff = 180.0f;
        l->att[0] = 1.0f;
    }
    set4(c->material.ambient, 0.2f, 0.2f, 0.2f, 1.0f);
    set4(c->material.diffuse, 0.8f, 0.8f, 0.8f, 1.0f);
    set4(c->material.specular, 0.0f, 0.0f, 0.0f, 1.0f);
    set4(c->material.emission, 0.0f, 0.0f, 0.0f, 1.0f);
    set4(c->light_model_ambient, 0.2f, 0.2f, 0.2f, 1.0f);
    c->color_material_face = GL_FRONT_AND_BACK;
    c->color_material_mode = GL_AMBIENT_AND_DIFFUSE;
    c->fog_mode = GL_EXP;
    c->fog_density = 1.0f;
    c->fog_end = 1.0f;
    c->env_mode = GL_MODULATE;
    c->unpack_alignment = c->pack_alignment = 4;
}

static void release(fgl_context *c) {
    if (c->lists) {
        fgl_free_lists();
        fnd_mem_free(c->lists);
    }
    if (c->textures) fnd_mem_free(c->textures);
    if (c->batch) fnd_mem_free(c->batch);
    c->lists = 0;
    c->textures = 0;
    c->batch = 0;
    if (c->has_fb) fnd_close(c->fb);
    c->has_fb = 0;
    fgl_free_objects();
    fnd_close(c->vpu); /* clears the VPU plane and restores the output GP */
    if (c->restore_console) (void)console_display(FND_CON_SET_DISPLAY, c->old_display, 0);
    c->restore_console = 0;
    c->open = 0;
}

fnd_status fndglInit(uint32_t flags) {
    fgl_context *c = CTX;
    if (c->open) return FND_E_BUSY;
    zero(c, sizeof *c);
    c->flags = flags;
    fnd_status st = fnd_file_open("/dev/vpu", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &c->vpu);
    if (st != FND_OK) return st;
    st = fnd_vpu_get_info(c->vpu, &c->info);
    uint32_t need = FND_VPU_CAPS_SHADERS | FND_VPU_CAPS_BLEND | FND_VPU_CAPS_VRAM_TEXTURES;
    if (st == FND_OK && ((c->info.caps & need) != need || c->info.heap_size < 0x40000u)) st = FND_E_UNSUPPORTED;
    if (st == FND_OK && (flags & FNDGL_HIGH)) st = fnd_vpu_set_resolution(c->vpu, 1);
    if (st == FND_OK && (flags & FNDGL_DOUBLE)) {
        st = fnd_vpu_set_double_buffer(c->vpu, 1);
        if (st == FND_E_NO_MEDIA) { /* 640x480 needs VRAM above 8 MiB for a second buffer */
            c->flags &= ~FNDGL_DOUBLE;
            st = FND_OK;
        }
    }
    if (st == FND_OK) {
        c->batch = fnd_mem_alloc(BATCH_VERTICES * FGL_STRIDE);
        c->textures = fnd_mem_alloc(MAX_TEXTURES * sizeof(fgl_texture));
        c->lists = fnd_mem_alloc(MAX_LISTS * sizeof(fgl_list));
        if (!c->batch || !c->textures || !c->lists) st = FND_E_NO_MEMORY;
    }
    if (st != FND_OK) {
        release(c);
        return st;
    }
    zero(c->textures, MAX_TEXTURES * sizeof(fgl_texture));
    zero(c->lists, MAX_LISTS * sizeof(fgl_list));
    c->open = 1;
    c->width = (flags & FNDGL_HIGH) ? 640u : 320u;
    c->height = (flags & FNDGL_HIGH) ? 480u : 240u;
    /* The vertex ring: a quarter of the heap, at most 1 MiB; textures use the rest. */
    c->heap_ring = c->info.heap_size / 4u;
    if (c->heap_ring > 0x100000u) c->heap_ring = 0x100000u;
    c->heap_ring &= ~3u;
    c->heap_ring -= 16u; /* a black texel for incomplete textures of GLSL samplers */
    c->dummy_texture = c->heap_ring;
    if (c->flags & FNDGL_DOUBLE)
        c->has_fb = fnd_file_open("/dev/fb0", FND_OPEN_READ, FND_MODE_DEFAULT, &c->fb) == FND_OK;
    if (!(flags & FNDGL_KEEP_CONSOLE))
        c->restore_console =
            console_display(FND_CON_GET_DISPLAY, 0, &c->old_display) == FND_OK &&
            console_display(FND_CON_SET_DISPLAY, (flags & FNDGL_HIGH) ? FND_CON_DISPLAY_8X16 : FND_CON_DISPLAY_40, 0) ==
                FND_OK;
    defaults(c);
    fgl_reset_vpu_state();
    static const uint32_t black = 0x000000FFu;
    (void)fnd_vpu_heap_write(c->vpu, c->dummy_texture, &black, 4u);
    fgl_exec_clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    fgl_submit();
    return FND_OK;
}

fnd_status fndglSwapBuffers(void) {
    fgl_context *c = CTX;
    if (!c->open) return FND_E_BAD_HANDLE;
    if (c->in_begin) {
        fgl_error(GL_INVALID_OPERATION);
        return FND_E_BAD_ARG;
    }
    fgl_change();
    fgl_submit();
    if (!(c->flags & FNDGL_DOUBLE)) return fnd_vpu_wait_idle(c->vpu, FND_FOREVER);
    if (c->has_fb) {
        /* Returns at once when a frame has passed since the last swap. */
        uint32_t now = c->vsync_last;
        if (fnd_fb_wait_vsync(c->fb, c->vsync_last, FND_FOREVER, &now) == FND_OK) c->vsync_last = now;
    }
    return fnd_vpu_flip(c->vpu, FND_FOREVER);
}

void fndglTerminate(void) {
    fgl_context *c = CTX;
    if (!c->open) return;
    if (!c->in_begin) fgl_change();
    fgl_wait_idle();
    release(c);
}

void fndglGetSize(GLint *width, GLint *height) {
    if (width) *width = (GLint)CTX->width;
    if (height) *height = (GLint)CTX->height;
}

GLuint fndglDeviceErrors(void) {
    fgl_context *c = CTX;
    if (!c->open) return 0;
    fgl_change();
    fgl_wait_idle();
    fnd_vpu_status s;
    uint32_t errors = FND_VPU_STATUS_COMMAND_ERROR | FND_VPU_STATUS_TARGET_ERROR | FND_VPU_STATUS_FIFO_OVERFLOW;
    if (fnd_vpu_get_status(c->vpu, errors, &s) != FND_OK) return 0;
    return s.status & errors;
}
