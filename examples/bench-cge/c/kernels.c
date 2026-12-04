/* C versions of the CGE benchmark kernels; see ../harness/bench.h. */
#include "bench.h"

uint32_t bench_sprites(uint32_t *buffer, uint32_t n) {
  const int32_t w = 320 << 16, h = 240 << 16;
  uint32_t hash = 0;
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t *s = buffer + i * 4;
    int32_t x = (int32_t)(s[0] + s[2]), y = (int32_t)(s[1] + s[3]);
    int32_t vx = (int32_t)s[2], vy = (int32_t)s[3];
    if (x < 0 || x >= w) { vx = (int32_t)(0u - (uint32_t)vx); x = (int32_t)((uint32_t)x + (uint32_t)vx); }
    if (y < 0 || y >= h) { vy = (int32_t)(0u - (uint32_t)vy); y = (int32_t)((uint32_t)y + (uint32_t)vy); }
    s[0] = (uint32_t)x; s[1] = (uint32_t)y; s[2] = (uint32_t)vx; s[3] = (uint32_t)vy;
    uint32_t *sat = buffer + 1024 + i * 4;
    sat[0] = (((uint32_t)(x >> 16) & 0xFFFFu) << 16) | ((uint32_t)(y >> 16) & 0xFFFFu);
    sat[1] = (i << 8) | (i & 7u);
    sat[2] = (uint32_t)(y >> 16);
    sat[3] = 0;
    hash = ((hash * 31u + sat[0]) * 31u + sat[1]) * 31u + sat[2];
  }
  return hash;
}

uint32_t bench_aabb(uint32_t *buffer, uint32_t n) {
  const int32_t *b = (const int32_t *)buffer;
  uint32_t count = 0;
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t j = i + 1; j < n; ++j)
      if (b[i * 4] < b[j * 4 + 2] && b[j * 4] < b[i * 4 + 2] &&
          b[i * 4 + 1] < b[j * 4 + 3] && b[j * 4 + 1] < b[i * 4 + 3])
        ++count;
  return count;
}

static uint32_t fx_bits(int32_t v) {
  if (v == 0) return 0;
  uint32_t sign = (uint32_t)v & 0x80000000u;
  uint32_t mag = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
  uint32_t msb = 31u - (uint32_t)__builtin_clz(mag);
  uint32_t exp = msb + 127u - 16u, mant;
  if (msb <= 23u) {
    mant = (mag << (23u - msb)) & 0x7FFFFFu;
  } else {
    uint32_t sh = msb - 23u, m = mag >> sh, rem = mag & ((1u << sh) - 1u), half = 1u << (sh - 1u);
    if (rem > half || (rem == half && (m & 1u))) ++m;
    if (m == (1u << 24)) { m >>= 1; ++exp; }
    mant = m & 0x7FFFFFu;
  }
  return sign | (exp << 23) | mant;
}

uint32_t bench_mat4(uint32_t *buffer, uint32_t n) {
  const int32_t *v = (const int32_t *)buffer;
  uint32_t hash = 0;
  for (uint32_t i = 1; i <= n; ++i) {
    const int32_t *m = v + i * 16;
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c) {
        int64_t acc = 0;
        for (int k = 0; k < 4; ++k) acc += (int64_t)v[r * 4 + k] * m[k * 4 + c];
        hash = hash * 31u + fx_bits((int32_t)(acc >> 16));
      }
  }
  return hash;
}
