#include "cmd.h"
#include "uxn_core.h"
#include <string.h>
#include <foundation/libsgc.h>
#include <foundation/sgu.h>
#include <foundation/keyboard.h>

/* Varvara 79K devices over Foundation: console (10), screen (20), audio
 * (30/40/50/60), controller (80), mouse (90), file (a0/b0), datetime (c0) and
 * system (00). The CPU core is uxn_core.h; this file owns the device state,
 * SGC rendering and the 60 Hz / audio loops. See doc/spec_Foundation_uxn.md. */

#define UXN_USAGE "uxn ROM.rom [args...]"
#define UXN_BANKS 16
#define UXN_SCREEN_W 320
#define UXN_SCREEN_H 240
/* The SGC plane has no margins; Varvara sprites are clipped against a
 * (width+16) x (height+16) layer with the visible area at (8,8). */
#define UXN_STRIDE (UXN_SCREEN_W + 16)
#define UXN_LINES (UXN_SCREEN_H + 16)
#define UXN_QUEUE_WORDS 4096u

#define UX_SYSTEM 0x00u
#define UX_CONSOLE 0x10u
#define UX_SCREEN 0x20u
#define UX_AUDIO 0x30u
#define UX_CONTROLLER 0x80u
#define UX_MOUSE 0x90u
#define UX_FILE 0xa0u
#define UX_DATETIME 0xc0u

#define CONSOLE_STD 1u
#define CONSOLE_ARG 2u
#define CONSOLE_EOA 3u
#define CONSOLE_END 4u

typedef struct {
    fnd_handle h;
    uint16_t name; /* guest address of the NUL-terminated path */
    uint32_t length;
    uint8_t open; /* 0 none, 1 file read, 2 file write, 3 directory */
} uxn_file;

typedef struct {
    uint8_t *addr;
    uint32_t count, advance, period, age, a, d, s, r;
    uint16_t i, len;
    int8_t volume[2];
    uint8_t pitch, repeat, finished;
} uxn_audio;

typedef struct {
    uxn_vm vm;
    uint8_t banks[UXN_BANKS][0x10000];
    uint8_t layers[UXN_STRIDE * UXN_LINES];
    uint8_t shown[UXN_SCREEN_W * UXN_SCREEN_H];
    int16_t rx, ry;
    uint16_t ra;
    int mx, my, ma, ml, dx, dy;
    uint16_t screen_vector, console_vector, controller_vector, mouse_vector;
    uint8_t screen_dirty;
    uint8_t render_active;
    uint16_t render_x, render_y;
    uint8_t buttons;
    char out[256], err[128];
    uint32_t out_len, err_len;
    uxn_file files[2];
    uxn_audio audio[4];
    fnd_handle sound;
    uint8_t audio_started, audio_disabled;
    int32_t error;
} uxn_host;

static uxn_host host;
static cpt_sgc sgc;
static uint32_t queue[UXN_QUEUE_WORDS];

static const uint8_t blend_lut[16][2][4] = {
    {{0, 0, 1, 2}, {0, 0, 4, 8}},
    {{0, 1, 2, 3}, {0, 4, 8, 12}},
    {{0, 2, 3, 1}, {0, 8, 12, 4}},
    {{0, 3, 1, 2}, {0, 12, 4, 8}},
    {{1, 0, 1, 2}, {4, 0, 4, 8}},
    {{1, 1, 2, 3}, {4, 4, 8, 12}},
    {{1, 2, 3, 1}, {4, 8, 12, 4}},
    {{1, 3, 1, 2}, {4, 12, 4, 8}},
    {{2, 0, 1, 2}, {8, 0, 4, 8}},
    {{2, 1, 2, 3}, {8, 4, 8, 12}},
    {{2, 2, 3, 1}, {8, 8, 12, 4}},
    {{2, 3, 1, 2}, {8, 12, 4, 8}},
    {{3, 0, 1, 2}, {12, 0, 4, 8}},
    {{3, 1, 2, 3}, {12, 4, 8, 12}},
    {{3, 2, 3, 1}, {12, 8, 12, 4}},
    {{3, 3, 1, 2}, {12, 12, 4, 8}}};

/* ---- console ------------------------------------------------------------ */

static void fail(fnd_status st) {
    if (st < 0 && !host.error) host.error = st;
}

static void out_flush(void) {
    if (!host.out_len) return;
    host.out[host.out_len] = 0;
    fail(fnd_con_write(host.out));
    host.out_len = 0;
}

static void out_char(uint8_t c) {
    if (host.out_len == sizeof host.out - 1) out_flush();
    host.out[host.out_len++] = (char)c;
    if (c == '\n') out_flush();
}

static void err_flush(void) {
    if (!host.err_len) return;
    host.err[host.err_len] = 0;
    cmd_err(host.err);
    host.err_len = 0;
}

static void err_char(uint8_t c) {
    if (host.err_len == sizeof host.err - 1) err_flush();
    host.err[host.err_len++] = (char)c;
}

/* ---- screen ------------------------------------------------------------- */

static uint8_t palette_index(uint8_t layer) { return layer < 4 ? layer : (uint8_t)(layer >> 2); }

