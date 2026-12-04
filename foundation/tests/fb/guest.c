/* Runs as an ordinary WAX app: fs transfers a kernel-backed CHANNEL. */
#include <foundation/fb.h>
#include <foundation/sys.h>

#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)
static uint8_t data[5000], got[5000], palette[768], saved_palette[768];

#define RW 64
#define RH 32
static uint8_t model[RW * RH], vram_row[RW], blit_pix[RW * RH];

static void model_apply(const fnd_fb_blit *b, const uint8_t *pix) {
    int back = b->kind == FND_FB_BLIT_COPY && (b->dy > b->sy || (b->dy == b->sy && b->dx > b->sx));
    for (int32_t r = 0; r < b->h; ++r) {
        int32_t y = back ? b->h - 1 - r : r;
        for (int32_t c = 0; c < b->w; ++c) {
            int32_t x = back ? b->w - 1 - c : c;
            uint8_t s = b->kind == FND_FB_BLIT_FILL ? (uint8_t)b->color
                      : b->kind == FND_FB_BLIT_DATA ? pix[y * b->w + x]
                      : model[(b->sy + y) * RW + b->sx + x];
            if ((b->flags & FND_FB_BLIT_KEY) && s == (uint8_t)b->key) continue;
            uint8_t *d = &model[(b->dy + y) * RW + b->dx + x];
            *d = b->rop == FND_FB_ROP_AND ? (uint8_t)(s & *d) : b->rop == FND_FB_ROP_OR ? (uint8_t)(s | *d)
               : b->rop == FND_FB_ROP_XOR ? (uint8_t)(s ^ *d) : s;
        }
    }
}

/* Runs the op on the device and in the model; the region must match afterwards. */
static void blit_check(fnd_handle h, uint32_t stride, fnd_fb_blit b, const uint8_t *pix, uint32_t flags,
                       uint32_t want_dma) {
    uint32_t dma = 9, n;
    b.flags |= flags;
    CHECK(fnd_fb_blit_op(h, &b, pix, &dma) == FND_OK);
    if (want_dma != 2) CHECK(dma == want_dma);
    model_apply(&b, pix);
    for (uint32_t y = 0; y < RH; ++y) {
        CHECK(fnd_fb_seek(h, y * stride) == FND_OK);
        CHECK(fnd_read(h, vram_row, RW, &n) == FND_OK && n == RW);
        for (uint32_t x = 0; x < RW; ++x) CHECK(vram_row[x] == model[y * RW + x]);
    }
}

static void blit_suite(fnd_handle h, uint32_t format, uint32_t flags) {
    uint32_t stride = format == FND_FB_INDEX8_640 ? 640u : 320u;
    uint32_t dma = flags & FND_FB_BLIT_NO_DMA ? 0u : 1u;
    CHECK(fnd_fb_set_format(h, format) == FND_OK);
    for (uint32_t i = 0; i < sizeof blit_pix; ++i) blit_pix[i] = (uint8_t)(i * 5u + 3u);
    fnd_fb_blit b = {FND_FB_BLIT_DATA, 0, FND_FB_ROP_COPY, 0, 0, 0, 0, RW, RH, 0, 0};
    for (uint32_t i = 0; i < sizeof model; ++i) model[i] = 0;
    /* Start from known contents (the bitmap outside RWxRH is not checked). */
    {
        fnd_fb_blit z = {FND_FB_BLIT_FILL, flags, FND_FB_ROP_COPY, 0, 0, 0, 0, RW, RH, 0, 0};
        CHECK(fnd_fb_blit_op(h, &z, 0, 0) == FND_OK);
    }
    blit_check(h, stride, b, blit_pix, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_DATA, 0, FND_FB_ROP_COPY, 0, 0, 3, 2, 17, 9, 0, 0};
    blit_check(h, stride, b, blit_pix + 100, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_DATA, 0, FND_FB_ROP_XOR, 0, 0, 20, 5, 13, 7, 0, 0};
    blit_check(h, stride, b, blit_pix + 7, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_DATA, FND_FB_BLIT_KEY, FND_FB_ROP_COPY, 0, 0x28, 40, 20, 11, 6, 0, 0};
    blit_check(h, stride, b, blit_pix, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_FILL, 0, FND_FB_ROP_OR, 0x41, 0, 10, 12, 20, 8, 0, 0};
    blit_check(h, stride, b, 0, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_FILL, 0, FND_FB_ROP_COPY, 0x5A, 0, 50, 24, 14, 8, 0, 0};
    blit_check(h, stride, b, 0, flags, dma);
    /* COPY: disjoint, then every overlap direction. */
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 40, 0, 16, 10, 2, 1};
    blit_check(h, stride, b, 0, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 5, 3, 30, 10, 2, 3}; /* dy == sy, right */
    blit_check(h, stride, b, 0, flags, 0);                                              /* CPU memmove order */
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 2, 3, 30, 10, 6, 3}; /* dy == sy, left */
    blit_check(h, stride, b, 0, flags, 0);
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 4, 9, 30, 20, 1, 2}; /* down and right */
    blit_check(h, stride, b, 0, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 1, 2, 30, 20, 5, 9}; /* up and left */
    blit_check(h, stride, b, 0, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, 0, FND_FB_ROP_COPY, 0, 0, 8, 12, 30, 12, 8, 4}; /* straight down */
    blit_check(h, stride, b, 0, flags, dma);
    b = (fnd_fb_blit){FND_FB_BLIT_COPY, FND_FB_BLIT_KEY, FND_FB_ROP_XOR, 0, 0x2F, 0, 20, 24, 10, 30, 2};
    blit_check(h, stride, b, 0, flags, dma);
}

