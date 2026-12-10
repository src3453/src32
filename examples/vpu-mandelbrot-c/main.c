/* Mandelbrot set: CPU versus VPU, and the VPU at reduced precision (bare-metal C).
 *
 * The same 320x240 picture is rendered three times:
 *   plane A  CPU, Q12 fixed point (the LLVM toolchain has no floating point)
 *   plane B  VPU fragment shader (shaders/mandel.fsh), binary32
 *   plane C  the same shader uploaded in FP16 mode (10-bit mantissa, spec_VPU §11.4)
 * All use the same 64-entry palette, so the planes can be compared pixel by pixel
 * against the binary32 one.
 *
 * Each render is timed with two clocks:
 *   model  PeC timer 0, 48 MHz system clock. The VPU only takes time here with
 *          `gpu_timing: rtl` (doc/spec_gpu_timing.md); without it a draw is instant.
 *   host   RTC in REALTIME mode, the wall clock of the machine running the emulator
 */
#include <cpt32/irqc.h>
#include <cpt32/mmio.h>
#include <cpt32/print.h>
#include <cpt32/vpu.h>
#include <stdint.h>

#define VDP_ENABLE 0x80000000u
#define VDP_MODE 0x80000001u
#define VDP_BORDER 0x80000003u
#define VPU_DISPLAY_BASE 0x8003001Cu
#define VPU_OUTPUT_GP 0x80030014u
#define SGC_CONTROL 0x80010004u
#define SGC_FIFO_DATA 0x80010020u
#define SGC_FIFO_STATUS 0x80010024u
#define SGC_SET_COLOR 0x01000000u
#define SGC_RECT 0x11000000u
#define SGC_GLYPH 0x13000000u
#define COLOR_BLACK 0u
#define COLOR_WHITE 63u
#define TIMER_ENABLE 0x80040184u
#define TIMER0_CTRL 0x80040400u
#define TIMER0_COUNT_LO 0x80040408u
#define RTC_CTRL 0x80040200u
#define RTC_SECONDS_LO 0x80040208u
#define RTC_SUBSEC 0x80040210u
#define VRAM(off) (*(volatile uint32_t *)(uintptr_t)(0x10000000u + (off)))

#define WIDTH 320u
#define HEIGHT 240u
#define COLOR_A 0x400000u
#define COLOR_B 0x784000u
#define COLOR_C 0x580000u
#define DEPTH_BASE 0x52C000u
#define PALETTE_BASE 0x700000u
#define QUAD_VERTICES 0x701000u

#define STAGE_FP16 0x10u /* precision field of the SHADER_UPLOAD stage word */
#define MAX_ITER 63 /* same as the "loop 63" in mandel.fsh */
/* The views, in Q12. Every pixel centre is exact both in Q12 and in binary32, so
 * the CPU and the shader iterate on identical values of c. */
typedef struct {
  int32_t x0, y0, step; /* step is even, so step/2 is exact too */
  const char *name;
} view_t;

static const view_t views[2] = {
    {-9216, -4800, 40, "full set"},          /* (-2.25, -1.17), 3.125 x 2.34 */
    {-7536, -240, 2, "zoom x20 at -1.76"},   /* 0.156 x 0.117: FP16 turns blocky */
};

static const uint32_t vs_code[] =
#include "quad_vsh.inc"
;
static const uint32_t fs_code[] =
#include "mandel_fsh.inc"
;

enum { VS_QUAD = 1, FS_MANDEL, FS_MANDEL_FP16, TEXTURE_PALETTE };

static uint32_t palette[64];

/* v / 2^shift as binary32 bits. */
static uint32_t q(int32_t v, int shift) {
  uint32_t sign = 0, m;
  int e = 127 + 23 - shift;
  if (v == 0)
    return 0;
  if (v < 0) {
    sign = 0x80000000u;
    m = (uint32_t)(-v);
  } else {
    m = (uint32_t)v;
  }
  while (m >= (1u << 24)) {
    m >>= 1;
    e++;
  }
  while (m < (1u << 23)) {
    m <<= 1;
    e--;
  }
  return sign | ((uint32_t)e << 23) | (m & 0x7FFFFFu);
}

static void command(uint32_t op, uint32_t n, const uint32_t *payload) {
  vpu_emit(vpu_command_word(op, n));
  for (uint32_t i = 0; i < n; i++)
    vpu_emit(payload[i]);
}