static fnd_status palette_write(void) {
    uint8_t rgb[12];
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t shift = (i & 1) ? 0 : 4;
        uint8_t r = (uint8_t)((host.vm.dev[0x8 + i / 2] >> shift) & 0xf);
        uint8_t g = (uint8_t)((host.vm.dev[0xa + i / 2] >> shift) & 0xf);
        uint8_t b = (uint8_t)((host.vm.dev[0xc + i / 2] >> shift) & 0xf);
        rgb[i * 3] = (uint8_t)(r * 0x11);
        rgb[i * 3 + 1] = (uint8_t)(g * 0x11);
        rgb[i * 3 + 2] = (uint8_t)(b * 0x11);
    }
    return cpt_sgc_display_init(&sgc, 0, 4, rgb);
}

/* Only programs that touch the screen open /dev/sgc and /dev/fb0. Console
 * programs then keep the PCG text plane instead of competing with a bitmap. */
static fnd_status screen_ensure(void) {
    if (sgc.dev) return FND_OK;
    fnd_status st = cpt_sgc_open(&sgc, queue, UXN_QUEUE_WORDS);
    if (st == FND_OK) st = palette_write();
    if (st == FND_OK) st = cpt_sgc_clear(&sgc, 0);
    if (st == FND_OK) st = cpt_sgc_flush_wait(&sgc);
    if (st < 0) cpt_sgc_close(&sgc);
    return st;
}

static void screen_pixel(void) {
    fail(screen_ensure());
    if (host.error) return;
    const int ctrl = host.vm.dev[0x2e];
    const int hi = ctrl & 0x40;
    const int x = host.rx < 0 ? 0 : host.rx;
    const int y = host.ry < 0 ? 0 : host.ry;
    const uint8_t mask = hi ? 0x3 : 0xc;
    const uint8_t color = hi ? (uint8_t)((ctrl & 3) << 2) : (uint8_t)(ctrl & 3);
    if (x >= UXN_SCREEN_W || y >= UXN_SCREEN_H) return;
    if (ctrl & 0x80) {
        const int x1 = (ctrl & 0x10) ? 8 : x + 8;
        const int x2 = (ctrl & 0x10) ? x : UXN_SCREEN_W;
        const int y1 = (ctrl & 0x20) ? 8 : y + 8;
        const int y2 = (ctrl & 0x20) ? y : UXN_SCREEN_H;
        const int hor = x2 + 8 - x1, ver = y2 + 8 - y1;
        uint8_t *row = host.layers + y1 * UXN_STRIDE + x1;
        uint8_t *end = row + ver * UXN_STRIDE;
        for (; row < end; row += UXN_STRIDE) {
            uint8_t *dst = row, *dst_end = row + hor;
            while (dst < dst_end) *dst = (uint8_t)((*dst & mask) | color), ++dst;
        }
    } else {
        uint8_t *dst = host.layers + (y + 8) * UXN_STRIDE + (x + 8);
        *dst = (uint8_t)((*dst & mask) | color);
        if (host.mx) host.rx = (int16_t)(host.rx + ((ctrl & 0x10) ? -1 : 1));
        if (host.my) host.ry = (int16_t)(host.ry + ((ctrl & 0x20) ? -1 : 1));
    }
    host.screen_dirty = 1;
}

static void screen_sprite(void) {
    fail(screen_ensure());
    if (host.error) return;
    const int ctrl = host.vm.dev[0x2f];
    const int flipx = ctrl & 0x10, flipy = ctrl & 0x20;
    const int dx = flipx ? -host.dy : host.dy;
    const int dy = flipy ? -host.dx : host.dx;
    const int row_start = flipx ? 0 : 7, row_delta = flipx ? 1 : -1;
    const int col_start = flipy ? 7 : 0, col_delta = flipy ? -1 : 1;
    const int layer = ctrl & 0x40, layer_mask = layer ? 0x3 : 0xc;
    const int is_2bpp = ctrl >> 7;
    const int addr_incr = host.ma << is_2bpp;
    const int blend = ctrl & 0xf;
    const uint8_t opaque = (uint8_t)(blend % 5);
    const uint8_t *table = blend_lut[blend][layer >> 6];
    const int row_step = dy * UXN_STRIDE;
    int x = host.rx, y = host.ry;
    uint16_t ra = host.ra;
    int row_base = (y + 8) * UXN_STRIDE;
    for (int i = 0; i <= host.ml; ++i, x += dx, y += dy, ra = (uint16_t)(ra + addr_incr), row_base += row_step) {
        if (x < -8 || y < -8 || x + 16 > UXN_STRIDE || y + 16 > UXN_LINES) continue;
        uint8_t *dst = host.layers + row_base + x + 8;
        uint16_t col_index = (uint16_t)(ra + col_start);
        for (int j = 0; j < 8; ++j, dst += UXN_STRIDE, col_index = (uint16_t)(col_index + col_delta)) {
            uint8_t *d = dst;
            const uint8_t ch1 = host.vm.ram[col_index];
            const uint8_t ch2 = is_2bpp ? (uint8_t)(host.vm.ram[(uint16_t)(col_index + 8)] << 1) : 0;
            int row = row_start;
            for (int k = 0; k < 8; ++k, ++d, row += row_delta) {
                const int color = ((ch1 >> row) & 1) | ((ch2 >> row) & 2);
                if (opaque) *d = (uint8_t)((*d & layer_mask) | table[color]);
                else if (color) *d = (uint8_t)((*d & layer_mask) | table[color]);
            }
        }
    }
    host.ra = ra;
    host.screen_dirty = 1;
    if (host.mx) host.rx = (int16_t)(host.rx + (flipx ? -host.dx : host.dx));
    if (host.my) host.ry = (int16_t)(host.ry + (flipy ? -host.dy : host.dy));
}

