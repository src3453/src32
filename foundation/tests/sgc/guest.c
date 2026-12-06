#include <foundation/sgc.h>
#include <foundation/sys.h>
#include <foundation/fb.h>
#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)
static const uint8_t white[3] = {255, 255, 255};
int main(void) {
    fnd_init();
    fnd_handle fb, h, second;
    uint32_t done;
    fnd_sgc_status st;
    const char *arg = fnd_argc() > 1 ? fnd_argv(1) : "";
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_WRITE, FND_MODE_DEFAULT, &fb) == FND_OK);
    CHECK(fnd_fb_clut_write(fb, 1, 1, white) == FND_OK);
    CHECK(fnd_file_open("/dev/sgc", FND_OPEN_READ, FND_MODE_DEFAULT, &second) == FND_OK);
    CHECK(fnd_sgc_get_status(second, 0, &st) == FND_OK && st.id == 0x53474331u);
    CHECK(fnd_sgc_get_status(second, 1, &st) == FND_E_ACCESS);
    CHECK(fnd_sgc_reset(second) == FND_E_ACCESS);
    CHECK(fnd_close(second) == FND_OK);
    CHECK(fnd_file_open("/dev/sgc", 0, FND_MODE_DEFAULT, &second) < 0);
    CHECK(fnd_file_open("/dev/sgc", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_file_open("/dev/sgc", FND_OPEN_READ, FND_MODE_DEFAULT, &second) == FND_E_BUSY);
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && (st.control & 1) && st.output_gp == 1 &&
          st.fifo_used == 0 && st.fifo_free == FND_SGC_FIFO_WORDS);
    CHECK(fnd_sgc_set_output(h, 8) == FND_E_BAD_ARG);
    /* A partial word is rejected; nothing reaches the FIFO. */
    uint8_t odd[3] = {0, 0, 0};
    CHECK(fnd_call(h, FND_ST_WRITE, 0, odd, 3, 0, 0, 0) == FND_E_BAD_ARG);
    /* Commands run as soon as they are complete, so whole commands never pile up in the FIFO: more words than the
     * FIFO holds go in at once, with no WOULD_BLOCK. */
    uint32_t nops[FND_SGC_FIFO_WORDS + 8];
    for (uint32_t i = 0; i < FND_SGC_FIFO_WORDS + 8; ++i) nops[i] = FND_SGC_OP_NOP;
    CHECK(fnd_sgc_submit(h, nops, FND_SGC_FIFO_WORDS + 8, &done) == FND_OK && done == FND_SGC_FIFO_WORDS + 8);
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.fifo_used == 0 && st.fifo_free == FND_SGC_FIFO_WORDS &&
          !(st.status & FND_SGC_STATUS_FIFO_FULL));
    /* A partial command stays queued until the rest arrives; FIFO_CLEAR then drops it and records the error. */
    uint32_t partial[] = {FND_SGC_OP_RECT, 1, 2};
    CHECK(fnd_sgc_submit(h, partial, 3, &done) == FND_OK && done == 3);
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.fifo_used == 3);
    CHECK(fnd_sgc_fifo_clear(h) == FND_OK);
    CHECK(fnd_sgc_get_status(h, FND_SGC_STATUS_FIFO_ERROR, &st) == FND_OK && (st.status & FND_SGC_STATUS_FIFO_ERROR));
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.fifo_used == 0 && !(st.status & FND_SGC_STATUS_FIFO_ERROR));
    CHECK(fnd_sgc_get_status(h, 0x100, &st) == FND_E_BAD_ARG);
    /* Sprites: operations need WRITE and SPRITE_INIT first; entries and patterns are range-checked. */
    uint8_t entry[16] = {0, 50, 0, 60, 8, 8, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0};
    uint8_t pat[32];
    for (int i = 0; i < 32; ++i) pat[i] = 0x11;
    uint32_t pool = 0;
    CHECK(fnd_sgc_sat_write(h, 0, entry, 1) == FND_E_BAD_ARG); /* before SPRITE_INIT */
    CHECK(fnd_sgc_pattern_write(h, 0, pat, 32) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_sprite_init(h, 0, &pool) == FND_E_BAD_ARG && fnd_sgc_sprite_init(h, 257, &pool) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_sprite_init(h, 4, &pool) == FND_OK && pool == 0xDD000u);
    CHECK(fnd_sgc_pattern_write(h, 0, pat, 32) == FND_OK);
    CHECK(fnd_sgc_pattern_write(h, pool - 31u, pat, 32) == FND_E_BAD_ARG); /* one byte past the pool */
    CHECK(fnd_sgc_pattern_write(h, pool - 32u, pat, 32) == FND_OK);
    CHECK(fnd_sgc_sat_write(h, 4, entry, 1) == FND_E_BAD_ARG && fnd_sgc_sat_write(h, 3, entry, 2) == FND_E_BAD_ARG);
    {
        uint8_t bad[16];
        for (int i = 0; i < 16; ++i) bad[i] = entry[i];
        bad[9] = 0x20; /* offset 32 with 32 bytes is fine; 33 bytes of pattern past the pool is not */
        bad[6] = (uint8_t)((pool - 31u) >> 24); bad[7] = (uint8_t)((pool - 31u) >> 16);
        bad[8] = (uint8_t)((pool - 31u) >> 8); bad[9] = (uint8_t)(pool - 31u);
        CHECK(fnd_sgc_sat_write(h, 0, bad, 1) == FND_E_BAD_ARG);
        bad[14] = 0; /* a disabled entry is not range-checked */
        CHECK(fnd_sgc_sat_write(h, 0, bad, 1) == FND_OK);
    }
    CHECK(fnd_sgc_set_resolution(h, 2) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.status == 0);
    /* Double buffering: argument checks, then 'd' leaves the new rectangle hidden and 'f' shows it. */
    CHECK(fnd_sgc_flip(h, 0) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_set_double_buffer(h, 2) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_set_resolution(h, 1) == FND_OK);
    CHECK(fnd_sgc_set_double_buffer(h, 1) == FND_E_NO_MEDIA); /* second High plane needs more than 8 MiB */
    CHECK(fnd_sgc_set_resolution(h, 0) == FND_OK);
    CHECK(fnd_sgc_set_double_buffer(h, 1) == FND_OK);
    CHECK(fnd_sgc_flip(h, 10) == FND_OK);
    CHECK(fnd_sgc_flip(h, 10) == FND_OK);
    CHECK(fnd_sgc_set_double_buffer(h, 0) == FND_OK);
    CHECK(fnd_sgc_flip(h, 0) == FND_E_BAD_ARG);
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.status == 0);
    if (arg[0] == 'd' || arg[0] == 'f') {
        /* First frame: a rectangle at (20,30), flipped to the screen. Second: one at (60,30). */
        uint32_t one[] = {FND_SGC_OP_SET_COLOR | 1u, FND_SGC_OP_RECT, 20, 30, 30, 36};
        uint32_t two[] = {FND_SGC_OP_SET_COLOR | 1u, FND_SGC_OP_RECT, 60, 30, 70, 36};
        CHECK(fnd_sgc_set_double_buffer(h, 1) == FND_OK);
        CHECK(fnd_sgc_submit(h, one, 6, &done) == FND_OK && done == 6);
        CHECK(fnd_sgc_flip(h, 60) == FND_OK); /* parks until a VDP frame drains the FIFO */
        CHECK(fnd_sgc_submit(h, two, 6, &done) == FND_OK && done == 6);
        fnd_sys_sleep(5);
        if (arg[0] == 'f') CHECK(fnd_sgc_flip(h, 60) == FND_OK);
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 'p' || arg[0] == 'q') {
        /* A window-pool surface (40x20 at stride 48) is copied to fb0 at (100,100) with FB_BLIT POOL; 'q' forces the CPU path. */
        uint32_t pool = FND_SGC_TARGET_POOL + 16u;
        CHECK(fnd_fb_set_format(fb, FND_FB_INDEX8_640) == FND_OK);
        CHECK(fnd_sgc_set_format(h, 1) == FND_OK);
        CHECK(fnd_sgc_set_target(h, pool, 40, 20, 48) == FND_OK);
        uint32_t cmd[] = {FND_SGC_OP_SET_COLOR | 1u, FND_SGC_OP_RECT, 0, 0, 40, 20,
                          FND_SGC_OP_SET_COLOR | 0u, FND_SGC_OP_RECT, 10, 5, 20, 10};
        CHECK(fnd_sgc_submit(h, cmd, 12, &done) == FND_OK && done == 12);
        fnd_fb_blit bad = {FND_FB_BLIT_POOL, 0, FND_FB_ROP_COPY, FND_SGC_TARGET_POOL - 4u, 0, 100, 100, 40, 20, 48, 0};
        CHECK(fnd_fb_blit_op(fb, &bad, 0, 0) == FND_E_BAD_ARG); /* below the pool */
        bad.color = pool; bad.sx = 39;
        CHECK(fnd_fb_blit_op(fb, &bad, 0, 0) == FND_E_BAD_ARG); /* stride below width */
        bad.sx = 48; bad.color = FND_SGC_TARGET_POOL_END - 40u;
        CHECK(fnd_fb_blit_op(fb, &bad, 0, 0) == FND_E_BAD_ARG); /* rows leave the pool */
        fnd_fb_blit blit = {FND_FB_BLIT_POOL, arg[0] == 'q' ? FND_FB_BLIT_NO_DMA : 0u, FND_FB_ROP_COPY, pool, 0,
                            100, 100, 40, 20, 48, 0};
        uint32_t dma = 9;
        CHECK(fnd_fb_blit_op(fb, &blit, 0, &dma) == FND_OK && dma == (arg[0] == 'q' ? 0u : 1u));
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 'i') {
        /* INDEX8: argument checks, then a rectangle drawn with CLUT index 1 reaches the screen. */
        CHECK(fnd_sgc_set_format(h, 2) == FND_E_BAD_ARG);
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL, 40, 20, 64) == FND_E_BAD_ARG); /* RGBA8888 */
        CHECK(fnd_sgc_set_format(h, 1) == FND_OK);
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL - 4u, 40, 20, 64) == FND_E_BAD_ARG);
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL + 1u, 40, 20, 64) == FND_E_BAD_ARG);
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL, 0, 20, 64) == FND_E_BAD_ARG);
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL, 64, 20, 40) == FND_E_BAD_ARG); /* stride < width */
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL_END - 64u, 64, 2, 0) == FND_E_BAD_ARG); /* past the pool */
        CHECK(fnd_sgc_set_target(h, FND_SGC_TARGET_POOL, 40, 20, 64) == FND_OK);
        CHECK(fnd_sgc_set_clip(h, 0, 0, 40, 20) == FND_OK);
        CHECK(fnd_sgc_set_target(h, 0xFFFFFFFFu, 0, 0, 0) == FND_OK);
        uint32_t cmd[] = {FND_SGC_OP_SET_COLOR | 1u, FND_SGC_OP_RECT, 20, 30, 30, 36};
        CHECK(fnd_sgc_submit(h, cmd, 6, &done) == FND_OK && done == 6);
        fnd_sys_sleep(5);
        CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.fifo_used == 0 && !(st.status & 0x16));
        if (arg[1] == 'c') return 0; /* checks only */
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 's' || arg[0] == 'h') {
        if (arg[0] == 'h') {
            CHECK(fnd_sgc_set_resolution(h, 1) == FND_OK);
            entry[12] = entry[13] = 2; /* scale 2 */
            entry[1] = 100; entry[3] = 120;
        }
        CHECK(fnd_sgc_sat_write(h, 0, entry, 1) == FND_OK);
        for (;;) fnd_sys_sleep(10);
    }
    /* Black backdrop, then a white 10x6 rectangle at (20,30) (color 1 = white CLUT entry). */
    uint32_t cmds[] = {FND_SGC_OP_SET_COLOR, FND_SGC_OP_SCREEN_FILL, FND_SGC_OP_SET_COLOR | 1u,
                       FND_SGC_OP_RECT, 20, 30, 30, 36};
    CHECK(fnd_sgc_submit(h, cmds, 8, &done) == FND_OK && done == 8);
    if (arg[0] == 'l') { /* leak: exit while open and with commands pending */
        for (;;) fnd_sys_sleep(10);
    }
    if (arg[0] == 'x') return 0; /* exit with the stream open */
    fnd_sys_sleep(5); /* let the next VDP frame consume the FIFO */
    CHECK(fnd_sgc_get_status(h, 0, &st) == FND_OK && st.fifo_used == 0 && !(st.status & 0x16));
    CHECK(fnd_close(h) == FND_OK);
    CHECK(fnd_close(fb) == FND_OK);
    fnd_con_write("sgc passed\n");
    return 0;
}