/* code[0] is the stage word, code[1] the instruction count. */
static void upload_shader(uint32_t id, const uint32_t *code, uint32_t precision) {
  uint32_t count = code[1];
  vpu_emit(vpu_command_word(VPU_SHADER_UPLOAD, 3u + count * 4u));
  vpu_emit(id);
  vpu_emit(code[0] | precision);
  for (uint32_t i = 1; i < 2u + count * 4u; i++)
    vpu_emit(code[i]);
}

static void set_const(uint32_t stage, uint32_t first, const uint32_t *words) {
  vpu_emit(vpu_command_word(VPU_SET_CONST, 7u));
  vpu_emit(stage);
  vpu_emit(first);
  vpu_emit(1);
  for (uint32_t i = 0; i < 4u; i++)
    vpu_emit(words[i]);
}

/* Black inside the set, a three-phase triangle wave outside. */
static uint32_t triangle(uint32_t t) {
  t &= 63u;
  return (t < 32u ? t : 63u - t) * 8u;
}

static void build_palette(void) {
  for (uint32_t i = 0; i < 64u; i++) {
    uint32_t t = i * 3u;
    uint32_t r = triangle(t), g = triangle(t + 12u), b = triangle(t + 28u);
    palette[i] = i == MAX_ITER ? 0x000000FFu : (r << 24) | (g << 16) | (b << 8) | 0xFFu;
    VRAM(PALETTE_BASE + i * 4u) = palette[i];
  }
}

static void render_cpu(uint32_t base, const view_t *v) {
  int32_t cy = v->y0 + v->step / 2;
  for (uint32_t py = 0; py < HEIGHT; py++, cy += v->step) {
    int32_t cx = v->x0 + v->step / 2;
    uint32_t at = base + py * WIDTH * 4u;
    for (uint32_t px = 0; px < WIDTH; px++, cx += v->step, at += 4u) {
      int32_t x = 0, y = 0;
      uint32_t n = 0;
      while (n < MAX_ITER) {
        int32_t x2 = x * x, y2 = y * y; /* Q24 */
        if (x2 + y2 >= (4 << 24))
          break;
        int32_t xy = x * y;
        x = ((x2 - y2) >> 12) + cx;
        y = (xy >> 11) + cy;
        n++;
      }
      VRAM(at) = palette[n];
    }
  }
}

