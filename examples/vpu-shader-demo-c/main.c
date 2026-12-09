/* VPU v2 custom shader demo (bare-metal C).
 *
 * Three programmable passes per frame, all shaders in shaders/*.{vsh,fsh}:
 *   1. plasma  - procedural fragment shader on a full-screen quad (no texture)
 *   2. blob    - vertex shader inflates a sphere with a travelling wave; the fragment
 *                shader does cel shading, lump-height colouring and a rim light
 *   3. ribbons - vertex shader waves a triangle strip; additive blending
 *
 * The LLVM toolchain has no floating-point arithmetic, so the CPU works in
 * fixed point and hands the VPU binary32 bit patterns (q()). All the per-pixel and
 * per-vertex floating-point work is done by the shaders.
 */
#include <cpt32/irqc.h>
#include <cpt32/mmio.h>
#include <cpt32/vpu.h>
#include <stdint.h>

#define VDP_ENABLE 0x80000000u
#define VDP_MODE 0x80000001u
#define VDP_BORDER 0x80000003u
#define VPU_DISPLAY_BASE 0x8003001Cu
#define VRAM(off) (*(volatile uint32_t *)(uintptr_t)(0x10000000u + (off)))
#define VRAM16(off) (*(volatile uint16_t *)(uintptr_t)(0x10000000u + (off)))

static const uint32_t vs_plasma_code[] =
#include "plasma_vsh.inc"
;
static const uint32_t fs_plasma_code[] =
#include "plasma_fsh.inc"
;
static const uint32_t vs_blob_code[] =
#include "blob_vsh.inc"
;
static const uint32_t fs_toon_code[] =
#include "toon_fsh.inc"
;
static const uint32_t vs_ribbon_code[] =
#include "ribbon_vsh.inc"
;
static const uint32_t fs_ribbon_code[] =
#include "ribbon_fsh.inc"
;

enum { VS_PLASMA = 1, FS_PLASMA, VS_BLOB, FS_TOON, VS_RIBBON, FS_RIBBON };

#define WIDTH 320u
#define HEIGHT 240u
#define COLOR_A 0x400000u
#define COLOR_B 0x784000u
#define DEPTH_BASE 0x52C000u
#define QUAD_VERTICES 0x700000u
#define SPHERE_VERTICES 0x701000u
#define SPHERE_INDICES 0x704000u
#define RIBBON_VERTICES 0x706000u

#define RINGS 14u
#define SEGMENTS 24u
#define SPHERE_VERTEX_COUNT ((RINGS + 1u) * (SEGMENTS + 1u))
#define SPHERE_INDEX_COUNT (RINGS * SEGMENTS * 6u)
#define RIBBON_STEPS 48u
#define RIBBON_VERTEX_COUNT ((RIBBON_STEPS + 1u) * 2u)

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

/* sin over 1024 units per turn, Q15. Bhaskara's approximation, about 0.2% error. */
static int32_t sin_q15(int32_t a) {
  uint32_t x = (uint32_t)a & 1023u;
  int neg = x >= 512u;
  uint32_t h = neg ? x - 512u : x;
  uint32_t u = h * (512u - h);
  int32_t r = (int32_t)((u << 15) / (81920u - (u >> 2)));
  return neg ? -r : r;
}
static int32_t cos_q15(int32_t a) { return sin_q15(a + 256); }
/* Q15 x Q15; both operands stay below 2^16 so the product fits in 32 bits. */
static int32_t mul15(int32_t a, int32_t b) { return (a * b) >> 15; }

static void command(uint32_t op, uint32_t n, const uint32_t *payload) {
  vpu_emit(vpu_command_word(op, n));
  for (uint32_t i = 0; i < n; i++)
    vpu_emit(payload[i]);
}

static void upload_shader(uint32_t id, const uint32_t *code) {
  uint32_t count = code[1];
  vpu_emit(vpu_command_word(VPU_SHADER_UPLOAD, 3u + count * 4u));
  vpu_emit(id);
  for (uint32_t i = 0; i < 2u + count * 4u; i++)
    vpu_emit(code[i]);
}

static void set_const(uint32_t stage, uint32_t first, uint32_t vectors, const uint32_t *words) {
  vpu_emit(vpu_command_word(VPU_SET_CONST, 3u + vectors * 4u));
  vpu_emit(stage);
  vpu_emit(first);
  vpu_emit(vectors);
  for (uint32_t i = 0; i < vectors * 4u; i++)
    vpu_emit(words[i]);
}

