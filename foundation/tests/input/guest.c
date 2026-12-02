/* /dev/input and FB_WAIT_VSYNC (doc/spec_CGE.md 12.1, 12.2). The host test
 * (test_input.py) injects keyboard, mouse and pad events at fixed frames;
 * this program accumulates what it sees until everything arrived. */
#include <foundation/fb.h>
#include <foundation/input.h>
#include <foundation/sys.h>

#define CHECK(x) do { if (!(x)) fnd_exit(__LINE__); } while (0)

enum {
    SEEN_A_PRESSED = 1, SEEN_A_RELEASED = 2, SEEN_PAD_BUTTON = 4, SEEN_PAD_AXIS = 8,
    SEEN_MOUSE = 16, SEEN_WHEEL = 32, SEEN_MOUSE_BUTTON = 64, SEEN_PAD_RELEASED = 128,
    SEEN_ALL = 255
};

int main(void) {
    fnd_init();
    fnd_handle in, in2, fb;
    CHECK(fnd_file_open("/dev/input", FND_OPEN_READ, FND_MODE_DEFAULT, &in) == FND_OK);
    CHECK(fnd_file_open("/dev/input", FND_OPEN_READ, FND_MODE_DEFAULT, &in2) == FND_E_BUSY);
    fnd_close(in);
    CHECK(fnd_file_open("/dev/input", FND_OPEN_READ | FND_OPEN_WRITE, FND_MODE_DEFAULT, &in2) == FND_E_BAD_ARG);
    CHECK(fnd_file_open("/dev/input", FND_OPEN_READ, FND_MODE_DEFAULT, &in) == FND_OK);
    CHECK(fnd_file_open("/dev/fb0", FND_OPEN_READ, FND_MODE_DEFAULT, &fb) == FND_OK);

    fnd_stat_t stat;
    CHECK(fnd_stream_stat(in, &stat) == FND_OK && stat.type == FND_TYPE_DEVICE && stat.mode == 0x24u &&
          (stat.flags & FND_STAT_READ_ONLY) && stat.size_lo == 0);
    CHECK(fnd_call(in, FND_ST_TRUNCATE, 0, 0, 0, 0, 0, 0) == FND_E_UNSUPPORTED);
    CHECK(fnd_call(in, FND_ST_WRITE, 0, "x", 1, 0, 0, 0) == FND_E_UNSUPPORTED);

    /* A response buffer that is too small consumes nothing. */
    uint8_t small[16];
    CHECK(fnd_call(in, FND_INPUT_GET_STATE, 0, 0, 0, small, sizeof small, 0) == FND_E_LIMIT);

    fnd_input_state st;
    CHECK(fnd_input_get_state(in, &st) == FND_OK);
    CHECK(fnd_input_word(&st, 0) == FND_INPUT_STATE_SIZE);
    CHECK(fnd_call(in, FND_INPUT_GRAB, (uint32_t[4]){2, 0, 0, 0}, 0, 0, 0, 0, 0) == FND_E_BAD_ARG);
    CHECK(fnd_input_grab(in, 1) == FND_OK);
    uint32_t pads, mouse;
    CHECK(fnd_input_get_info(in, &pads, &mouse) == FND_OK && (pads & ~15u) == 0 && mouse == 1);

    /* VSync: the number differs after a wait; a zero timeout never waits. */
    uint32_t v0 = fnd_input_word(&st, FND_INPUT_OFF_VSYNC), v1 = 0;
    CHECK(fnd_fb_wait_vsync(fb, v0, 100, &v1) == FND_OK && v1 != v0);
    CHECK(fnd_fb_wait_vsync(fb, v1, 0, &v0) == FND_E_WOULD_BLOCK);
    CHECK(fnd_fb_wait_vsync(fb, v1 - 1u, 0, &v0) == FND_OK && v0 == v1);
    uint32_t frames = 0, last = v1, seen = 0, grabbed_flag = 0;
    int32_t dx = 0, dy = 0, wheel = 0, axis = 0;
    uint32_t pad_connected = 0;

    for (uint32_t guard = 0; guard < 600 && seen != SEEN_ALL; ++guard) {
        uint32_t now;
        CHECK(fnd_fb_wait_vsync(fb, last, 100, &now) == FND_OK);
        frames += now - last;
        last = now;
        CHECK(fnd_input_get_state(in, &st) == FND_OK);
        grabbed_flag |= fnd_input_word(&st, FND_INPUT_OFF_FLAGS) & FND_INPUT_F_GRABBED;
        if (fnd_input_key(&st.w[FND_INPUT_OFF_KEY_PRESSED / 4], 4)) seen |= SEEN_A_PRESSED;
        if (fnd_input_key(&st.w[FND_INPUT_OFF_KEY_RELEASED / 4], 4)) seen |= SEEN_A_RELEASED;
        dx += (int32_t)fnd_input_word(&st, FND_INPUT_OFF_MOUSE_DX);
        dy += (int32_t)fnd_input_word(&st, FND_INPUT_OFF_MOUSE_DY);
        wheel += (int32_t)fnd_input_word(&st, FND_INPUT_OFF_WHEEL_V);
        if (fnd_input_word(&st, FND_INPUT_OFF_BUTTONS_PRESSED) & 1u) seen |= SEEN_MOUSE_BUTTON;
        const uint32_t *pad0 = &st.w[FND_INPUT_OFF_PAD / 4];
        pad_connected |= pad0[0] & 1u;
        if (pad0[FND_INPUT_PAD_PRESSED / 4] & 1u) seen |= SEEN_PAD_BUTTON;
        if (pad0[FND_INPUT_PAD_RELEASED / 4] & 1u) seen |= SEEN_PAD_RELEASED;
        if ((int32_t)pad0[FND_INPUT_PAD_LEFT_X / 4] != 0) axis = (int32_t)pad0[FND_INPUT_PAD_LEFT_X / 4];
        if (axis == -1234) seen |= SEEN_PAD_AXIS;
        if (dx == 5 && dy == -3) seen |= SEEN_MOUSE;
        if (wheel == 120) seen |= SEEN_WHEEL;
    }
    CHECK(seen == SEEN_ALL);
    CHECK(grabbed_flag);
    CHECK(pad_connected);
    CHECK(frames >= 10);

    /* The event stream: records of {tick, event}, 8-byte multiples only. */
    uint8_t buf[64];
    uint32_t n;
    CHECK(fnd_call(in, FND_ST_READ, (uint32_t[4]){7, 0, 0, 0}, 0, 0, buf, sizeof buf, 0) == FND_E_BAD_ARG);
    fnd_status rd = fnd_read(in, buf, sizeof buf, &n);
    CHECK(rd == FND_OK && n >= 8 && (n % 8) == 0);
    /* Events queued since open: the Enter release from launching this program may come first. */
    uint32_t found = 0, last_tick = 0, total = 0;
    while (1) {
      for (uint32_t i = 0; i + 8 <= n; i += 8) {
        uint32_t tick = ((uint32_t)buf[i] << 24) | ((uint32_t)buf[i + 1] << 16) | ((uint32_t)buf[i + 2] << 8) | buf[i + 3];
        uint32_t event = ((uint32_t)buf[i + 4] << 24) | ((uint32_t)buf[i + 5] << 16) | ((uint32_t)buf[i + 6] << 8) | buf[i + 7];
        CHECK(tick >= last_tick);
        last_tick = tick;
        if (event == 0x00040001u) found = 1; /* KEY, keyboard, usage 4, down */
        ++total;
      }
      rd = fnd_read(in, buf, sizeof buf, &n);
      if (rd == FND_E_WOULD_BLOCK) break;
      CHECK(rd == FND_OK && n >= 8 && (n % 8) == 0);
    }
    CHECK(found && total >= 10);

    CHECK(fnd_input_grab(in, 0) == FND_OK);
    CHECK(fnd_close(fb) == FND_OK);
    CHECK(fnd_close(in) == FND_OK);
    fnd_con_write("input passed\n");
    return 0;
}