/* Sends the pixels that differ from what the SGC plane already shows, one
 * horizontal run at a time. A full SGC queue stops the scan; the cursor is
 * kept so the next call continues where this one stopped. */
static fnd_status render_some(void) {
    if (!host.render_active) {
        host.render_active = 1;
        host.render_x = 0;
        host.render_y = 0;
    }
    while (host.render_y < UXN_SCREEN_H) {
        while (host.render_x < UXN_SCREEN_W) {
            const uint16_t row = host.render_y;
            const uint16_t x = host.render_x;
            const uint8_t color = palette_index(host.layers[(row + 8) * UXN_STRIDE + x + 8]);
            if (color == host.shown[row * UXN_SCREEN_W + x]) {
                ++host.render_x;
                continue;
            }
            uint16_t end = (uint16_t)(x + 1);
            while (end < UXN_SCREEN_W) {
                const uint8_t next = palette_index(host.layers[(row + 8) * UXN_STRIDE + end + 8]);
                if (next != color || host.shown[row * UXN_SCREEN_W + end] == color) break;
                ++end;
            }
            fnd_status st = cpt_sgc_rect(&sgc, x, row, end - x, 1, color);
            if (st == FND_E_WOULD_BLOCK) return FND_OK;
            if (st < 0) return st;
            for (uint16_t k = x; k < end; ++k) host.shown[row * UXN_SCREEN_W + k] = color;
            host.render_x = end;
        }
        host.render_x = 0;
        ++host.render_y;
    }
    host.render_active = 0;
    host.screen_dirty = 0;
    return cpt_sgc_flush(&sgc);
}

static void screen_frame(void) {
    if (host.screen_vector) uxn_eval(&host.vm, host.screen_vector);
    if (sgc.dev && (host.screen_dirty || host.render_active)) {
        fail(cpt_sgc_flush(&sgc));
        fail(render_some());
    }
}

/* A program may set System/state in the same vector that drew the frame.
 * Finish the pending SGC commands before closing so that frame is visible. */
static void render_finish(void) {
    if (host.screen_dirty && !host.error) fail(screen_ensure());
    for (uint32_t i = 0; i < 2048 && sgc.dev && (host.screen_dirty || host.render_active || cpt_sgc_pending(&sgc)) && !host.error; ++i) {
        fail(cpt_sgc_flush(&sgc));
        fail(render_some());
        if (host.screen_dirty || host.render_active || cpt_sgc_pending(&sgc)) fail(cpt_sgc_flush_wait(&sgc));
    }
}

/* ---- audio -------------------------------------------------------------- */

#define UXN_SAMPLE_FREQUENCY 44100
#define UXN_POLYPHONY 4
#define UXN_NOTE_PERIOD (UXN_SAMPLE_FREQUENCY * 0x4000 / 11025)
#define UXN_ADSR_STEP (UXN_SAMPLE_FREQUENCY / 0xf)
#define UXN_AUDIO_FRAMES 512

static const uint32_t advances[12] = {
    0x80000, 0x879c8, 0x8facd, 0x9837f, 0xa1451, 0xaadc1,
    0xb504f, 0xbfc88, 0xcb2ff, 0xd7450, 0xe411f, 0xf1a1c};

static uint32_t envelope(uxn_audio *c) {
    if (!c->r) return 0x0888;
    if (c->age < c->a) return 0x0888 * c->age / c->a;
    if (c->age < c->d) return 0x0444 * (2 * c->d - c->a - c->age) / (c->d - c->a);
    if (c->age < c->s) return 0x0444;
    if (c->age < c->r) return 0x0444 * (c->r - c->age) / (c->r - c->s);
    c->advance = 0;
    return 0;
}

static int audio_render(uxn_audio *c, int32_t *left, int32_t *right) {
    if (!c->advance || !c->period) return 0;
    c->count += c->advance;
    c->i = (uint16_t)(c->i + c->count / c->period);
    c->count %= c->period;
    if (c->i >= c->len) {
        if (!c->repeat) {
            c->advance = 0;
            c->finished = 1;
            return 0;
        }
        c->i %= c->len;
    }
    int32_t env = (int32_t)envelope(c);
    int32_t sample = (int32_t)(int8_t)(uint8_t)(c->addr[c->i] + 0x80) * env;
    *left += sample * c->volume[0] / 0x180;
    *right += sample * c->volume[1] / 0x180;
    if (!c->advance) c->finished = 1;
    return 1;
}

static void audio_open(void) {
    if (host.sound || host.audio_disabled || host.error) return;
    fnd_status st = fnd_file_open("/dev/sgu", FND_OPEN_WRITE, FND_MODE_DEFAULT, &host.sound);
    if (st == FND_OK) st = fnd_sgu_dac_config(host.sound, 2);
    if (st < 0) {
        host.sound = 0;
        host.audio_disabled = 1;
        fail(st);
    }
}

