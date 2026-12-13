/* The Foundation side of libgl (doc/spec_Foundation_gl.md): it opens
 * /dev/vpu and makes the GL context that <GL/gl.h> draws with. One context
 * per process; /dev/vpu admits one writer at a time. */
#ifndef FOUNDATION_GL_FNDGL_H
#define FOUNDATION_GL_FNDGL_H
#include <GL/gl.h>
#include <foundation/fnd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* fndglInit flags. */
#define FNDGL_HIGH 0x01u          /* 640x480 instead of 320x240 */
#define FNDGL_DOUBLE 0x02u        /* double buffering: fndglSwapBuffers flips (single when VRAM is short) */
#define FNDGL_KEEP_CONSOLE 0x04u  /* leave the console's display mode as it is */
#define FNDGL_DITHER 0x08u        /* RGB555 with Bayer dither instead of RGB888 output */

/* Opens /dev/vpu, sets the resolution and clears the screen to opaque black.
 * Unless FNDGL_KEEP_CONSOLE, the console switches to the display mode that
 * matches the resolution (40 columns, or 8x16 for FNDGL_HIGH) so the picture
 * fills the screen, and fndglTerminate switches it back. Errors: the
 * fnd_status of /dev/vpu (BUSY when another process draws), UNSUPPORTED when
 * the VPU has no shaders (v2), NO_MEMORY. */
fnd_status fndglInit(uint32_t flags);

/* Draws what is queued, then shows the frame: with FNDGL_DOUBLE it waits for
 * the next VSync (when /dev/fb0 can be opened for reading) and flips; without,
 * it waits until the VPU is idle. */
fnd_status fndglSwapBuffers(void);

/* Closes /dev/vpu (the VPU plane is cleared) and restores the console. */
void fndglTerminate(void);

/* The size of the drawing surface in pixels. */
void fndglGetSize(GLint *width, GLint *height);

/* The sticky error bits of the VPU STATUS (COMMAND_ERROR 0x08, TARGET_ERROR
 * 0x10, FIFO_OVERFLOW 0x20) since the last call, after waiting for idle. A
 * nonzero value is a libgl bug or a limit of the hardware being exceeded. */
GLuint fndglDeviceErrors(void);

#ifdef __cplusplus
}
#endif
#endif
