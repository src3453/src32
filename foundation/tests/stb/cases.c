/* The same calls on the host (upstream stb, host libm) and in Foundation
 * (libstb). Each result is passed to emit as endian-neutral bytes; the guest
 * compares it with what the host produced. */

#define EXACT 0
#define NEAR_BYTES 1 /* each byte within 1 */
#define NEAR_S16 2   /* each big-endian int16 within 4 */

void emit(const char *name, const void *data, uint32_t length, int kind);

static uint8_t scratch[8192];
static uint32_t used;

static void put32(int32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        scratch[used++] = (uint8_t)((uint32_t)value >> shift);
}
static void put16(int value) {
    scratch[used++] = (uint8_t)(value >> 8);
    scratch[used++] = (uint8_t)value;
}
static void flush(const char *name, int kind) {
    emit(name, scratch, used, kind);
    used = 0;
}
static int milli(float value) { return (int)(value * 1000.0f + (value < 0 ? -0.5f : 0.5f)); }

#define W 8
#define H 6
static uint8_t picture[W * H * 7];

static void fill_picture(void) {
    for (int i = 0; i < W * H * 7; ++i)
        picture[i] = (uint8_t)(i * 37 + (i / 24) * 11);
}

static void emit_image(const char *name, const uint8_t *file, int length, int kind) {
    int w = 0, h = 0, comp = 0;
    uint8_t *pixels = stbi_load_from_memory(file, length, &w, &h, &comp, 0);
    put32(length);
    put32(w);
    put32(h);
    put32(comp);
    flush(name, EXACT);
    if (pixels) {
        emit(name, pixels, (uint32_t)(w * h * comp), kind);
        stbi_image_free(pixels);
    }
}

static void images(void) {
    int length = 0, w, h, comp;
    unsigned char *file = stbi_write_png_to_mem(picture, W * 3, W, H, 3, &length);
    emit("png file", file, (uint32_t)length, EXACT);
    emit_image("png", file, length, EXACT);
    uint16_t *wide = stbi_load_16_from_memory(file, length, &w, &h, &comp, 0);
    for (int i = 0; i < 24; ++i)
        put16(wide[i]);
    flush("png 16", EXACT);
    stbi_image_free(wide);
    put32(stbi_info_from_memory(file, length, &w, &h, &comp));
    stbi_info_res info = stbi_info2_from_memory(file, length);
    put32(info.is_hdr);
    put32(info.is_iphone_png);
    put32(w * 1000 + h * 10 + comp);
    flush("png info", EXACT);
    cpt_stb_free(file);

    file = cpt_stbi_write_bmp_to_mem(W, H, 3, picture, &length);
    emit_image("bmp", file, length, EXACT);
    cpt_stb_free(file);
    file = cpt_stbi_write_tga_to_mem(W, H, 4, picture, &length);
    emit_image("tga", file, length, EXACT);
    cpt_stb_free(file);
    file = cpt_stbi_write_jpg_to_mem(W, H, 3, picture, 90, &length);
    emit_image("jpg", file, length, NEAR_BYTES);
    cpt_stb_free(file);

    static float hdr[16 * 2 * 3];
    for (int i = 0; i < 16 * 2 * 3; ++i)
        hdr[i] = (float)(i % 17) / 8.0f;
    file = cpt_stbi_write_hdr_to_mem(16, 2, 3, hdr, &length);
    put32(stbi_is_hdr_from_memory(file, length));
    float *back = stbi_loadf_from_memory(file, length, &w, &h, &comp, 0);
    put32(w * 100 + h * 10 + comp);
    for (int i = 0; i < 24; ++i)
        put32(milli(back[i]));
    flush("hdr", EXACT);
    stbi_image_free(back);
    stbi_hdr_to_ldr_gamma(2.0f);
    uint8_t *ldr = stbi_load_from_memory(file, length, &w, &h, &comp, 0);
    emit("hdr to ldr", ldr, 48, NEAR_BYTES);
    stbi_image_free(ldr);
    cpt_stb_free(file);

    file = stbi_zlib_compress(picture, 300, &length, 8);
    emit("deflate", file, (uint32_t)length, EXACT);
    int plain = 0;
    char *back_bytes = stbi_zlib_decode_malloc((const char *)file, length, &plain);
    emit("inflate", back_bytes, (uint32_t)plain, EXACT);
    cpt_stb_free(back_bytes);
    cpt_stb_free(file);
}