static void audio_play(uxn_vm *u, uint32_t channel) {
    uxn_audio *c = &host.audio[channel];
    const uint8_t *d = u->dev + UX_AUDIO + channel * 0x10;
    const uint8_t pitch = d[0xf];
    const uint16_t addr = uxn_peek2(d + 0xc);
    const uint16_t adsr = uxn_peek2(d + 0x8);
    audio_open();
    if (host.error) return;
    c->len = uxn_peek2(d + 0xa);
    if (c->len > 0x10000 - addr) c->len = (uint16_t)(0x10000 - addr);
    c->addr = u->ram + addr;
    c->volume[0] = (int8_t)(d[0xe] >> 4);
    c->volume[1] = (int8_t)(d[0xe] & 0xf);
    c->repeat = (uint8_t)(!(pitch & 0x80));
    c->finished = 0;
    c->count = 0;
    if (pitch < 108 && c->len)
        c->advance = advances[pitch % 12] >> (8 - pitch / 12);
    else {
        c->advance = 0;
        return;
    }
    c->a = UXN_ADSR_STEP * (adsr >> 12);
    c->d = UXN_ADSR_STEP * (adsr >> 8 & 0xf) + c->a;
    c->s = UXN_ADSR_STEP * (adsr >> 4 & 0xf) + c->d;
    c->r = UXN_ADSR_STEP * (adsr & 0xf) + c->s;
    c->age = 0;
    c->i = 0;
    if (c->len <= 0x100) c->period = UXN_NOTE_PERIOD * 337 / 2 / c->len;
    else c->period = UXN_NOTE_PERIOD;
}

static uint8_t audio_vu(const uxn_audio *c) {
    int32_t sum[2] = {0, 0};
    if (!c->advance || !c->period) return 0;
    for (int i = 0; i < 2; ++i) {
        if (!c->volume[i]) continue;
        sum[i] = 1 + (int32_t)envelope((uxn_audio *)c) * c->volume[i] / 0x800;
        if (sum[i] > 0xf) sum[i] = 0xf;
    }
    if (!c->advance) ((uxn_audio *)c)->finished = 1;
    return (uint8_t)((sum[0] << 4) | sum[1]);
}

static void audio_fill(void) {
    if (!host.sound || host.error) return;
    int active = 0;
    for (uint32_t ch = 0; ch < UXN_POLYPHONY; ++ch) {
        if (host.audio[ch].advance) active = 1;
        if (host.audio[ch].finished) {
            host.audio[ch].finished = 0;
            uint16_t vector = uxn_peek2(host.vm.dev + UX_AUDIO + ch * 0x10);
            if (vector) uxn_eval(&host.vm, vector);
            if (host.error) return;
        }
    }
    if (!active) return;
    uint32_t done = 0, queued = 0;
    fnd_status st = fnd_sgu_dac_submit(host.sound, 0, 0, &done, &queued);
    if (st < 0 && st != FND_E_WOULD_BLOCK) { fail(st); return; }
    if (queued >= 2048) return;
    uint32_t frames = 2048 - queued;
    if (frames > UXN_AUDIO_FRAMES) frames = UXN_AUDIO_FRAMES;
    static int16_t pcm[UXN_AUDIO_FRAMES * 2];
    for (uint32_t i = 0; i < frames; ++i) {
        int32_t left = 0, right = 0;
        for (uint32_t ch = 0; ch < UXN_POLYPHONY; ++ch) audio_render(&host.audio[ch], &left, &right);
        if (left < -32768) left = -32768;
        if (left > 32767) left = 32767;
        if (right < -32768) right = -32768;
        if (right > 32767) right = 32767;
        pcm[i * 2] = (int16_t)left;
        pcm[i * 2 + 1] = (int16_t)right;
    }
    st = fnd_sgu_dac_submit(host.sound, pcm, frames * 4u, &done, &queued);
    if (st < 0 && st != FND_E_WOULD_BLOCK) { fail(st); return; }
    if (!host.audio_started) {
        fail(fnd_sgu_dac_start(host.sound));
        host.audio_started = 1;
    }
}

/* ---- file --------------------------------------------------------------- */

static void file_close(uxn_file *f) {
    if (f->h) {
        fail(fnd_close(f->h));
        f->h = 0;
    }
    f->open = 0;
}

static int file_path(uxn_file *f, char *path, uint32_t cap) {
    uint32_t n = 0;
    uint16_t a = f->name;
    if (!cap) return 0;
    for (;;) {
        uint8_t c = host.vm.ram[a];
        if (!c) break;
        if (n + 1 >= cap) return 0;
        path[n++] = (char)c;
        a = (uint16_t)(a + 1);
        if (a == f->name && c) return 0; /* wrapped without a NUL */
    }
    path[n] = 0;
    return n != 0;
}

static fnd_status file_open_read(uxn_file *f, const char *path) {
    if (f->open == 1 || f->open == 3) return FND_OK;
    file_close(f);
    fnd_stat_t st;
    fnd_status result = fnd_path_stat(path, &st);
    if (result < 0) return result;
    if (st.type == FND_TYPE_DIR) {
        result = fnd_dir_open(path, &f->h);
        if (result == FND_OK) f->open = 3;
    } else {
        result = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &f->h);
        if (result == FND_OK) f->open = 1;
    }
    return result;
}