static void select_shaders(uint32_t vs, uint32_t fs) {
  uint32_t ids[2] = {vs, fs};
  command(VPU_SET_SHADER, 2, ids);
}

static void draw(uint32_t vertex_base, uint32_t vertices, uint32_t index_base, uint32_t indices,
                 uint32_t topology) {
  uint32_t p[5] = {vertex_base, vertices, index_base, indices, topology};
  command(VPU_DRAW_V2, 5, p);
}

static void layout_xy(void) {
  uint32_t p[5] = {8, 1, 0, VPU_ATTR_F32(2), 0};
  command(VPU_SET_ATTR_LAYOUT, 5, p);
}

static void layout_position_normal(void) {
  uint32_t p[8] = {24, 2, 0, VPU_ATTR_F32(3), 0, 1, VPU_ATTR_F32(3), 12};
  command(VPU_SET_ATTR_LAYOUT, 8, p);
}

static void blend(uint32_t enable) {
  uint32_t eq = VPU_BLEND_EQUATION(VPU_BLEND_ONE, VPU_BLEND_ONE, VPU_BLEND_ADD);
  uint32_t p[4] = {enable, eq, eq, 0};
  command(VPU_SET_BLEND, 4, p);
}

static void set_target(uint32_t color) {
  uint32_t p[6] = {color, DEPTH_BASE, WIDTH, HEIGHT, WIDTH * 4u, WIDTH * 4u};
  vpu_set_target(p);
}

static void put_vertex2(uint32_t base, uint32_t i, uint32_t x, uint32_t y) {
  VRAM(base + i * 8u) = x;
  VRAM(base + i * 8u + 4u) = y;
}

static void build_geometry(void) {
  /* Full-screen strip. */
  put_vertex2(QUAD_VERTICES, 0, q(-1, 0), q(1, 0));
  put_vertex2(QUAD_VERTICES, 1, q(1, 0), q(1, 0));
  put_vertex2(QUAD_VERTICES, 2, q(-1, 0), q(-1, 0));
  put_vertex2(QUAD_VERTICES, 3, q(1, 0), q(-1, 0));

  /* Unit sphere: the position doubles as the normal. */
  for (uint32_t i = 0; i <= RINGS; i++) {
    int32_t phi = (int32_t)(i * 512u / RINGS);
    int32_t sp = sin_q15(phi), cp = cos_q15(phi);
    for (uint32_t j = 0; j <= SEGMENTS; j++) {
      int32_t theta = (int32_t)(j * 1024u / SEGMENTS);
      uint32_t at = SPHERE_VERTICES + (i * (SEGMENTS + 1u) + j) * 24u;
      uint32_t x = q(mul15(sp, cos_q15(theta)), 15);
      uint32_t y = q(cp, 15);
      uint32_t z = q(mul15(sp, sin_q15(theta)), 15);
      VRAM(at) = x; VRAM(at + 4) = y; VRAM(at + 8) = z;
      VRAM(at + 12) = x; VRAM(at + 16) = y; VRAM(at + 20) = z;
    }
  }
  uint32_t n = 0;
  for (uint32_t i = 0; i < RINGS; i++) {
    for (uint32_t j = 0; j < SEGMENTS; j++) {
      uint16_t a = (uint16_t)(i * (SEGMENTS + 1u) + j);
      uint16_t b = (uint16_t)(a + 1u);
      uint16_t c = (uint16_t)(a + SEGMENTS + 1u);
      uint16_t d = (uint16_t)(c + 1u);
      uint16_t tri[6] = {a, c, b, b, c, d};
      for (uint32_t k = 0; k < 6; k++)
        VRAM16(SPHERE_INDICES + 2u * n++) = tri[k];
    }
  }

  /* Ribbon strip: (x, -1), (x, +1) pairs. */
  for (uint32_t i = 0; i <= RIBBON_STEPS; i++) {
    uint32_t x = q(((int32_t)i * 2 - (int32_t)RIBBON_STEPS) * 65536 / (int32_t)RIBBON_STEPS, 16);
    put_vertex2(RIBBON_VERTICES, 2u * i, x, q(-1, 0));
    put_vertex2(RIBBON_VERTICES, 2u * i + 1u, x, q(1, 0));
  }
}

