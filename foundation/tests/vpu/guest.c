#include <foundation/vpu.h>
#include <foundation/sys.h>
#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)

int main(void) {
    fnd_init();
    fnd_handle h, second;
    fnd_vpu_status st;
    uint32_t done = 0;
    const char *arg = fnd_argc() > 1 ? fnd_argv(1) : "";

    /* A READ stream inspects STATUS and cannot change the device. */
    CHECK(fnd_file_open("/dev/vpu", FND_OPEN_READ, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && st.fifo_capacity == 4096u);
    CHECK(fnd_vpu_set_output(h, 7) == FND_E_ACCESS);
    CHECK(fnd_vpu_reset(h) == FND_E_ACCESS);
    CHECK(fnd_vpu_set_resolution(h, 0) == FND_E_ACCESS);
    CHECK(fnd_file_open("/dev/vpu", FND_OPEN_WRITE, FND_MODE_DEFAULT, &second) == FND_E_BUSY);
    CHECK(fnd_close(h) == FND_OK);

    CHECK(fnd_file_open("/dev/vpu", 0, FND_MODE_DEFAULT, &h) < 0);
    CHECK(fnd_file_open("/dev/vpu", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &h) == FND_OK);
    CHECK(fnd_file_open("/dev/vpu", FND_OPEN_READ, FND_MODE_DEFAULT, &second) == FND_E_BUSY);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && st.status == 0 && st.fifo_level == 0);
    CHECK(fnd_vpu_get_status(h, FND_VPU_STATUS_BUSY, &st) == FND_E_BAD_ARG);
    CHECK(fnd_vpu_get_status(h, FND_VPU_STATUS_COMMAND_ERROR, &st) == FND_OK);
    CHECK(fnd_vpu_set_output(h, 8) == FND_E_BAD_ARG);
    CHECK(fnd_vpu_set_output(h, 7) == FND_OK);
    CHECK(fnd_vpu_set_resolution(h, 2) == FND_E_BAD_ARG);
    CHECK(fnd_vpu_set_resolution(h, 1) == FND_OK);
    CHECK(fnd_vpu_set_resolution(h, 0) == FND_OK);
    CHECK(fnd_vpu_wait_idle(h, 0) == FND_OK);

    /* 32-bit words only; the driver filters commands whose payload contains an address. */
    uint8_t odd[3] = {0, 0, 0};
    fnd_msg rep;
    CHECK(fnd_call(h, FND_ST_WRITE, 0, odd, 3, 0, 0, 0) == FND_E_BAD_ARG);
    uint32_t target[] = {FND_VPU_OP_SET_TARGET | 6u, 0x300000u, 0x34B000u, 320u, 240u, 1280u, 1280u};
    CHECK(fnd_call(h, FND_ST_WRITE, 0, target, sizeof target, 0, 0, &rep) == FND_E_BAD_ARG && rep.a0 == 0);
    uint32_t mixed[] = {FND_VPU_OP_CLEAR | 3u, 3u, 0xFF000000u, 0u, FND_VPU_OP_SET_TARGET | 6u, 0, 0, 0, 0, 0, 0};
    CHECK(fnd_call(h, FND_ST_WRITE, 0, mixed, sizeof mixed, 0, 0, &rep) == FND_E_BAD_ARG && rep.a0 == 16u);
    uint32_t unknown[] = {0x13000000u};
    CHECK(fnd_call(h, FND_ST_WRITE, 0, unknown, sizeof unknown, 0, 0, &rep) == FND_E_BAD_ARG && rep.a0 == 0);
    uint32_t bad_state[] = {FND_VPU_OP_SET_STATE | 1u, 0u};
    CHECK(fnd_call(h, FND_ST_WRITE, 0, bad_state, sizeof bad_state, 0, 0, &rep) == FND_E_BAD_ARG && rep.a0 == 0);
    uint32_t nop[] = {FND_VPU_OP_NOP | 3u, 1u, 2u, 3u, FND_VPU_OP_END};
    CHECK(fnd_vpu_submit(h, nop, 5, &done) == FND_OK && done == 5);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && !(st.status & 0x38u));

    /* VPU_WRITE_PART: a 64x48 TEXTURE_UPLOAD (1540 words) in several calls. */
    static uint32_t upload[4u + 64u * 48u / 2u];
    uint32_t count = sizeof upload / 4u;
    upload[0] = FND_VPU_OP_TEXTURE_UPLOAD | (count - 1u);
    upload[1] = 1u;
    upload[2] = 64u;
    upload[3] = 48u;
    CHECK(fnd_call(h, FND_VPU_WRITE_PART, 0, nop, 4, 0, 0, &rep) == FND_E_BAD_ARG);
    CHECK(fnd_call(h, FND_VPU_WRITE_PART, 0, upload, 400, 0, 0, &rep) == FND_OK);
    CHECK(rep.a0 == 400u && rep.a1 == count - 100u);
    CHECK(fnd_call(h, FND_ST_WRITE, 0, nop, 4, 0, 0, &rep) == FND_E_BUSY);
    CHECK(fnd_vpu_set_resolution(h, 0) == FND_E_BUSY);
    CHECK(fnd_vpu_reset(h) == FND_OK); /* drops the half-sent command */
    CHECK(fnd_vpu_submit(h, nop, 5, &done) == FND_OK && done == 5);
    CHECK(fnd_vpu_upload(h, upload, count) == FND_OK);
    CHECK(fnd_vpu_submit(h, nop, 5, &done) == FND_OK && done == 5);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && !(st.status & 0x38u));

    /* A flat triangle covering the top-left corner: (0,0) (319,0) (0,239), red. */
    uint32_t tri[] = {FND_VPU_OP_DRAW_FLAT_TRIANGLE | 11u,
                      0u, 0u, 0u, 319u, 0u, 0u, 0u, 239u, 0u, 0x00FF0000u, 255u};
    CHECK(fnd_vpu_submit(h, tri, 12, &done) == FND_OK && done == 12);
    CHECK(fnd_vpu_wait_idle(h, 10) == FND_OK);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && !(st.status & 0x38u));

    /* Double buffering: the triangle stays on screen while the hidden buffer is drawn. */
    CHECK(fnd_vpu_flip(h, 0) == FND_E_BAD_ARG); /* not enabled */
    CHECK(fnd_vpu_set_double_buffer(h, 2) == FND_E_BAD_ARG);
    if (arg[0] == 'd' || arg[0] == 'f') {
        /* A rectangle-like blue triangle over (0,0) (100,0) (0,100). */
        uint32_t blue[] = {FND_VPU_OP_DRAW_FLAT_TRIANGLE | 11u,
                           0u, 0u, 0u, 100u, 0u, 0u, 0u, 100u, 0u, 0x000000FFu, 255u};
        CHECK(fnd_vpu_set_double_buffer(h, 1) == FND_OK);
        CHECK(fnd_vpu_submit(h, blue, 12, &done) == FND_OK && done == 12);
        if (arg[0] == 'f') CHECK(fnd_vpu_flip(h, 10) == FND_OK);
        for (;;) fnd_sys_sleep(10);
    }
    CHECK(fnd_vpu_set_double_buffer(h, 1) == FND_OK);
    CHECK(fnd_vpu_flip(h, 10) == FND_OK);
    CHECK(fnd_vpu_flip(h, 10) == FND_OK);
    CHECK(fnd_vpu_set_double_buffer(h, 0) == FND_OK);
    CHECK(fnd_vpu_flip(h, 0) == FND_E_BAD_ARG);
    CHECK(fnd_vpu_set_double_buffer(h, 1) == FND_OK);
    CHECK(fnd_vpu_reset(h) == FND_OK); /* RESET ends double buffering */
    CHECK(fnd_vpu_flip(h, 0) == FND_E_BAD_ARG);
    CHECK(fnd_vpu_set_resolution(h, 1) == FND_OK); /* no room for a second High buffer in 8 MiB */
    CHECK(fnd_vpu_set_double_buffer(h, 1) == FND_E_NO_MEDIA);
    CHECK(fnd_vpu_set_resolution(h, 0) == FND_OK);
    CHECK(fnd_vpu_get_status(h, 0, &st) == FND_OK && !(st.status & 0x38u));
    CHECK(fnd_vpu_submit(h, tri, 12, &done) == FND_OK && done == 12);

    fnd_con_write("vpu passed\n");
    if (arg[0] == 't') {
        for (;;) fnd_sys_sleep(10); /* keep the stream open: close resets the VPU plane */
    }
    CHECK(fnd_close(h) == FND_OK);
    return 0;
}