static fnd_status file_open_write(uxn_file *f, const char *path, uint8_t append) {
    if (f->open == 2) return FND_OK;
    file_close(f);
    uint32_t flags = FND_OPEN_WRITE | FND_OPEN_CREATE | (append ? FND_OPEN_APPEND : FND_OPEN_TRUNC);
    fnd_status result = fnd_file_open(path, flags, FND_MODE_DEFAULT, &f->h);
    if (result == FND_OK) f->open = 2;
    return result;
}

static uint32_t file_details(char *out, uint32_t cap, const fnd_stat_t *st, int error) {
    if (!cap) return 0;
    char c = error ? '!' : st->type == FND_TYPE_DIR ? '-' : '?';
    if (!error && st->type != FND_TYPE_DIR) {
        if (st->size_hi == 0 && (cap >= 8 || st->size_lo < (1u << (cap * 4)))) {
            uint32_t size = st->size_lo;
            for (uint32_t i = 0; i < cap; ++i) {
                out[cap - 1 - i] = "0123456789abcdef"[size & 0xf];
                size >>= 4;
            }
            return cap;
        }
        c = '?';
    }
    for (uint32_t i = 0; i < cap; ++i) out[i] = c;
    return cap;
}

static uint32_t file_read(uxn_file *f, uint16_t addr, uint32_t length) {
    if (length > 0x10000u - addr) length = 0x10000u - addr;
    char path[1024];
    if (!file_path(f, path, sizeof path)) return 0;
    if (file_open_read(f, path) < 0) return 0;
    uint32_t got = 0;
    if (f->open == 3) {
        while (got < length) {
            fnd_dirent_t ent;
            fnd_status st = fnd_dir_next(f->h, &ent);
            if (st == FND_END) break;
            if (st < 0) break;
            char line[1024 + 8];
            uint32_t n = file_details(line, 4, &ent.stat, 0);
            line[n++] = '\t';
            uint32_t name_bytes = ent.name_bytes;
            if (name_bytes > sizeof line - n - 3) name_bytes = sizeof line - n - 3;
            for (uint32_t i = 0; i < name_bytes; ++i) line[n++] = ent.name[i];
            if (ent.stat.type == FND_TYPE_DIR) line[n++] = '/';
            line[n++] = '\n';
            uint32_t take = n < length - got ? n : length - got;
            memcpy(host.vm.ram + addr + got, line, take);
            got += take;
            if (take != n) break;
        }
    } else {
        uint32_t n = 0;
        fnd_status st = fnd_read(f->h, host.vm.ram + addr, length, &n);
        if (st < 0) file_close(f);
        else {
            got = n;
            if (length && !n) file_close(f);
        }
    }
    return got;
}

static uint32_t file_write(uxn_file *f, uint16_t addr, uint32_t length, uint8_t append) {
    if (length > 0x10000u - addr) length = 0x10000u - addr;
    char path[1024];
    if (!file_path(f, path, sizeof path)) return 0;
    if (file_open_write(f, path, append) < 0) return 0;
    uint32_t put = 0;
    fnd_status st = fnd_write(f->h, host.vm.ram + addr, length, &put);
    if (st == FND_OK) st = fnd_sync(f->h);
    if (st < 0) {
        file_close(f);
        return 0;
    }
    return put;
}

static uint32_t file_stat(uxn_file *f, uint16_t addr, uint32_t length) {
    if (length > 0x10000u - addr) length = 0x10000u - addr;
    char path[1024];
    if (!file_path(f, path, sizeof path)) return 0;
    fnd_stat_t st;
    fnd_status result = fnd_path_stat(path, &st);
    return file_details((char *)host.vm.ram + addr, length, &st, result < 0);
}

static uint8_t file_delete(uxn_file *f) {
    char path[1024];
    if (!file_path(f, path, sizeof path)) return 0;
    file_close(f);
    return fnd_file_delete(path) == FND_OK;
}

/* ---- datetime ----------------------------------------------------------- */

typedef struct {
    int year, month, day, hour, minute, second, dotw, doty;
} uxn_datetime;

static void civil_from_days(int64_t z, int *year, unsigned *month, unsigned *day) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *day = doy - (153 * mp + 2) / 5 + 1;
    *month = mp < 10 ? mp + 3 : mp - 9;
    *year = (int)(yoe + era * 400 + (*month <= 2));
}

static int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = (unsigned)(year - era * 400);
    const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void datetime_now(uxn_datetime *d) {
    uint32_t seconds = (uint32_t)fnd_sys_time_get(FND_TIME_RTC_LO);
    (void)fnd_sys_time_get(FND_TIME_RTC_HI);
    int64_t days = seconds / 86400u;
    uint32_t rem = seconds % 86400u;
    unsigned month, day;
    int year;
    civil_from_days(days, &year, &month, &day);
    d->year = year;
    d->month = (int)month - 1;
    d->day = (int)day;
    d->hour = (int)(rem / 3600u);
    d->minute = (int)(rem / 60u % 60u);
    d->second = (int)(rem % 60u);
    d->dotw = (int)((days + 4) % 7);
    d->doty = (int)(days - days_from_civil(year, 1, 1));
}

static uxn_datetime datetime_get(void) {
    static uxn_datetime cached;
    static uint32_t cached_tick = 0xFFFFFFFFu;
    uint32_t tick = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    if (tick != cached_tick) {
        datetime_now(&cached);
        cached_tick = tick;
    }
    return cached;
}

