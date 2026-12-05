/* stb_image_resize2 from the copy gen_resize.py makes: its kernel tables are
 * filled at run time, so every exported function fills them first. */
#define stbir_resize_uint8_srgb stbir__fnd_uint8_srgb
#define stbir_resize_uint8_linear stbir__fnd_uint8_linear
#define stbir_resize_float_linear stbir__fnd_float_linear
#define stbir_resize stbir__fnd_resize
#define STBIR_NO_SIMD
#define STB_IMAGE_RESIZE_IMPLEMENTATION
/* The header includes itself: the sections must come from the copy too. */
#define STBIR__HEADER_FILENAME "stb_image_resize2_wal.h"
#include "stb_image_resize2_wal.h"
#include "stbir_fnd_tables.h"
#undef stbir_resize_uint8_srgb
#undef stbir_resize_uint8_linear
#undef stbir_resize_float_linear
#undef stbir_resize

unsigned char *stbir_resize_uint8_srgb(const unsigned char *in, int in_w, int in_h, stbir_int64 in_stride,
                                       unsigned char *out, int out_w, int out_h, stbir_int64 out_stride,
                                       stbir_pixel_layout layout) {
    stbir__fnd_tables();
    return stbir__fnd_uint8_srgb(in, in_w, in_h, in_stride, out, out_w, out_h, out_stride, layout);
}

unsigned char *stbir_resize_uint8_linear(const unsigned char *in, int in_w, int in_h, stbir_int64 in_stride,
                                         unsigned char *out, int out_w, int out_h, stbir_int64 out_stride,
                                         stbir_pixel_layout layout) {
    stbir__fnd_tables();
    return stbir__fnd_uint8_linear(in, in_w, in_h, in_stride, out, out_w, out_h, out_stride, layout);
}

float *stbir_resize_float_linear(const float *in, int in_w, int in_h, stbir_int64 in_stride, float *out,
                                 int out_w, int out_h, stbir_int64 out_stride, stbir_pixel_layout layout) {
    stbir__fnd_tables();
    return stbir__fnd_float_linear(in, in_w, in_h, in_stride, out, out_w, out_h, out_stride, layout);
}

void *stbir_resize(const void *in, int in_w, int in_h, stbir_int64 in_stride, void *out, int out_w, int out_h,
                   stbir_int64 out_stride, stbir_pixel_layout layout, stbir_datatype type, stbir_edge edge,
                   stbir_filter filter) {
    stbir__fnd_tables();
    return stbir__fnd_resize(in, in_w, in_h, in_stride, out, out_w, out_h, out_stride, layout, type, edge, filter);
}
