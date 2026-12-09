/* VPU v2 shadow-mapping demo (bare-metal C).
 *
 * Two passes per frame, all shaders in shaders/*.{vsh,fsh}:
 *   1. depth   - render the occluders from the light into a 512x512 RGBA8888
 *                target. The fragment shader splits the light-space depth into
 *                an exact 8-bit high part (alpha, which is not RGB555
 *                quantized) and a 5-bit fraction (R), so the colour target
 *                doubles as a depth texture.
 *   2. scene   - render the ground and the same boxes from the camera. The
 *                fragment shader reprojects each fragment with the light MVP,
 *                samples the packed depth with a 2x2 PCF kernel, and shades
 *                the fragment with Lambert lighting and a checker-board ground.
 *                A normal offset plus a small depth bias removes self-shadow
 *                acne on the lit faces.
 *
 * The LLVM/SRC32 toolchain has no floating point, so every matrix and world
 * coordinate is Q10 fixed point. Only the VPU FIFO receives binary32 bit
 * patterns (q()). The light orbits the scene, so the shadow map is rebuilt
 * every frame.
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

static const uint32_t vs_depth_code[] =
#include "depth_vsh.inc"
;
static const uint32_t fs_depth_code[] =
#include "depth_fsh.inc"
;
static const uint32_t vs_scene_code[] =
#include "scene_vsh.inc"
;
static const uint32_t fs_scene_code[] =
#include "scene_fsh.inc"
;

enum { VS_SCENE = 1, FS_SCENE, VS_DEPTH, FS_DEPTH };

#define WIDTH 320u
#define HEIGHT 240u

/* 8 MiB VRAM, everything after the 4 MiB VDP/PCG region:
 *   0x400000  shadow colour (256x256 RGBA8888) = the sampled depth texture
 *   0x440000  shadow depth  (256x256 binary32)
 *   0x480000  main colour A (320x240)
 *   0x4CB000  main colour B
 *   0x518000  main depth
 *   0x700000  geometry
 */
#define SHADOW_SIZE 512u
#define SHADOW_COLOR 0x400000u
#define SHADOW_DEPTH 0x500000u
#define MAIN_A 0x600000u
#define MAIN_B 0x6E1000u
#define MAIN_DEPTH 0x72C000u
#define GROUND_VERTICES 0x780000u
#define GROUND_INDICES 0x780080u
#define BOX_VERTICES 0x781000u
#define BOX_INDICES 0x784000u
#define SHADOW_TEXTURE 1u

#define FIX 1024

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

/* sin over 1024 units per turn, Q15. Bhaskara's approximation. */
static int32_t sin_q15(int32_t a) {
  uint32_t x = (uint32_t)a & 1023u;
  int neg = x >= 512u;
  uint32_t h = neg ? x - 512u : x;
  uint32_t u = h * (512u - h);
  int32_t r = (int32_t)((u << 15) / (81920u - (u >> 2)));
  return neg ? -r : r;
}
static int32_t cos_q15(int32_t a) { return sin_q15(a + 256); }