/* ---- system / device dispatch ------------------------------------------ */

static void system_expansion(void) {
    const uint16_t exp = uxn_peek2(host.vm.dev + 0x2);
    if (exp > 0xffffu - 10u) return;
    const uint8_t *a = host.vm.ram + exp;
    const uint8_t cmd = a[0];
    uint32_t length = uxn_peek2(a + 1);
    const uint16_t bank = uxn_peek2(a + 3);
    const uint16_t addr = uxn_peek2(a + 5);
    if (length > 0x10000u - addr) length = 0x10000u - addr;
    if (bank >= UXN_BANKS) return;
    if (cmd == 0) {
        memset(host.banks[bank] + addr, host.vm.ram[exp + 7], length);
    } else if (cmd == 1 || cmd == 2) {
        const uint16_t dst_bank = uxn_peek2(a + 7);
        const uint16_t dst_addr = uxn_peek2(a + 9);
        if (length > 0x10000u - dst_addr) length = 0x10000u - dst_addr;
        if (dst_bank < UXN_BANKS) memmove(host.banks[dst_bank] + dst_addr, host.banks[bank] + addr, length);
    }
}

static void system_print(const char *name, const uint8_t *stk, uint8_t ptr) {
    char line[80];
    uint32_t n = 0;
    for (const char *p = name; *p && n < sizeof line - 4; ++p) line[n++] = *p;
    line[n++] = ':';
    for (uint8_t i = (uint8_t)(ptr - 8); i != ptr && n < sizeof line - 4; ++i) {
        line[n++] = ' ';
        line[n++] = "0123456789abcdef"[stk[i] >> 4];
        line[n++] = "0123456789abcdef"[stk[i] & 0xf];
    }
    line[n++] = '\n';
    line[n] = 0;
    cmd_err(line);
}

static uint8_t host_dei(uxn_vm *u, uint8_t port) {
    uxn_host *h = u->ctx;
    switch (port) {
    case 0x04: return u->wptr;
    case 0x05: return u->rptr;
    case 0x22: u->dev[0x23] = (uint8_t)UXN_SCREEN_W; return (uint8_t)((uint16_t)UXN_SCREEN_W >> 8);
    case 0x24: u->dev[0x25] = (uint8_t)UXN_SCREEN_H; return (uint8_t)((uint16_t)UXN_SCREEN_H >> 8);
    case 0x28: u->dev[0x29] = (uint8_t)h->rx; return (uint8_t)((uint16_t)h->rx >> 8);
    case 0x2a: u->dev[0x2b] = (uint8_t)h->ry; return (uint8_t)((uint16_t)h->ry >> 8);
    case 0x2c: u->dev[0x2d] = (uint8_t)h->ra; return (uint8_t)(h->ra >> 8);
    case 0xc0: {
        uxn_datetime d = datetime_get();
        u->dev[0xc1] = (uint8_t)d.year;
        return (uint8_t)((uint16_t)d.year >> 8);
    }
    case 0xc2: return (uint8_t)datetime_get().month;
    case 0xc3: return (uint8_t)datetime_get().day;
    case 0xc4: return (uint8_t)datetime_get().hour;
    case 0xc5: return (uint8_t)datetime_get().minute;
    case 0xc6: return (uint8_t)datetime_get().second;
    case 0xc7: return (uint8_t)datetime_get().dotw;
    case 0xc8: {
        uxn_datetime d = datetime_get();
        u->dev[0xc9] = (uint8_t)d.doty;
        return (uint8_t)((uint16_t)d.doty >> 8);
    }
    case 0xca: return 0;
    case 0x32: case 0x42: case 0x52: case 0x62: {
        uint32_t ch = (port - 0x32) / 0x10;
        u->dev[port + 1] = (uint8_t)h->audio[ch].i;
        return (uint8_t)(h->audio[ch].i >> 8);
    }
    case 0x34: return audio_vu(&h->audio[0]);
    case 0x44: return audio_vu(&h->audio[1]);
    case 0x54: return audio_vu(&h->audio[2]);
    case 0x64: return audio_vu(&h->audio[3]);
    default: return u->dev[port];
    }
}

