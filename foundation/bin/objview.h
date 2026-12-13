/* What objview.c and objview_pbr.c share. */
#ifndef OBJVIEW_H
#define OBJVIEW_H
#include <foundation/libobj.h>

#define TEXTURE_LIMIT 256 /* larger images are scaled down */
#define PI 3.14159265f

typedef cpt_obj_vec3 vec3;

float inverse_sqrt(float x);
float sine(float a);
float cosine(float a);
vec3 sub(vec3 a, vec3 b);
vec3 cross(vec3 a, vec3 b);
vec3 normalized(vec3 a);

/* Remembers the first file that was skipped; reported after the view. */
void warn(const char *path, fnd_status status);

/* Decodes an image to RGBA8 in a fnd heap block. width/height 0 keeps the
 * image's size, scaled down to limit; otherwise it is resampled to them. */
fnd_status load_image(const char *path, int width, int height, int limit, uint8_t **out, int *out_width,
                      int *out_height);

typedef struct {
    float yaw, pitch, distance;
    int spin, flat, dirty, quit;
} view_state;

/* Applies the keys typed and held since the last call. */
fnd_status view_input(view_state *view);

/* Shows the model with libgl until q or Esc. positions replaces
 * obj->positions; *failed names what an error is about. UNSUPPORTED or
 * NO_MEMORY before the first frame: the caller can still use /dev/vpu. */
fnd_status objview_pbr(const cpt_obj *obj, const vec3 *positions, int smooth, int spin, uint32_t high,
                       int *shown, const char **failed);

#endif
