/* VPU v2.1 feature demo (bare-metal C).
 *
 * Three passes per frame, all colour output through SET_STATE 7 = RGB888:
 *   1. sky   - a full-screen packed-FP16 gradient (PKH/PMAD/PMUL/UPH0/UPH1)
 *              with a binary32 sun glow.
 *   2. card  - a rotating disc drawn with VS FP16, an RGBA16F texture sampled
 *              by TEX, H-flag tone mapping and the 8-bit colour path
 *              (PK8/TEX8/MUL8/ADD8/UP8).
 *   3. strip - palette bars sampled with TEX8 and tinted with MUL8/ADD8; with
 *              RGB888 these bytes reach the frame buffer unchanged.
 *
 * The LLVM/SRC32 toolchain has no floating-point arithmetic, so the CPU works
 * in fixed point and hands the VPU binary32 bit patterns (q()). Everything
 * per-vertex and per-pixel is done by the shaders.
 *
 * A masked shader write takes the same source components: `mov o0.zw, c0`
 * writes c0.z/c0.w, so the clip z/w constants below sit in z/w.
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

static const uint32_t vs_sky_code[] =
#include "sky_vsh.inc"
;
static const uint32_t fs_sky_code[] =
#include "sky_fsh.inc"
;
static const uint32_t vs_card_code[] =
#include "card_vsh.inc"
;
static const uint32_t fs_card_code[] =
#include "card_fsh.inc"
;
static const uint32_t vs_strip_code[] =
#include "strip_vsh.inc"
;
static const uint32_t fs_strip_code[] =
#include "strip_fsh.inc"
;

#include "textures.inc"

enum { VS_SKY = 1, FS_SKY, VS_CARD, FS_CARD, VS_STRIP, FS_STRIP };
#define HDR_TEXTURE 11u
#define PALETTE_TEXTURE 12u

#define WIDTH 320u
#define HEIGHT 240u
#define HDR_SIZE 16u

/* 8 MiB VRAM: two display-sized colour surfaces and one depth surface after the
 * 4 MiB VDP/PCG region, geometry at 0x700000 and textures at 0x7E0000. */
#define COLOR_A 0x400000u
#define DEPTH_BASE 0x500000u
#define COLOR_B 0x600000u
#define QUAD_VERTICES 0x700000u
#define STRIP_VERTICES 0x700100u
#define HDR_TEXTURE_BASE 0x7E0000u
#define PALETTE_BASE 0x7E1000u

/* v2.1 capabilities this demo needs (spec_VPU.md §7, §11.1). */
#define V21_CAPS (VPU_CAPS_SHADER | VPU_CAPS_RGB888 | VPU_CAPS_FP16_OP | \
                  VPU_CAPS_PACKED_FP16 | VPU_CAPS_COLOR8 | VPU_CAPS_RGBA16F)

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

static void draw(uint32_t vertex_base, uint32_t vertices) {
  uint32_t p[5] = {vertex_base, vertices, VPU_NO_ID, 0, VPU_TOPOLOGY_STRIP};
  command(VPU_DRAW_V2, 5, p);
}

static void layout_xy(void) {
  uint32_t p[5] = {8, 1, 0, VPU_ATTR_F32(2), 0};
  command(VPU_SET_ATTR_LAYOUT, 5, p);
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
  /* Full-screen strip for the sky and the card. */
  put_vertex2(QUAD_VERTICES, 0, q(-1, 0), q(1, 0));
  put_vertex2(QUAD_VERTICES, 1, q(1, 0), q(1, 0));
  put_vertex2(QUAD_VERTICES, 2, q(-1, 0), q(-1, 0));
  put_vertex2(QUAD_VERTICES, 3, q(1, 0), q(-1, 0));

  /* Palette strip: clip y in [-0.82, -0.97], leaving a margin at the bottom. */
  put_vertex2(STRIP_VERTICES, 0, q(-1, 0), q(-3359, 12));
  put_vertex2(STRIP_VERTICES, 1, q(1, 0), q(-3359, 12));
  put_vertex2(STRIP_VERTICES, 2, q(-1, 0), q(-3973, 12));
  put_vertex2(STRIP_VERTICES, 3, q(1, 0), q(-3973, 12));
}