static void init_shaders(void) {
  upload_shader(VS_PLASMA, vs_plasma_code);
  upload_shader(FS_PLASMA, fs_plasma_code);
  upload_shader(VS_BLOB, vs_blob_code);
  upload_shader(FS_TOON, fs_toon_code);
  upload_shader(VS_RIBBON, vs_ribbon_code);
  upload_shader(FS_RIBBON, fs_ribbon_code);

  /* Constants that never change. Each program owns its own registers, because the
   * constant bank is shared by every program of a stage. */
  uint32_t vs_plasma[4] = {0, 0, q(32440, 15), q(1, 0)};            /* c40: depth 0.99, w 1 */
  set_const(VPU_STAGE_VS, 40, 1, vs_plasma);

  uint32_t vs_blob[4] = {q(1, 0), q(2, 0), q(-1, 0), q(3, 0)};      /* c9 */
  set_const(VPU_STAGE_VS, 9, 1, vs_blob);

  uint32_t vs_ribbon[4 * 2] = {q(1, 0), q(1, 1), 0, q(1, 0),        /* c21 */
                               q(2, 0), q(-1, 0), q(3, 0), 0};      /* c22 */
  set_const(VPU_STAGE_VS, 21, 2, vs_ribbon);

  uint32_t fs_plasma[4 * 4] = {
      q(1365, 16), q(1638, 16), q(1024, 16), q(839, 24),            /* c10: frequencies per pixel */
      0, 0, 0, 0,                                                   /* c11: phases (per frame) */
      q(160, 0), q(120, 0), 0, 0,                                   /* c12: centre */
      0, 0, 0, 0};                                                  /* c13: zero */
  set_const(VPU_STAGE_FS, 10, 4, fs_plasma);
  uint32_t fs_plasma_k[4] = {q(2, 0), q(-1, 0), q(1, 2), q(1, 0)};  /* c14 */
  set_const(VPU_STAGE_FS, 14, 1, fs_plasma_k);

  uint32_t toon[4 * 6] = {
      q(-13760, 15), q(20644, 15), q(21627, 15), 0,                 /* c0: light dir (-.42, .63, .66) */
      0, q(13107, 15), q(26214, 15), 0,                             /* c1: band thresholds */
      q(6554, 15), q(13107, 15), 0, q(1, 0),                        /* c2 */
      q(24576, 15), q(16384, 15), 0, 0,                             /* c3: rim */
      q(5000, 15), q(9000, 15), q(26000, 15), q(1, 0),              /* c4: valley colour */
      q(32000, 15), q(14000, 15), q(8000, 15), q(1, 0)};            /* c5: crest colour */
  set_const(VPU_STAGE_FS, 0, 6, toon);

  uint32_t ribbon_fs[4] = {q(1, 0), 0, 0, 0};                       /* c21 */
  set_const(VPU_STAGE_FS, 21, 1, ribbon_fs);
}

/* Q15 rotation matrix rows for yaw `a` then pitch `b` (1024 units per turn). */
static void blob_constants(int32_t yaw, int32_t pitch, int32_t amplitude, uint32_t phase) {
  int32_t c = cos_q15(yaw), s = sin_q15(yaw), cb = cos_q15(pitch), sb = sin_q15(pitch);
  int32_t r[3][3] = {{c, 0, s},
                     {mul15(sb, s), cb, -mul15(sb, c)},
                     {-mul15(cb, s), sb, mul15(cb, c)}};
  /* Camera 3.4 away, focus 1.5 (x, 4:3) and 2 (y), near 1, far 20:
   * depth = A * z_view + B with A = B = -20/19, so z_clip.w = 3.4 * 1.0526 - 1.0526. */
  const int32_t A = -34492;                                         /* -1.0526 in Q15 */
  const int32_t depth_w = 82784;                                    /*  2.5263 in Q15 */
  const int32_t distance = 111411;                                  /*  3.4    in Q15 */
  uint32_t m[4 * 7];
  for (int i = 0; i < 3; i++) {
    m[0 + i] = q((r[0][i] * 3) >> 1, 15);
    m[4 + i] = q(r[1][i] * 2, 15);
    m[8 + i] = q(mul15(r[2][i], A), 15);
    m[12 + i] = q(-r[2][i], 15);
    m[16 + i] = q(r[0][i], 15);
    m[20 + i] = q(r[1][i], 15);
    m[24 + i] = q(r[2][i], 15);
  }
  m[3] = 0;
  m[7] = 0;
  m[11] = q(depth_w, 15);
  m[15] = q(distance, 15);
  m[19] = m[23] = m[27] = 0;
  set_const(VPU_STAGE_VS, 0, 7, m);

  uint32_t amp[4] = {q(amplitude, 15), 0, 0, 0};                    /* c8 */
  set_const(VPU_STAGE_VS, 8, 1, amp);
  uint32_t wave[4] = {q(98304, 16), q(144179, 16), q(72090, 16), q((int32_t)phase, 16)}; /* c10 */
  set_const(VPU_STAGE_VS, 10, 1, wave);
}