static uint32_t isqrt(uint32_t n) {
  uint32_t res = 0, bit = 1u << 30;
  while (bit > n)
    bit >>= 2;
  while (bit) {
    if (n >= res + bit) {
      n -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return res;
}

static int32_t fdot3(const int32_t *a, const int32_t *b) {
  return (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) >> 10;
}

static void cross3(int32_t *o, const int32_t *a, const int32_t *b) {
  o[0] = (a[1] * b[2] - a[2] * b[1]) >> 10;
  o[1] = (a[2] * b[0] - a[0] * b[2]) >> 10;
  o[2] = (a[0] * b[1] - a[1] * b[0]) >> 10;
}

static void normalize(int32_t *v) {
  uint32_t n = (uint32_t)(v[0] * v[0]) + (uint32_t)(v[1] * v[1]) +
               (uint32_t)(v[2] * v[2]);
  uint32_t len = isqrt(n);
  int i;
  if (!len) {
    v[0] = v[1] = v[2] = 0;
    return;
  }
  for (i = 0; i < 3; i++)
    v[i] = (int32_t)(((int32_t)v[i] << 10) / (int32_t)len);
}

static void mat4_mul(int32_t o[4][4], const int32_t a[4][4],
                     const int32_t b[4][4]) {
  int r, c, k;
  for (r = 0; r < 4; r++) {
    for (c = 0; c < 4; c++) {
      int32_t s = 0;
      for (k = 0; k < 4; k++)
        s += a[r][k] * b[k][c];
      o[r][c] = s >> 10;
    }
  }
}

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

static void set_const(uint32_t stage, uint32_t first, uint32_t vectors,
                      const uint32_t *words) {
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

static void draw(uint32_t vertex_base, uint32_t vertices, uint32_t index_base,
                 uint32_t indices) {
  uint32_t p[5] = {vertex_base, vertices, index_base, indices,
                   VPU_TOPOLOGY_LIST};
  command(VPU_DRAW_V2, 5, p);
}

/* stride 28: position F32x3, normal F32x3, colour U8Nx4 */
static void layout_scene(void) {
  uint32_t p[11] = {28, 3, 0, VPU_ATTR_F32(3), 0, 1, VPU_ATTR_F32(3), 12,
                    2, VPU_ATTR_U8N(4), 24};
  command(VPU_SET_ATTR_LAYOUT, 11, p);
}

static void set_target(uint32_t color, uint32_t depth, uint32_t w, uint32_t h) {
  uint32_t p[6] = {color, depth, w, h, w * 4u, w * 4u};
  vpu_set_target(p);
}

static void vertex(uint32_t base, uint32_t index, int32_t x, int32_t y,
                   int32_t z, int32_t nx, int32_t ny, int32_t nz,
                   uint32_t rgba) {
  uint32_t at = base + index * 28u;
  VRAM(at) = q(x, 10);
  VRAM(at + 4) = q(y, 10);
  VRAM(at + 8) = q(z, 10);
  VRAM(at + 12) = q(nx, 10);
  VRAM(at + 16) = q(ny, 10);
  VRAM(at + 20) = q(nz, 10);
  VRAM(at + 24) = rgba;
}

/* Adds a quad (two triangles) and returns the new vertex/index counts. */
static void face(uint32_t vbase, uint32_t ibase, uint32_t *vcount,
                 uint32_t *icount, const int32_t c[4][3], const int32_t n[3],
                 uint32_t rgba) {
  uint32_t base = *vcount;
  uint32_t at = ibase + *icount * 2u;
  int k;
  for (k = 0; k < 4; k++)
    vertex(vbase, base + (uint32_t)k, c[k][0], c[k][1], c[k][2], n[0], n[1],
           n[2], rgba);
  VRAM16(at) = (uint16_t)base;
  VRAM16(at + 2) = (uint16_t)(base + 1u);
  VRAM16(at + 4) = (uint16_t)(base + 2u);
  VRAM16(at + 6) = (uint16_t)base;
  VRAM16(at + 8) = (uint16_t)(base + 2u);
  VRAM16(at + 10) = (uint16_t)(base + 3u);
  *vcount = base + 4u;
  *icount += 6u;
}

#define RGBA(r, g, b) (((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) | \
                       ((uint32_t)(b) << 8) | 255u)

static void add_box(uint32_t vbase, uint32_t ibase, uint32_t *vc,
                    uint32_t *ic, int32_t cx, int32_t cy, int32_t cz,
                    int32_t hx, int32_t hy, int32_t hz, uint32_t rgba) {
  int32_t x0 = cx - hx, x1 = cx + hx;
  int32_t y0 = cy - hy, y1 = cy + hy;
  int32_t z0 = cz - hz, z1 = cz + hz;
  const int32_t nx[3] = {FIX, 0, 0}, ny[3] = {0, FIX, 0};
  const int32_t nz[3] = {0, 0, FIX};
  const int32_t mnx[3] = {-FIX, 0, 0}, mny[3] = {0, -FIX, 0};
  const int32_t mnz[3] = {0, 0, -FIX};
  int32_t px[4][3] = {{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}};
  int32_t mx[4][3] = {{x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {x0, y0, z0}};
  int32_t py[4][3] = {{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}};
  int32_t my[4][3] = {{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}};
  int32_t pz[4][3] = {{x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {x0, y0, z1}};
  int32_t mz[4][3] = {{x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}};
  face(vbase, ibase, vc, ic, px, nx, rgba);
  face(vbase, ibase, vc, ic, mx, mnx, rgba);
  face(vbase, ibase, vc, ic, py, ny, rgba);
  face(vbase, ibase, vc, ic, my, mny, rgba);
  face(vbase, ibase, vc, ic, pz, nz, rgba);
  face(vbase, ibase, vc, ic, mz, mnz, rgba);
}

static uint32_t box_vertex_count, box_index_count;

static void build_scene(void) {
  uint32_t vc = 0, ic = 0;
  const int32_t ground[4][3] = {{-9216, 0, -9216},
                                {9216, 0, -9216},
                                {9216, 0, 9216},
                                {-9216, 0, 9216}};
  const int32_t up[3] = {0, FIX, 0};
  face(GROUND_VERTICES, GROUND_INDICES, &vc, &ic, ground, up,
       RGBA(168, 176, 158));

  vc = ic = 0;
  add_box(BOX_VERTICES, BOX_INDICES, &vc, &ic, -2600, 1200, -1000, 1200, 1200,
          1200, RGBA(196, 104, 74));
  add_box(BOX_VERTICES, BOX_INDICES, &vc, &ic, 1400, 1800, -2600, 700, 1800,
          700, RGBA(120, 150, 200));
  add_box(BOX_VERTICES, BOX_INDICES, &vc, &ic, 1000, 500, 1400, 500, 500, 500,
          RGBA(224, 192, 92));
  add_box(BOX_VERTICES, BOX_INDICES, &vc, &ic, -4500, 1600, 1800, 350, 1600,
          350, RGBA(126, 190, 150));
  box_vertex_count = vc;
  box_index_count = ic;
}

/* Q10 camera: eye (0, 4, 9), target (0, 1, -0.3), 50 degrees vertical, 4:3. */
static void build_camera(void) {
  const int32_t eye[3] = {0, 4096, 9216};
  const int32_t target[3] = {0, 1024, -307};
  const int32_t world_up[3] = {0, FIX, 0};
  int32_t f[3], s[3], u[3];
  int32_t view[4][4], proj[4][4], mvp[4][4];
  uint32_t rows[16];
  int i;

  for (i = 0; i < 3; i++)
    f[i] = target[i] - eye[i];
  normalize(f);
  cross3(s, f, world_up);
  normalize(s);
  cross3(u, s, f);

  view[0][0] = s[0]; view[0][1] = s[1]; view[0][2] = s[2];
  view[0][3] = -fdot3(s, eye);
  view[1][0] = u[0]; view[1][1] = u[1]; view[1][2] = u[2];
  view[1][3] = -fdot3(u, eye);
  view[2][0] = -f[0]; view[2][1] = -f[1]; view[2][2] = -f[2];
  view[2][3] = fdot3(f, eye);
  view[3][0] = 0; view[3][1] = 0; view[3][2] = 0; view[3][3] = FIX;

  /* near 0.5, far 60: z_eye -near -> 0, -far -> 1. */
  proj[0][0] = 1647; proj[0][1] = 0; proj[0][2] = 0; proj[0][3] = 0;
  proj[1][0] = 0; proj[1][1] = 2196; proj[1][2] = 0; proj[1][3] = 0;
  proj[2][0] = 0; proj[2][1] = 0; proj[2][2] = -1033; proj[2][3] = -516;
  proj[3][0] = 0; proj[3][1] = 0; proj[3][2] = -1024; proj[3][3] = 0;

  mat4_mul(mvp, proj, view);
  for (i = 0; i < 4; i++)
    for (int j = 0; j < 4; j++)
      rows[i * 4 + j] = q(mvp[i][j], 10);
  set_const(VPU_STAGE_VS, 0, 4, rows);
}

/* Elevation 52 degrees, azimuth animated. c4 = scene -> light direction. */
#define SIN_E 25822
#define COS_E 20174
#define INV_COS 53224

static void light_constants(int32_t azimuth) {
  int32_t ct = cos_q15(azimuth), st = sin_q15(azimuth);
  int32_t ux = (ct * COS_E) >> 20;   /* Q10 */
  int32_t uy = SIN_E >> 5;           /* Q10, constant */
  int32_t uz = (st * COS_E) >> 20;
  int32_t f[3] = {-ux, -uy, -uz};
  int32_t s[3], up[3];
  int32_t c[3] = {0, FIX, 0};
  uint32_t rows[16];
  uint32_t ldir[4];
  int32_t d0, d1, d2;

  s[0] = (uz * INV_COS) >> 15;
  s[1] = 0;
  s[2] = (-ux * INV_COS) >> 15;
  cross3(up, s, f);

  d0 = fdot3(s, c);
  d1 = fdot3(up, c);
  d2 = fdot3(f, c);

  /* clip = (dot(s, p-c)/8, dot(up, p-c)/8, dot(f, p-c)/16 + 0.5, 1) */
  rows[0] = q(s[0], 13); rows[1] = q(s[1], 13);
  rows[2] = q(s[2], 13); rows[3] = q(-d0, 13);
  rows[4] = q(up[0], 13); rows[5] = q(up[1], 13);
  rows[6] = q(up[2], 13); rows[7] = q(-d1, 13);
  rows[8] = q(f[0], 14); rows[9] = q(f[1], 14);
  rows[10] = q(f[2], 14); rows[11] = q(-d2 + 8192, 14);
  rows[12] = 0; rows[13] = 0; rows[14] = 0; rows[15] = q(FIX, 10);
  set_const(VPU_STAGE_VS, 4, 4, rows);

  ldir[0] = q(ux, 10);
  ldir[1] = q(uy, 10);
  ldir[2] = q(uz, 10);
  ldir[3] = 0;
  set_const(VPU_STAGE_FS, 4, 1, ldir);
}

static void init_shaders(void) {
  upload_shader(VS_SCENE, vs_scene_code);
  upload_shader(FS_SCENE, fs_scene_code);
  upload_shader(VS_DEPTH, vs_depth_code);
  upload_shader(FS_DEPTH, fs_depth_code);

  uint32_t fs04[16] = {0x3F000000u, 0x3F800000u, 0, 0,          /* c0 */
                       0x3A800000u, 0x3A800000u, 0, 0,          /* c1 */
                       0x37810182u, 0, 0, 0x3F800000u,          /* c2 */
                       0x3BC00000u, 0x3E800000u, 0, 0};        /* c3 */
  set_const(VPU_STAGE_FS, 0, 4, fs04);

  uint32_t fs5_10[24] = {q(328, 10), q(696, 10), 0, 0x3F800000u, /* c5 */
                          0x3F000000u, 0x3F000000u, q(154, 10), 0x3F800000u, /* c6 */
                          q(666, 10), q(358, 10), 0, 0,          /* c7 */
                          q(10, 10), 0, 0, 0,                    /* c8 */
                          0xBA800000u, 0x3A800000u, 0, 0,        /* c9 */
                          0x3A800000u, 0xBA800000u, 0, 0};       /* c10 */
  set_const(VPU_STAGE_FS, 5, 6, fs5_10);

  uint32_t fs20[4] = {0x437F0000u, 0x3B808081u, 0, 0};
  set_const(VPU_STAGE_FS, 20, 1, fs20);

  build_camera();
  uint32_t vs_offset[4] = {q(82, 10), 0x3F800000u, 0, 0};
  set_const(VPU_STAGE_VS, 8, 1, vs_offset);
  layout_scene();

  /* Shadow map as a nearest, clamp-to-edge RGBA8888 texture. */
  uint32_t tex[6] = {SHADOW_TEXTURE, SHADOW_COLOR, VPU_TEXTURE_RGBA8888,
                     SHADOW_SIZE, SHADOW_SIZE, 1};
  command(VPU_SET_TEXTURE, 6, tex);
  uint32_t sampler[3] = {0, SHADOW_TEXTURE,
                         VPU_SAMPLER_WRAP(VPU_WRAP_CLAMP, VPU_WRAP_CLAMP)};
  command(VPU_SET_SAMPLER, 3, sampler);
}

int main(void) {
  irqc_init();
  CPT32_MMIO8(VDP_ENABLE) = 1;
  CPT32_MMIO8(VDP_MODE) = 0;
  CPT32_MMIO8(VDP_BORDER) = 0;
  if ((CPT32_MMIO32(VPU_CAPS) & (VPU_CAPS_SHADER | VPU_CAPS_VRAM_TEXTURE)) !=
      (VPU_CAPS_SHADER | VPU_CAPS_VRAM_TEXTURE)) {
    CPT32_MMIO8(VDP_BORDER) = 4; /* no shadow-map capable VPU v2 */
    for (;;) {
    }
  }
  irqc_ack(1);
  irqc_enable(1);

  build_scene();
  init_shaders();

  /* Depth test LESS + depth write, no back-face culling. */
  vpu_set_state(2u, 0u);
  vpu_set_state(3u, 1u);
  vpu_set_state(4u, 1u);
  vpu_set_state(5u, 1u);

  CPT32_MMIO32(VPU_DISPLAY_BASE) = MAIN_A;
  uint32_t back = MAIN_B;
  int32_t azimuth = 0;

  for (;;) {
    light_constants(azimuth);

    /* 1. light's view: only the occluders, packed depth in the colour target. */
    set_target(SHADOW_COLOR, SHADOW_DEPTH, SHADOW_SIZE, SHADOW_SIZE);
    vpu_clear(3u, 0x000000FFu, 0x3F800000u);
    select_shaders(VS_DEPTH, FS_DEPTH);
    draw(BOX_VERTICES, box_vertex_count, BOX_INDICES, box_index_count);

    /* 2. camera's view: ground and boxes, shadow map sampled per fragment. */
    set_target(back, MAIN_DEPTH, WIDTH, HEIGHT);
    vpu_clear(3u, 0x1A2330FFu, 0x3F800000u);
    select_shaders(VS_SCENE, FS_SCENE);
    draw(GROUND_VERTICES, 4, GROUND_INDICES, 6);
    draw(BOX_VERTICES, box_vertex_count, BOX_INDICES, box_index_count);

    vpu_wait_idle();
    irqc_wait_vsync();
    CPT32_MMIO32(VPU_DISPLAY_BASE) = back;
    back = back == MAIN_A ? MAIN_B : MAIN_A;
    azimuth += 3;
  }
}