static void blit_errors(fnd_handle h, uint32_t format) {
    uint32_t w = format == FND_FB_INDEX8_640 ? 640u : 320u, ht = format == FND_FB_INDEX8_640 ? 480u : 240u;
    fnd_fb_blit b = {FND_FB_BLIT_FILL, 0, 0, 1, 0, 0, 0, 4, 4, 0, 0};
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_OK);
    b.w = 0;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.w = 4; b.dx = (int32_t)w - 3;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.dx = (int32_t)w - 4; b.dy = (int32_t)ht - 4;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_OK); /* exactly the corner */
    b.dy = -1;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.dy = 0; b.kind = 3;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.kind = FND_FB_BLIT_FILL; b.rop = 4;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.rop = 0; b.flags = 4;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.flags = 0; b.kind = FND_FB_BLIT_COPY; b.sx = (int32_t)w - 3;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG);
    b.kind = FND_FB_BLIT_DATA; b.sx = 0;
    CHECK(fnd_fb_blit_op(h, &b, 0, 0) == FND_E_BAD_ARG); /* pixels missing */
    CHECK(fnd_call(h, FND_FB_BLIT, 0, &b, 20, 0, 0, 0) == FND_E_BAD_ARG); /* short descriptor */
}


int main(void) {
    fnd_init();
    fnd_handle h, second;
    fnd_fb_info info;
    uint32_t n;
    const char *arg = fnd_argc() > 1 ? fnd_argv(1) : "";
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_OK);
    if (arg[0] == 'l' || arg[0] == 'f') {
        uint8_t bad = 0xFF;
        CHECK(fnd_write(h, &bad, 1, &n) == FND_OK);
        CHECK(fnd_fb_clut_write(h, 0, 1, &data[0]) == FND_OK);
        if (arg[0] == 'f') *(volatile uint8_t *)0x10000000u = 0; /* U must fault */
        return 0; /* intentionally leave h open: proc_exit must restore it */
    }
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_READ, FND_MODE_DEFAULT, &second) == FND_E_BUSY);
    CHECK(fnd_fb_get_info(h, &info) == FND_OK && info.width == 320 && info.height == 240 &&
          info.stride == 320 && info.size == 76800 && info.format == FND_FB_INDEX8 && info.clut_entries == 256);
    CHECK(fnd_fb_clut_read(h, 0, 256, saved_palette) == FND_OK);
    for (uint32_t i = 0; i < sizeof palette; ++i) palette[i] = (uint8_t)(i * 13u);
    CHECK(fnd_fb_clut_write(h, 0, 256, palette) == FND_OK);
    CHECK(fnd_fb_clut_read(h, 0, 256, got) == FND_OK);
    for (uint32_t i = 0; i < sizeof palette; ++i) CHECK(got[i] == palette[i]);
    CHECK(fnd_fb_clut_write(h, 255, 2, palette) == FND_E_BAD_ARG);
    uint32_t args[4] = {0xFFFFFFFFu, 1, 0, 0};
    CHECK(fnd_call(h, FND_FB_CLUT_WRITE, args, palette, 3, 0, 0, 0) == FND_E_BAD_ARG);
    args[0] = 255;
    CHECK(fnd_call(h, FND_FB_CLUT_WRITE, args, palette, 2, 0, 0, 0) == FND_E_BAD_ARG);
    CHECK(fnd_call(h, FND_FB_CLUT_READ, args, 0, 0, got, 2, 0) == FND_E_LIMIT);
    CHECK(fnd_fb_set_format(h, 4) == FND_E_BAD_ARG);
    CHECK(fnd_call(h, 0xDEADu, 0, 0, 0, 0, 0, 0) == FND_E_UNSUPPORTED);

    /* Prove validation happens before hardware side effects, in VM and slots. */
    fnd_msg req = {FND_ST_WRITE, 0, 0, 0, 0, 0, 0x10000000u, 1}, rep = {0};
    CHECK(fnd_sys_ipc_call(h, &req, &rep) == FND_E_ACCESS);
    req = (fnd_msg){FND_FB_CLUT_READ, 0, 0, 1, 0, 0, 0, 0};
    rep.buf = 0x80000000u;
    rep.len = 3;
    CHECK(fnd_sys_ipc_call(h, &req, &rep) == FND_E_ACCESS);

    for (uint32_t format = 0; format < 4; ++format) {
        fnd_status st = fnd_fb_set_format(h, format);
        CHECK(st == FND_OK);
        uint32_t bpp = format == FND_FB_INDEX8_640 ? 1u : format + 1u;
        uint32_t w = format == FND_FB_INDEX8_640 ? 640u : 320u, ht = format == FND_FB_INDEX8_640 ? 480u : 240u;
        CHECK(fnd_fb_get_info(h, &info) == FND_OK && info.width == w && info.height == ht &&
              info.size == w * ht * bpp && info.stride == w * bpp && info.format == format);
        for (uint32_t i = 0; i < sizeof data; ++i) data[i] = (uint8_t)(i * 7 + format + 17);
        CHECK(fnd_fb_seek(h, 0x6000) == FND_OK);
        CHECK(fnd_write(h, data, sizeof data, &n) == FND_OK && n == sizeof data);
        CHECK(fnd_fb_seek(h, 0x6000) == FND_OK);
        CHECK(fnd_read(h, got, sizeof got, &n) == FND_OK && n == sizeof got);
        for (uint32_t i = 0; i < sizeof data; ++i) CHECK(got[i] == data[i]);
        CHECK(fnd_fb_seek(h, info.size - 1) == FND_OK);
        CHECK(fnd_write(h, data, 2, &n) == FND_E_NO_SPACE && n == 0);
        CHECK(fnd_write(h, data, 1, &n) == FND_OK && n == 1);
        CHECK(fnd_read(h, got, 1, &n) == FND_OK && n == 0);
        CHECK(fnd_fb_seek(h, info.size + 1) == FND_E_BAD_ARG);
        args[0] = FND_SEEK_END; args[1] = 0xFFFFFFFFu; args[2] = 0xFFFFFFFFu;
        CHECK(fnd_call(h, FND_ST_SEEK, args, 0, 0, 0, 0, &rep) == FND_OK && rep.a0 == 0 && rep.a1 == info.size - 1);
        CHECK(fnd_read(h, got, 2, &n) == FND_OK && n == 1 && got[0] == data[0]);
    }
    blit_suite(h, FND_FB_INDEX8_640, 0);
    blit_suite(h, FND_FB_INDEX8_640, FND_FB_BLIT_NO_DMA);
    blit_suite(h, FND_FB_INDEX8, 0);
    blit_suite(h, FND_FB_INDEX8, FND_FB_BLIT_NO_DMA);
    blit_errors(h, FND_FB_INDEX8);
    CHECK(fnd_fb_set_format(h, FND_FB_INDEX8_640) == FND_OK);
    blit_errors(h, FND_FB_INDEX8_640);
    CHECK(fnd_fb_set_format(h, FND_FB_RGB555) == FND_OK);
    {
        fnd_fb_blit u = {FND_FB_BLIT_FILL, 0, 0, 1, 0, 0, 0, 4, 4, 0, 0};
        CHECK(fnd_fb_blit_op(h, &u, 0, 0) == FND_E_UNSUPPORTED);
    }
    CHECK(fnd_fb_set_format(h, FND_FB_RGB888) == FND_OK);
    CHECK(fnd_fb_get_info(h, &info) == FND_OK);
    fnd_stat_t stat;
    CHECK(fnd_stream_stat(h, &stat) == FND_OK && stat.type == FND_TYPE_DEVICE &&
          stat.size_lo == info.size && (stat.flags & FND_STAT_SEEKABLE));
    CHECK(fnd_sync(h) == FND_OK);
    CHECK(fnd_call(h, FND_ST_TRUNCATE, 0, 0, 0, 0, 0, 0) == FND_E_UNSUPPORTED);
    int32_t dup = fnd_sys_handle_dup(h);
    CHECK(dup > 0 && fnd_close(h) == FND_OK);
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_WRITE, FND_MODE_DEFAULT, &second) == FND_E_BUSY);
    CHECK(fnd_fb_get_info((uint32_t)dup, &info) == FND_OK);
    CHECK(fnd_close((uint32_t)dup) == FND_OK);
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_READ, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_fb_clut_read(h, 0, 256, got) == FND_OK);
    for (uint32_t i = 0; i < sizeof saved_palette; ++i) CHECK(got[i] == saved_palette[i]);
    CHECK(fnd_write(h, data, 1, &n) == FND_E_ACCESS);
    CHECK(fnd_fb_clut_write(h, 0, 1, data) == FND_E_ACCESS);
    {
        fnd_fb_blit u = {FND_FB_BLIT_FILL, 0, 0, 1, 0, 0, 0, 4, 4, 0, 0};
        CHECK(fnd_fb_blit_op(h, &u, 0, 0) == FND_E_ACCESS);
    }
    CHECK(fnd_fb_set_format(h, 0) == FND_E_ACCESS);
    CHECK(fnd_call(h, FND_ST_TRUNCATE, 0, 0, 0, 0, 0, 0) == FND_E_ACCESS);
    CHECK(fnd_close(h) == FND_OK);
    /* A failed stream-handle allocation must release its temporary lease. */
    int32_t factory = fnd_sys_svc_lookup("dev.fb0");
    CHECK(factory > 0);
    uint32_t handles[64], count = 0;
    int32_t extra;
    while ((extra = fnd_sys_handle_dup((uint32_t)factory)) > 0) handles[count++] = (uint32_t)extra;
    CHECK(extra == FND_E_LIMIT);
    args[0] = FND_OPEN_WRITE;
    CHECK(fnd_call((uint32_t)factory, FND_DEV_OPEN, args, 0, 0, 0, 0, 0) == FND_E_LIMIT);
    for (uint32_t i = 0; i < count; ++i) CHECK(fnd_close(handles[i]) == FND_OK);
    CHECK(fnd_call((uint32_t)factory, FND_DEV_OPEN, args, 0, 0, 0, 0, &rep) == FND_OK);
    CHECK((rep.flags & FND_MSG_XFER_HANDLE) && fnd_close(rep.a3) == FND_OK);
    args[0] = FND_OPEN_EXEC;
    CHECK(fnd_call((uint32_t)factory, FND_DEV_OPEN, args, 0, 0, 0, 0, 0) == FND_E_BAD_ARG);
    CHECK(fnd_close((uint32_t)factory) == FND_OK);
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_read(h, got, 1, &n) == FND_E_ACCESS);
    CHECK(fnd_fb_clut_read(h, 0, 1, got) == FND_E_ACCESS);
    CHECK(fnd_close(h) == FND_OK);
    fnd_con_write("fb0 passed\n");
    return 0;
}
