#ifndef FOUNDATION_LIBSTB_H
#define FOUNDATION_LIBSTB_H
/* libstb: the stb libraries as the Foundation WAL "stb" 1.0 (/lib/stb.1.wal).
 *
 *   driver.py app.c -I foundation/include --wax3 \
 *       --import-wal root/lib/fnd.1.wal --import-wal root/lib/stb.1.wal ...
 *
 * A program without a libc also adds -I foundation/include/stb-nolibc.
 *
 * Include this header instead of the stb headers, and never define a
 * *_IMPLEMENTATION macro. Names and signatures are the upstream ones
 * (doc/spec_Foundation_API.md "libstb"), with these differences:
 *
 * - No stdio and no callbacks (a function pointer cannot cross a WAL): read
 *   files with fnd and use the *_from_memory / *_to_mem functions. The image
 *   writers are cpt_stbi_write_{bmp,tga,jpg,hdr}_to_mem.
 * - Memory the library returns comes from the fnd heap, with its own header:
 *   release it with stbi_image_free, stbtt_FreeBitmap or cpt_stb_free (never
 *   fnd_mem_free). Memory the caller hands to be freed or grown by the
 *   library must come from cpt_stb_malloc.
 * - The allocator macros (STBI_MALLOC and the others) cannot be replaced. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifndef STBI_NO_STDIO
#define STBI_NO_STDIO
#endif
#ifndef STBI_WRITE_NO_STDIO
#define STBI_WRITE_NO_STDIO
#endif
#ifndef STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_STDIO
#endif
#define STB_VORBIS_HEADER_ONLY

#include "../../lib/stb/vendor/stb_image.h"
#include "../../lib/stb/vendor/stb_image_write.h"
#include "../../lib/stb/vendor/stb_rect_pack.h"
#include "../../lib/stb/vendor/stb_truetype.h"
#include "../../lib/stb/vendor/stb_image_resize2.h"
#include "../../lib/stb/vendor/stb_sprintf.h"
#include "../../lib/stb/vendor/stb_perlin.h"
#include "../../lib/stb/vendor/stb_dxt.h"
#include "../../lib/stb/vendor/stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

/* The functions with float or char arguments, and the float or struct results. */
#include <foundation/libstb_abi.h>

/* The PNG writer, deflate and the heap. Free the results with cpt_stb_free. */
unsigned char *stbi_write_png_to_mem(const unsigned char *pixels, ptrdiff_t stride_bytes, int w, int h, int comp,
                                     int *out_len);
unsigned char *stbi_zlib_compress(unsigned char *data, int data_len, int *out_len, int quality);
unsigned char *cpt_stbi_write_bmp_to_mem(int w, int h, int comp, const void *data, int *out_len);
unsigned char *cpt_stbi_write_tga_to_mem(int w, int h, int comp, const void *data, int *out_len);
unsigned char *cpt_stbi_write_jpg_to_mem(int w, int h, int comp, const void *data, int quality, int *out_len);
unsigned char *cpt_stbi_write_hdr_to_mem(int w, int h, int comp, const float *data, int *out_len);
void *cpt_stb_malloc(uint32_t size);
void cpt_stb_free(void *ptr);

/* Variadic calls cannot cross a WAL: these pass the va_list. */
__attribute__((unused)) static int cpt_inline_stbsp_snprintf(char *buf, int count, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int length = stbsp_vsnprintf(buf, count, format, args);
    va_end(args);
    return length;
}
__attribute__((unused)) static int cpt_inline_stbsp_sprintf(char *buf, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int length = stbsp_vsprintf(buf, format, args);
    va_end(args);
    return length;
}
#define stbsp_snprintf cpt_inline_stbsp_snprintf
#define stbsp_sprintf cpt_inline_stbsp_sprintf

#endif