static void upload_textures(void) {
  for (uint32_t i = 0; i < HDR_SIZE * HDR_SIZE * 2u; i++)
    VRAM(HDR_TEXTURE_BASE + i * 4u) = hdr_tex_words[i];
  uint32_t hdr[6] = {HDR_TEXTURE, HDR_TEXTURE_BASE, VPU_TEXTURE_RGBA16F, HDR_SIZE, HDR_SIZE, 1};
  command(VPU_SET_TEXTURE, 6, hdr);

  for (uint32_t i = 0; i < 8u; i++)
    VRAM(PALETTE_BASE + i * 4u) = palette_words[i];
  uint32_t pal[6] = {PALETTE_TEXTURE, PALETTE_BASE, VPU_TEXTURE_RGBA8888, 8, 1, 1};
  command(VPU_SET_TEXTURE, 6, pal);

  uint32_t sampler0[3] = {0, HDR_TEXTURE,
                          VPU_SAMPLER_WRAP(VPU_WRAP_CLAMP, VPU_WRAP_CLAMP) |
                              VPU_SAMPLER_MAG_LINEAR | VPU_SAMPLER_MIN_LINEAR};
  command(VPU_SET_SAMPLER, 3, sampler0);
  uint32_t sampler1[3] = {1, PALETTE_TEXTURE, VPU_SAMPLER_WRAP(VPU_WRAP_CLAMP, VPU_WRAP_CLAMP)};
  command(VPU_SET_SAMPLER, 3, sampler1);
}

static void init_shaders(void) {
  upload_shader(VS_SKY, vs_sky_code);
  upload_shader(FS_SKY, fs_sky_code);
  upload_shader(VS_CARD, vs_card_code);
  upload_shader(FS_CARD, fs_card_code);
  upload_shader(VS_STRIP, vs_strip_code);
  upload_shader(FS_STRIP, fs_strip_code);
}

static void init_constants(void) {
  /* Vertex stage: c0 is shared by the sky/strip VS; c10..c12 drive the card.
   * A masked write reads the same components, so clip z/w live in z/w. */
  uint32_t vs_depth[4] = {0, 0, q(32440, 15), q(1, 0)}; /* z = 0.99, w = 1 */
  set_const(VPU_STAGE_VS, 0, 1, vs_depth);
  uint32_t vs_card_zw[4] = {0, 0, q(18022, 15), q(1, 0)}; /* z = 0.55 */
  set_const(VPU_STAGE_VS, 11, 1, vs_card_zw);
  uint32_t vs_half[4] = {q(1, 1), q(1, 1), 0, 0}; /* 0.5, 0.5 */
  set_const(VPU_STAGE_VS, 12, 1, vs_half);

  /* Sky FS constants c0..c9. c1/c2 are packed binary16 -1.0 and 1.0. */
  uint32_t sky[4 * 10] = {
      q(1, 1), q(4369, 20), 0, 0,          /* c0: 0.5, 1/240 */
      0xBC00BC00u, 0xBC00BC00u, 0xBC00BC00u, 0xBC00BC00u, /* c1: packed -1 */
      0x3C003C00u, 0x3C003C00u, 0x3C003C00u, 0x3C003C00u, /* c2: packed +1 */
      q(1966, 15), q(655, 15), q(5243, 15), q(1, 0),      /* c3: zenith */
      q(27853, 15), q(6554, 15), q(13763, 15), q(1, 0),   /* c4: horizon */
      0, 0, 0, 0,                                         /* c5: sun, per frame */
      q(214, 20), 0, 0, 0,                                /* c6: 1/70^2 */
      q(1, 0), 0, 0, 0,                                   /* c7: one, zero */
      q(31130, 15), q(25559, 15), q(14746, 15), 0,        /* c8: sun colour */
      q(1, 0), 0, 0, 0};                                  /* c9: one */
  set_const(VPU_STAGE_FS, 0, 10, sky);

  /* Card FS constants c20..c22. */
  uint32_t card[4 * 3] = {
      q(1, 1), q(1, 1), q(1, 2), 0,   /* c20: centre 0.5, radius^2 0.25 */
      q(40960, 15), 0, 0, 0,          /* c21: exposure 1.25 */
      0, 0, 0, 0};                    /* c22: no ADD8 lift */
  set_const(VPU_STAGE_FS, 20, 3, card);

  /* Strip FS constants c30..c31: tint 210/255 and no lift. */
  uint32_t strip[4 * 2] = {0xD2D2D2FFu, 0, 0, 0, 0, 0, 0, 0};
  set_const(VPU_STAGE_FS, 30, 2, strip);
}