static void ribbon(uint32_t r, uint32_t g, uint32_t b, uint32_t phase, uint32_t freq_q16) {
  uint32_t vs[4] = {q((int32_t)freq_q16, 16), q((int32_t)phase, 16), q(29491, 15), q(2949, 15)};
  uint32_t fs[4] = {q((int32_t)r, 15), q((int32_t)g, 15), q((int32_t)b, 15), 0};
  set_const(VPU_STAGE_VS, 20, 1, vs);
  set_const(VPU_STAGE_FS, 20, 1, fs);
  draw(RIBBON_VERTICES, RIBBON_VERTEX_COUNT, VPU_NO_ID, 0, VPU_TOPOLOGY_STRIP);
}

int main(void) {
  irqc_init();
  CPT32_MMIO8(VDP_ENABLE) = 1;
  CPT32_MMIO8(VDP_MODE) = 0;
  CPT32_MMIO8(VDP_BORDER) = 0;
  if ((CPT32_MMIO32(VPU_CAPS) & (VPU_CAPS_SHADER | VPU_CAPS_BLEND)) != (VPU_CAPS_SHADER | VPU_CAPS_BLEND)) {
    CPT32_MMIO8(VDP_BORDER) = 4; /* no VPU v2 */
    for (;;) {
    }
  }
  irqc_ack(1);
  irqc_enable(1);

  build_geometry();
  init_shaders();

  uint32_t back = COLOR_B;
  uint32_t t = 0;
  int32_t yaw = 0, pitch = 64;
  for (;;) {
    set_target(back);
    vpu_set_state(3u, 1u);
    vpu_set_state(5u, 1u);
    blend(0);
    vpu_clear(3u, 0u, 0x3F800000u);

    /* 1. plasma */
    uint32_t phase[4] = {q((int32_t)((t * 600u) & 0xFFFFu), 16), q((int32_t)((t * 900u) & 0xFFFFu), 16),
                         q((int32_t)((t * 450u) & 0xFFFFu), 16), q((int32_t)((t * 1500u) & 0xFFFFu), 16)};
    set_const(VPU_STAGE_FS, 11, 1, phase);
    select_shaders(VS_PLASMA, FS_PLASMA);
    layout_xy();
    draw(QUAD_VERTICES, 4, VPU_NO_ID, 0, VPU_TOPOLOGY_STRIP);

    /* 2. lumpy toon sphere */
    int32_t amplitude = 6000 + (sin_q15((int32_t)(t * 9u)) >> 3);
    blob_constants(yaw, pitch, amplitude, (t * 1100u) & 0xFFFFu);
    select_shaders(VS_BLOB, FS_TOON);
    layout_position_normal();
    draw(SPHERE_VERTICES, SPHERE_VERTEX_COUNT, SPHERE_INDICES, SPHERE_INDEX_COUNT, VPU_TOPOLOGY_LIST);

    /* 3. additive ribbons over everything */
    vpu_set_state(3u, 0u);
    blend(1);
    select_shaders(VS_RIBBON, FS_RIBBON);
    layout_xy();
    ribbon(3000, 26000, 32000, (t * 1800u) & 0xFFFFu, 78643u);
    ribbon(32000, 6000, 22000, (0x10000u - ((t * 1300u) & 0xFFFFu)) & 0xFFFFu, 98304u);

    vpu_wait_idle();
    irqc_wait_vsync();
    CPT32_MMIO32(VPU_DISPLAY_BASE) = back;
    back = back == COLOR_A ? COLOR_B : COLOR_A;
    yaw += 5;
    pitch += 3;
    t++;
  }
}