static void resize(void) {
    static const stbir_pixel_layout layouts[] = {STBIR_1CHANNEL, STBIR_2CHANNEL, STBIR_RGB, STBIR_4CHANNEL,
                                                 STBIR_RGBA, STBIR_BGRA, STBIR_RA};
    static const int channels[] = {1, 2, 3, 4, 4, 4, 2};
    static uint8_t out[16 * 12 * 4];
    for (int i = 0; i < 7; ++i) {
        stbir_resize_uint8_srgb(picture, W, H, 0, out, 5, 4, 0, layouts[i]);
        emit("resize down", out, (uint32_t)(5 * 4 * channels[i]), NEAR_BYTES);
        stbir_resize_uint8_linear(picture, W, H, 0, out, 13, 11, 0, layouts[i]);
        emit("resize up", out, (uint32_t)(13 * 11 * channels[i]), NEAR_BYTES);
    }
    for (int filter = STBIR_FILTER_BOX; filter < STBIR_FILTER_OTHER; ++filter) {
        stbir_resize(picture, W, H, 0, out, 11, 3, 0, STBIR_RGB, STBIR_TYPE_UINT8, (stbir_edge)(filter % 4),
                     (stbir_filter)filter);
        emit("resize filter", out, 11 * 3 * 3, NEAR_BYTES);
    }
    static float in[4 * 4], big[8 * 8];
    for (int i = 0; i < 16; ++i)
        in[i] = (float)i / 15.0f;
    stbir_resize_float_linear(in, 4, 4, 0, big, 8, 8, 0, STBIR_1CHANNEL);
    for (int i = 0; i < 64; ++i)
        put32((int)(big[i] * 100.0f + 0.5f));
    flush("resize float", EXACT);
}

static void packing(void) {
    static stbrp_context context;
    static stbrp_node nodes[64];
    stbrp_rect rects[8];
    for (int i = 0; i < 8; ++i) {
        rects[i].id = i;
        rects[i].w = 7 + i * 3;
        rects[i].h = 20 - i * 2;
    }
    stbrp_init_target(&context, 64, 48, nodes, 64);
    put32(stbrp_pack_rects(&context, rects, 8));
    for (int i = 0; i < 8; ++i) {
        put32(rects[i].was_packed);
        put32(rects[i].was_packed ? rects[i].x * 1000 + rects[i].y : 0);
    }
    flush("rect pack", EXACT);
}

static void font(void) {
    stbtt_fontinfo info;
    put32(stbtt_GetNumberOfFonts(font_data));
    put32(stbtt_InitFont(&info, font_data, stbtt_GetFontOffsetForIndex(font_data, 0)));
    float scale = stbtt_ScaleForPixelHeight(&info, 24.0f);
    int ascent, descent, gap, advance, bearing, x0, y0, x1, y1;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    stbtt_GetCodepointHMetrics(&info, 'A', &advance, &bearing);
    stbtt_GetCodepointBitmapBox(&info, 'A', scale, scale, &x0, &y0, &x1, &y1);
    int32_t values[] = {milli(scale * 100.0f), ascent, descent, gap, advance, bearing, x0, y0, x1, y1,
                        stbtt_FindGlyphIndex(&info, 'A')};
    for (int i = 0; i < 11; ++i)
        put32(values[i]);
    flush("font metrics", EXACT);

    int w, h, xo, yo;
    unsigned char *bitmap = stbtt_GetCodepointBitmap(&info, scale, scale, 'A', &w, &h, &xo, &yo);
    put32(w * 1000 + h);
    flush("glyph size", EXACT);
    emit("glyph", bitmap, (uint32_t)(w * h), NEAR_BYTES);
    stbtt_FreeBitmap(bitmap, 0);
    bitmap = stbtt_GetCodepointSDF(&info, scale, 'A', 2, 128, 40.0f, &w, &h, &xo, &yo);
    put32(w * 1000 + h);
    flush("sdf size", EXACT);
    emit("sdf", bitmap, (uint32_t)(w * h), NEAR_BYTES);
    stbtt_FreeSDF(bitmap, 0);

    static unsigned char atlas[64 * 64];
    static stbtt_bakedchar baked[2];
    put32(stbtt_BakeFontBitmap(font_data, 0, 20.0f, atlas, 64, 64, 'A', 1, baked));
    float x = 0, y = 20;
    stbtt_aligned_quad quad;
    stbtt_GetBakedQuad(baked, 64, 64, 0, &x, &y, &quad, 1);
    put32(milli(x));
    put32(milli(quad.s1));
    flush("baked", EXACT);
    emit("baked atlas", atlas, 64 * 32, NEAR_BYTES);

    static stbtt_pack_context pack;
    static stbtt_packedchar packed[2];
    put32(stbtt_PackBegin(&pack, atlas, 64, 64, 0, 1, 0));
    stbtt_PackSetOversampling(&pack, 2, 2);
    put32(stbtt_PackFontRange(&pack, font_data, 0, 16.0f, 'A', 1, packed));
    stbtt_PackEnd(&pack);
    put32(milli(packed[0].xadvance));
    put32(packed[0].x1 * 1000 + packed[0].y1);
    flush("packed", EXACT);
    emit("packed atlas", atlas, 64 * 32, NEAR_BYTES);
}