static void draw_frame(uint32_t t, uint32_t back) {
  set_target(back);
  vpu_set_state(3u, 1u); /* depth test */
  vpu_set_state(5u, 1u); /* depth write */
  blend(0);
  vpu_clear(3u, 0x000000FFu, 0x3F800000u);

  /* 1. Packed-FP16 sky, with the sun drifting on a small orbit. */
  int32_t cx = 160 + ((sin_q15((int32_t)t * 6) * 26) >> 15);
  int32_t cy = 62 + ((cos_q15((int32_t)t * 4) * 10) >> 15);
  uint32_t sun[4] = {q(cx, 0), q(cy, 0), 0, 0};
  set_const(VPU_STAGE_FS, 5, 1, sun);
  select_shaders(VS_SKY, FS_SKY);
  draw(QUAD_VERTICES, 4);

  /* 2. RGBA16F HDR card, losing nothing to RGB555 quantisation. */
  int32_t angle = (int32_t)t * 5;
  int32_t size = 17040 + ((sin_q15((int32_t)t * 7) * 983) >> 15);
  uint32_t rotation[4] = {q(cos_q15(angle), 15), q(sin_q15(angle), 15), q(size, 15), 0};
  set_const(VPU_STAGE_VS, 10, 1, rotation);
  select_shaders(VS_CARD, FS_CARD);
  draw(QUAD_VERTICES, 4);

  /* 3. Palette strip in the 8-bit colour path, in front of everything. */
  vpu_set_state(3u, 0u);
  select_shaders(VS_STRIP, FS_STRIP);
  draw(STRIP_VERTICES, 4);
  vpu_set_state(3u, 1u);
}

int main(void) {
  irqc_init();
  CPT32_MMIO8(VDP_ENABLE) = 1;
  CPT32_MMIO8(VDP_MODE) = 0;
  CPT32_MMIO8(VDP_BORDER) = 0;
  if ((CPT32_MMIO32(VPU_CAPS) & V21_CAPS) != V21_CAPS) {
    CPT32_MMIO8(VDP_BORDER) = 4; /* no VPU v2.1 */
    for (;;) {
    }
  }
  irqc_ack(1);
  irqc_enable(1);

  build_geometry();
  init_shaders();
  upload_textures();
  init_constants();
  layout_xy();
  vpu_set_state(2u, 0u); /* no culling */
  vpu_set_state(7u, VPU_COLOR_RGB888);
  CPT32_MMIO32(VPU_STATUS) = 0x38u; /* clear stale error bits */

  uint32_t back = COLOR_B;
  uint32_t t = 0;
  for (;;) {
    draw_frame(t, back);
    vpu_wait_idle();
    if (CPT32_MMIO32(VPU_STATUS) & 0x38u) {
      CPT32_MMIO8(VDP_BORDER) = 4; /* command/target/overflow error */
      for (;;) {
      }
    }
    irqc_wait_vsync();
    CPT32_MMIO32(VPU_DISPLAY_BASE) = back;
    back = back == COLOR_A ? COLOR_B : COLOR_A;
    t++;
  }
}