static void host_deo(uxn_vm *u, uint8_t port, uint8_t value) {
    uxn_host *h = u->ctx;
    (void)value;
    switch (port) {
    case 0x03: system_expansion(); break;
    case 0x04: u->wptr = u->dev[0x04]; break;
    case 0x05: u->rptr = u->dev[0x05]; break;
    case 0x09: case 0x0b: case 0x0d:
        if (sgc.dev) fail(palette_write());
        break;
    case 0x0e:
        if (u->dev[0x0e] & 1) {
            system_print("WST", u->wst, u->wptr);
            system_print("RST", u->rst, u->rptr);
        }
        break;
    case 0x11: h->console_vector = uxn_peek2(u->dev + 0x10); break;
    case 0x18: out_char(u->dev[0x18]); break;
    case 0x19: err_char(u->dev[0x19]); break;
    case 0x1a: err_char(u->dev[0x1a]); break;
    case 0x1b: err_char(u->dev[0x1b]); break;
    case 0x21:
        h->screen_vector = uxn_peek2(u->dev + 0x20);
        if (h->screen_vector) fail(screen_ensure());
        break;
    case 0x23: uxn_poke2(u->dev + 0x22, UXN_SCREEN_W); break;
    case 0x25: uxn_poke2(u->dev + 0x24, UXN_SCREEN_H); break;
    case 0x26:
        h->mx = u->dev[0x26] & 1;
        h->my = (u->dev[0x26] & 2) >> 1;
        h->ma = (u->dev[0x26] & 4) << 1;
        h->ml = u->dev[0x26] >> 4;
        h->dx = h->mx << 3;
        h->dy = h->my << 2;
        break;
    case 0x29: h->rx = (int16_t)uxn_peek2(u->dev + 0x28); break;
    case 0x2b: h->ry = (int16_t)uxn_peek2(u->dev + 0x2a); break;
    case 0x2d: h->ra = uxn_peek2(u->dev + 0x2c); break;
    case 0x2e: screen_pixel(); break;
    case 0x2f: screen_sprite(); break;
    case 0x81: h->controller_vector = uxn_peek2(u->dev + 0x80); break;
    case 0x91: h->mouse_vector = uxn_peek2(u->dev + 0x90); break;
    case 0xa5: uxn_poke2(u->dev + 0xa2, (uint16_t)file_stat(&h->files[0], uxn_peek2(u->dev + 0xa4), h->files[0].length)); break;
    case 0xa6: uxn_poke2(u->dev + 0xa2, file_delete(&h->files[0])); break;
    case 0xa9:
        file_close(&h->files[0]);
        h->files[0].name = uxn_peek2(u->dev + 0xa8);
        uxn_poke2(u->dev + 0xa2, 0);
        break;
    case 0xab: h->files[0].length = uxn_peek2(u->dev + 0xaa); break;
    case 0xad: uxn_poke2(u->dev + 0xa2, (uint16_t)file_read(&h->files[0], uxn_peek2(u->dev + 0xac), h->files[0].length)); break;
    case 0xaf: uxn_poke2(u->dev + 0xa2, (uint16_t)file_write(&h->files[0], uxn_peek2(u->dev + 0xae), h->files[0].length, u->dev[0xa7])); break;
    case 0xb5: uxn_poke2(u->dev + 0xb2, (uint16_t)file_stat(&h->files[1], uxn_peek2(u->dev + 0xb4), h->files[1].length)); break;
    case 0xb6: uxn_poke2(u->dev + 0xb2, file_delete(&h->files[1])); break;
    case 0xb9:
        file_close(&h->files[1]);
        h->files[1].name = uxn_peek2(u->dev + 0xb8);
        uxn_poke2(u->dev + 0xb2, 0);
        break;
    case 0xbb: h->files[1].length = uxn_peek2(u->dev + 0xba); break;
    case 0xbd: uxn_poke2(u->dev + 0xb2, (uint16_t)file_read(&h->files[1], uxn_peek2(u->dev + 0xbc), h->files[1].length)); break;
    case 0xbf: uxn_poke2(u->dev + 0xb2, (uint16_t)file_write(&h->files[1], uxn_peek2(u->dev + 0xbe), h->files[1].length, u->dev[0xb7])); break;
    case 0x3f: audio_play(u, 0); break;
    case 0x4f: audio_play(u, 1); break;
    case 0x5f: audio_play(u, 2); break;
    case 0x6f: audio_play(u, 3); break;
    default: break;
    }
}

/* ---- keyboard ----------------------------------------------------------- */

/* Varvara controller bits: A/B/Select/Start are Ctrl/Alt/Shift/Home and the
 * d-pad is the arrow keys. Usages are the USB HID page 7 values. */
static const struct { uint8_t usage, mask; } controller_keys[] = {
    {82, 0x10}, {81, 0x20}, {80, 0x40}, {79, 0x80},
    {224, 0x01}, {226, 0x02}, {225, 0x04}, {74, 0x08}};

static uint8_t controller_buttons(const fnd_keyboard *keys) {
    uint8_t mask = 0;
    for (uint32_t i = 0; i < sizeof controller_keys / sizeof *controller_keys; ++i) {
        uint32_t usage = controller_keys[i].usage;
        if (keys->down[usage / 32] & (1u << (usage % 32))) mask |= controller_keys[i].mask;
    }
    return mask;
}

static uint8_t key_byte(const fnd_key_t *key, int *quit) {
    if (key->code == FND_KEY_ESC) {
        *quit = 1;
        return 0;
    }
    if (key->code == FND_KEY_CHAR && key->ch <= 0xff) return (uint8_t)key->ch;
    if (key->code == FND_KEY_ENTER) return 0x0a;
    if (key->code == FND_KEY_BACKSPACE) return 0x08;
    if (key->code == FND_KEY_DELETE) return 0x7f;
    if (key->code == FND_KEY_TAB) return 0x09;
    return 0;
}

