/* CGE benchmark kernels (doc/spec_CGE.md section 3.3), once in C (c/kernels.c)
 * and once in Rust over the cge crate (rust/src/lib.rs). Same data layouts. */
#ifndef BENCH_H
#define BENCH_H
#include <stdint.h>

typedef uint32_t (*bench_kernel)(uint32_t *buffer, uint32_t n);

/* n sprites {x,y,vx,vy} (16.16) at buffer[0..4n): one update step with edge
 * bounce, writing 4-word SAT entries at buffer[1024..]; returns a hash of the SAT. */
uint32_t bench_sprites(uint32_t *buffer, uint32_t n);
/* n boxes {minx,miny,maxx,maxy} (16.16): number of overlapping pairs a<b (strict). */
uint32_t bench_aabb(uint32_t *buffer, uint32_t n);
/* V = buffer[0..16]; for i in 1..=n: out = V*M_i (16.16, row-major), then the
 * 16 binary32 bit patterns; returns h = h*31 + bits. */
uint32_t bench_mat4(uint32_t *buffer, uint32_t n);

#endif