static void text_and_noise(void) {
    char text[200];
    stbsp_set_separators('\'', '.');
    int length = stbsp_snprintf(text, sizeof text, "%d|%08.3f|%-6s|%x|%'d|%.10g|%$.2f|%lld|%c", -42, 3.14159,
                                "ab", 0xBEEF, 1234567, 1.0 / 3.0, 2500000.0, -1234567890123LL, 'z');
    emit("sprintf", text, (uint32_t)length, EXACT);

    float dx, dy, dz;
    put32(milli(stb_perlin_noise3(0.3f, 1.7f, -2.2f, 0, 0, 0) * 100.0f));
    put32(milli(stb_perlin_noise3_seed(0.3f, 1.7f, -2.2f, 0, 0, 0, 5) * 100.0f));
    put32(milli(stb_perlin_noise3_wrap_nonpow2(2.5f, 1.5f, 0.5f, 3, 5, 7, 9) * 100.0f));
    put32(milli(stb_perlin_ridge_noise3(0.4f, 0.5f, 0.6f, 2.0f, 0.5f, 1.0f, 3) * 100.0f));
    put32(milli(stb_perlin_fbm_noise3(0.4f, 0.5f, 0.6f, 2.0f, 0.5f, 3) * 100.0f));
    put32(milli(stb_perlin_turbulence_noise3(0.4f, 0.5f, 0.6f, 2.0f, 0.5f, 3) * 100.0f));
    put32(milli(stb_perlin_noise3_derivatives(0.3f, 0.6f, 0.9f, 0, 0, 0, 0, &dx, &dy, &dz) * 100.0f));
    put32(milli(dx + dy + dz));
    flush("perlin", EXACT);

    static char hello[] = "Hi libstb";
    static char vertices[4096];
    unsigned char color[4] = {255, 0, 0, 255};
    stb_easy_font_spacing(0.5f);
    put32(stb_easy_font_width(hello));
    put32(stb_easy_font_height(hello));
    put32(stb_easy_font_print(1.0f, 2.0f, hello, color, vertices, sizeof vertices));
    flush("easy font", EXACT);

    static uint8_t block[64], compressed[16];
    for (int i = 0; i < 64; ++i)
        block[i] = (uint8_t)(i * 5);
    stb_compress_dxt_block(compressed, block, 1, STB_DXT_NORMAL);
    emit("dxt5", compressed, 16, EXACT);
    stb_compress_bc5_block(compressed, block);
    emit("bc5", compressed, 16, EXACT);
}

static void emit_samples(const char *name, const short *samples, int count) {
    for (int i = 0; i < count; ++i)
        put16(samples[i]);
    flush(name, NEAR_S16);
}

static void vorbis(void) {
    int channels = 0, rate = 0, error = 0;
    short *decoded = 0;
    int count = stb_vorbis_decode_memory(ogg_data, (int)sizeof ogg_data, &channels, &rate, &decoded);
    put32(count);
    put32(channels);
    put32(rate);
    flush("vorbis decode", EXACT);
    emit_samples("vorbis samples", decoded, count < 800 ? count : 800);
    cpt_stb_free(decoded);

    /* With a work buffer, so that nothing comes from the heap or alloca. */
    static char work[256 * 1024];
    stb_vorbis_alloc alloc = {work, sizeof work};
    stb_vorbis *v = stb_vorbis_open_memory(ogg_data, (int)sizeof ogg_data, &error, &alloc);
    put32(v != 0);
    put32(error);
    stb_vorbis_info info = stb_vorbis_get_info(v);
    put32((int)info.sample_rate);
    put32(info.channels);
    put32(info.max_frame_size);
    put32((int)stb_vorbis_stream_length_in_samples(v));
    put32(milli(stb_vorbis_stream_length_in_seconds(v)));
    stb_vorbis_comment comment = stb_vorbis_get_comment(v);
    put32(comment.comment_list_length);
    put32(stb_vorbis_seek(v, 300));
    flush("vorbis open", EXACT);
    short samples[100];
    int got = stb_vorbis_get_samples_short_interleaved(v, 1, samples, 100);
    put32(got);
    flush("vorbis count", EXACT);
    emit_samples("vorbis seek", samples, got);
    stb_vorbis_close(v);
}

static void run_cases(void) {
    fill_picture();
    images();
    resize();
    packing();
    font();
    text_and_noise();
    vorbis();
}