static void keyboard_poll(int *quit) {
    fnd_keyboard keys;
    fail(fnd_con_key_state(&keys));
    if (host.error) return;
    uint8_t mask = controller_buttons(&keys);
    if (mask != host.buttons) {
        host.buttons = mask;
        host.vm.dev[0x82] = mask;
        if (host.controller_vector) uxn_eval(&host.vm, host.controller_vector);
    }
    fnd_key_t key;
    for (;;) {
        fnd_status st = fnd_con_pollkey(&key);
        if (st == FND_END) break;
        if (st < 0) { fail(st); return; }
        uint8_t c = key_byte(&key, quit);
        if (*quit) return;
        if (!c) continue;
        if (host.controller_vector) {
            host.vm.dev[0x83] = c;
            uxn_eval(&host.vm, host.controller_vector);
            host.vm.dev[0x83] = 0;
        }
        if (host.console_vector) {
            host.vm.dev[0x12] = c;
            host.vm.dev[0x17] = CONSOLE_STD;
            uxn_eval(&host.vm, host.console_vector);
        }
        if (host.error) return;
    }
}

/* ---- ROM and main loop -------------------------------------------------- */

static fnd_status load_rom(const char *path) {
    fnd_handle h;
    fnd_status st = fnd_file_open(path, FND_OPEN_READ, FND_MODE_DEFAULT, &h);
    if (st < 0) return st;
    uint32_t total = 0, got = 0;
    const uint32_t limit = 0xff00u + (UXN_BANKS - 1u) * 0x10000u;
    while (total < limit) {
        uint8_t *dst;
        uint32_t cap;
        if (total < 0xff00u) {
            dst = host.banks[0] + 0x100 + total;
            cap = 0xff00u - total;
        } else {
            uint32_t off = total - 0xff00u;
            uint32_t bank = 1u + off / 0x10000u;
            uint32_t in = off % 0x10000u;
            dst = host.banks[bank] + in;
            cap = 0x10000u - in;
        }
        st = fnd_read(h, dst, cap, &got);
        if (st < 0) break;
        if (!got) break;
        total += got;
    }
    if (st == FND_OK) {
        uint8_t extra;
        st = fnd_read(h, &extra, 1, &got);
        if (st == FND_OK && got) st = FND_E_LIMIT;
    }
    fnd_close(h);
    if (st == FND_OK && !total) st = FND_E_FORMAT;
    return st;
}

static void cleanup(void) {
    file_close(&host.files[0]);
    file_close(&host.files[1]);
    if (host.sound) {
        fail(fnd_close(host.sound));
        host.sound = 0;
    }
    /* Close the display first so console output is not hidden behind a bitmap. */
    fail(cpt_sgc_close(&sgc));
    out_flush();
    err_flush();
}

static int32_t uxn(uint32_t argc) {
    if (argc < 2) return cmd_usage(UXN_USAGE);
    uint32_t first = 1;
    const char *arg = fnd_argv(1);
    if (arg[0] == '-' && arg[1] == '-' && arg[2] == 0) first = 2;
    else if (arg[0] == '-') return cmd_usage(UXN_USAGE);
    if (first >= argc) return cmd_usage(UXN_USAGE);
    const char *rom = fnd_argv(first);

    memset(&host, 0, sizeof host);
    host.vm.ram = host.banks[0];
    host.vm.ctx = &host;
    host.vm.dei = host_dei;
    host.vm.deo = host_deo;

    fnd_status st = load_rom(rom);
    if (st < 0) return cmd_report("uxn", rom, st);
    uint32_t hz = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_HZ);
    if (hz < 60 || hz > 1000000u) return cmd_report("uxn", rom, FND_E_BAD_ARG);

    host.vm.dev[0x17] = (uint8_t)(argc > first + 1 ? CONSOLE_STD : 0);
    uxn_eval(&host.vm, 0x100);
    if (host.error) {
        cleanup();
        return cmd_report("uxn", rom, host.error);
    }
    if (host.console_vector) {
        for (uint32_t i = first + 1; i < argc && !host.error && !host.vm.dev[0x0f]; ++i) {
            const char *p = fnd_argv(i);
            while (*p) {
                host.vm.dev[0x12] = (uint8_t)*p++;
                host.vm.dev[0x17] = CONSOLE_ARG;
                uxn_eval(&host.vm, host.console_vector);
            }
            host.vm.dev[0x12] = '\n';
            host.vm.dev[0x17] = (uint8_t)(i + 1 == argc ? CONSOLE_END : CONSOLE_EOA);
            uxn_eval(&host.vm, host.console_vector);
        }
    }

    uint32_t last = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO), phase = 0;
    int quit = 0;
    while (!quit && !host.error && !host.vm.dev[0x0f]) {
        uint32_t now = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
        uint32_t elapsed = now - last;
        last = now;
        if (elapsed > hz / 4u) elapsed = hz / 4u;
        phase += elapsed * 60u;
        while (phase >= hz && !host.error && !host.vm.dev[0x0f]) {
            phase -= hz;
            screen_frame();
        }
        if (host.error || host.vm.dev[0x0f]) break;
        keyboard_poll(&quit);
        if (quit || host.error) break;
        audio_fill();
        if (host.error) break;
        if (sgc.dev && (host.screen_dirty || host.render_active)) {
            fail(cpt_sgc_flush(&sgc));
            fail(render_some());
        }
        out_flush();
        err_flush();
        if (host.vm.dev[0x0f]) break;
        fail(fnd_sys_sleep(1));
    }

    int32_t code = host.vm.dev[0x0f] & 0x7f;
    if (!host.error) render_finish();
    cleanup();
    if (host.error) return cmd_report("uxn", rom, host.error);
    return code;
}

CMD_MAIN(uxn)