static void init_vpu(void) {
  /* Full-screen strip. */
  static const int8_t corner[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
  for (uint32_t i = 0; i < 4u; i++) {
    VRAM(QUAD_VERTICES + i * 8u) = q(corner[i][0], 0);
    VRAM(QUAD_VERTICES + i * 8u + 4u) = q(corner[i][1], 0);
  }
  upload_shader(VS_QUAD, vs_code, 0);
  upload_shader(FS_MANDEL, fs_code, 0);
  upload_shader(FS_MANDEL_FP16, fs_code, STAGE_FP16);

  uint32_t vs[4] = {0, 0, q(1, 1), q(1, 0)};
  set_const(VPU_STAGE_VS, 0, vs);
  uint32_t k[4] = {0, q(1, 0), q(4, 0), q(1, 6)};
  set_const(VPU_STAGE_FS, 1, k);
  uint32_t tex[4] = {q(1, 7), q(1, 1), 0, 0};
  set_const(VPU_STAGE_FS, 2, tex);

  uint32_t texture[6] = {TEXTURE_PALETTE, PALETTE_BASE, VPU_TEXTURE_RGBA8888, 64, 1, 1};
  command(VPU_SET_TEXTURE, 6, texture);
  uint32_t sampler[3] = {0, TEXTURE_PALETTE, VPU_SAMPLER_WRAP(VPU_WRAP_CLAMP, VPU_WRAP_CLAMP)};
  command(VPU_SET_SAMPLER, 3, sampler);
}

static void render_vpu(uint32_t base, uint32_t fs) {
  uint32_t target[6] = {base, DEPTH_BASE, WIDTH, HEIGHT, WIDTH * 4u, WIDTH * 4u};
  vpu_set_target(target);
  vpu_set_color_depth(VPU_COLOR_RGB888); /* no dithering: same bytes as the CPU */
  vpu_clear(3u, 0u, 0x3F800000u);
  uint32_t ids[2] = {VS_QUAD, fs};
  command(VPU_SET_SHADER, 2, ids);
  uint32_t layout[5] = {8, 1, 0, VPU_ATTR_F32(2), 0};
  command(VPU_SET_ATTR_LAYOUT, 5, layout);
  uint32_t draw[5] = {QUAD_VERTICES, 4, VPU_NO_ID, 0, VPU_TOPOLOGY_STRIP};
  command(VPU_DRAW_V2, 5, draw);
  vpu_wait_idle();
}

static void set_view(const view_t *v) {
  uint32_t c[4] = {q(v->x0, 12), q(v->y0, 12), q(v->step, 12), 0};
  set_const(VPU_STAGE_FS, 0, c);
}

/* ---- clocks ---------------------------------------------------------- */

typedef struct {
  uint32_t cycles;
  uint32_t sec;
  uint32_t nsec;
} stamp;

static stamp now(void) {
  stamp s;
  s.cycles = CPT32_MMIO32(TIMER0_COUNT_LO);
  do {
    s.sec = CPT32_MMIO32(RTC_SECONDS_LO);
    s.nsec = CPT32_MMIO32(RTC_SUBSEC);
  } while (s.sec != CPT32_MMIO32(RTC_SECONDS_LO));
  return s;
}

typedef struct {
  uint32_t model_us;
  uint32_t host_us;
} timing;

/* Good for renders shorter than 89 s (32-bit cycle count). */
static timing elapsed(stamp a, stamp b) {
  timing t;
  t.model_us = (b.cycles - a.cycles) / 48u;
  t.host_us = (b.sec - a.sec) * 1000000u + b.nsec / 1000u - a.nsec / 1000u;
  return t;
}

/* ---- text ------------------------------------------------------------
 * The VPU plane covers the PCG layer, so the text goes into the SGC overlay
 * (GP1, above the VPU, which main() moves to GP0). */

static uint32_t text_x, text_y, uart_off;

/* With gpu_timing the SGC takes time too, and drops words when its FIFO is full. */
static void sgc(uint32_t word) {
  while ((CPT32_MMIO32(SGC_FIFO_STATUS) & 0xFFFFu) == 0u) {
  }
  CPT32_MMIO32(SGC_FIFO_DATA) = word;
}

/* Black out one 16-pixel text row and move there. */
static void new_row(uint32_t y) {
  sgc(SGC_SET_COLOR | COLOR_BLACK);
  sgc(SGC_RECT);
  sgc(0);
  sgc(y);
  sgc(WIDTH);
  sgc(y + 16u);
  sgc(SGC_SET_COLOR | COLOR_WHITE);
  text_x = 0;
  text_y = y;
  if (!uart_off)
    print_prn("\r\n");
}

static void say(const char *s) {
  if (!uart_off)
    print_prn(s);
  for (; *s; s++, text_x += 8u) {
    sgc(SGC_GLYPH);
    sgc((uint8_t)*s);
    sgc(text_x);
    sgc(text_y);
  }
}

static void say_uint(uint32_t v, uint32_t width) {
  char buf[12];
  uint32_t n = 11;
  buf[n] = 0;
  do {
    buf[--n] = (char)('0' + v % 10u);
    v /= 10u;
  } while (v);
  while (11u - n < width)
    buf[--n] = ' ';
  say(buf + n);
}

/* microseconds as milliseconds with 3 decimals */
static void say_ms(uint32_t us) {
  say_uint(us / 1000u, 6);
  say(".");
  uint32_t f = us % 1000u;
  say(f < 10u ? "00" : f < 100u ? "0" : "");
  say_uint(f, 0);
}

static void say_ratio(uint32_t cpu, uint32_t vpu) {
  if (vpu == 0) {
    say("    -");
    return;
  }
  uint32_t x10 = cpu >= 400000000u ? cpu / (vpu / 10u + 1u) : cpu * 10u / vpu;
  say_uint(x10 / 10u, 5);
  say(".");
  say_uint(x10 % 10u, 0);
  say("x");
}

static uint32_t differing_pixels(uint32_t a, uint32_t b) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < WIDTH * HEIGHT; i++)
    n += VRAM(a + i * 4u) != VRAM(b + i * 4u);
  return n;
}

static void report(const view_t *v, const timing *t, uint32_t cpu_differs, uint32_t fp16_differs) {
  new_row(0);
  say("          CPU  VPU FP32  VPU FP16");
  new_row(16);
  say("model ms");
  for (uint32_t i = 0; i < 3u; i++)
    say_ms(t[i].model_us);
  new_row(32);
  say("host ms ");
  for (uint32_t i = 0; i < 3u; i++)
    say_ms(t[i].host_us);
  new_row(48);
  say("pixels differing from VPU FP32:");
  new_row(64);
  say("CPU ");
  say_uint(cpu_differs, 0);
  say("  FP16 ");
  say_uint(fp16_differs, 0);
  say(" /76800");
  new_row(96);
  say("view: ");
  say(v->name);
  new_row(80);
  if (t[1].model_us < 1000u) {
    say("gpu_timing is off: VPU is instant");
  } else {
    say("CPU/VPU FP32 (model):");
    say_ratio(t[0].model_us, t[1].model_us);
  }
  if (!uart_off)
    print_prn("\r\n");
}

/* Makes the whole overlay transparent again. */
static void clear_text(void) {
  CPT32_MMIO32(SGC_CONTROL) = 3u; /* enable | soft reset */
  CPT32_MMIO32(SGC_CONTROL) = 1u;
}

static void wait_frames(uint32_t n) {
  while (n--)
    irqc_wait_vsync();
}

static void show(uint32_t base) {
  irqc_wait_vsync();
  CPT32_MMIO32(VPU_DISPLAY_BASE) = base;
}

int main(void) {
  irqc_init();
  CPT32_MMIO8(VDP_ENABLE) = 1;
  CPT32_MMIO8(VDP_MODE) = 0;
  CPT32_MMIO8(VDP_BORDER) = 0;
  CPT32_MMIO32(SGC_CONTROL) = 1u;
  CPT32_MMIO32(VPU_OUTPUT_GP) = 0u;

  uint32_t need = VPU_CAPS_SHADER | VPU_CAPS_VSI2 | VPU_CAPS_RGB888 | VPU_CAPS_FP16;
  if ((CPT32_MMIO32(VPU_CAPS) & need) != need) {
    new_row(0);
    say("This VPU has no VSIv2 shaders.");
    for (;;) {
    }
  }
  irqc_ack(1);
  irqc_enable(1);

  CPT32_MMIO32(RTC_CTRL) = 5u;     /* ENABLE | REALTIME */
  CPT32_MMIO32(TIMER_ENABLE) = 1u;
  CPT32_MMIO32(TIMER0_CTRL) = 0x16u; /* free running | ENABLE | RESET */

  build_palette();
  init_vpu();
  static const uint32_t plane[3] = {COLOR_A, COLOR_B, COLOR_C};
  static const char *const name[3] = {"CPU (Q12 fixed)", "VPU FP32", "VPU FP16"};

  /* Each view: render three times, five seconds of results, then the pictures
   * alone, in turn. */
  for (uint32_t n = 0;; n ^= 1u) {
    const view_t *v = &views[n];
    timing t[3];
    stamp from;

    clear_text();
    for (uint32_t i = 0; i < WIDTH * HEIGHT; i++)
      VRAM(COLOR_A + i * 4u) = 0x000000FFu;
    show(COLOR_A); /* the CPU picture appears line by line */
    new_row(224);
    say("CPU rendering...");
    from = now();
    render_cpu(COLOR_A, v);
    t[0] = elapsed(from, now());

    set_view(v);
    new_row(224);
    say("VPU FP32 rendering...");
    from = now();
    render_vpu(COLOR_B, FS_MANDEL);
    t[1] = elapsed(from, now());

    new_row(224);
    say("VPU FP16 rendering...");
    from = now();
    render_vpu(COLOR_C, FS_MANDEL_FP16);
    t[2] = elapsed(from, now());

    uint32_t cpu_differs = differing_pixels(COLOR_A, COLOR_B);
    uint32_t fp16_differs = differing_pixels(COLOR_C, COLOR_B);

    clear_text();
    show(COLOR_B);
    report(v, t, cpu_differs, fp16_differs);
    wait_frames(300);
    for (uint32_t i = 0; i < 6u; i++) {
      clear_text();
      new_row(224);
      say(name[i % 3u]);
      show(plane[i % 3u]);
      wait_frames(120);
    }
    if (n == 1u)
      uart_off = 1;
  }
}
