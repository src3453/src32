//! Rust versions of the CGE benchmark kernels, written with the engine's own
//! types (`cge`); see ../harness/bench.h. Each kernel is in a `bench_<kernel>`
//! module so that run.py can attribute code size.
#![no_std]

use cge::{Fx, collide::Aabb2, mat::Mat4, vec::Vec2};
use cpt32 as _; // panic handler

/// `cge` links `alloc`, which needs an allocator; the kernels never allocate.
struct NoAlloc;
unsafe impl core::alloc::GlobalAlloc for NoAlloc {
    unsafe fn alloc(&self, _: core::alloc::Layout) -> *mut u8 { core::ptr::null_mut() }
    unsafe fn dealloc(&self, _: *mut u8, _: core::alloc::Layout) {}
}
#[global_allocator]
static ALLOC: NoAlloc = NoAlloc;

#[repr(C)]
#[derive(Clone, Copy)]
struct Sprite { pos: Vec2, vel: Vec2 }

#[repr(C)]
#[derive(Clone, Copy)]
struct SatEntry { pos: u32, pattern: u32, prio: u32, extra: u32 }

mod bench_sprites {
    use super::*;
    pub fn run(sprites: &mut [Sprite], sat: &mut [SatEntry]) -> u32 {
        let (w, h) = (Fx::from_int(320), Fx::from_int(240));
        let mut hash = 0u32;
        for (i, (s, e)) in sprites.iter_mut().zip(sat.iter_mut()).enumerate() {
            s.pos.x += s.vel.x;
            s.pos.y += s.vel.y;
            if s.pos.x < Fx::ZERO || s.pos.x >= w { s.vel.x = -s.vel.x; s.pos.x += s.vel.x; }
            if s.pos.y < Fx::ZERO || s.pos.y >= h { s.vel.y = -s.vel.y; s.pos.y += s.vel.y; }
            let i = i as u32;
            *e = SatEntry {
                pos: (((s.pos.x.to_pixel() as u32) & 0xFFFF) << 16) | ((s.pos.y.to_pixel() as u32) & 0xFFFF),
                pattern: (i << 8) | (i & 7),
                prio: s.pos.y.to_pixel() as u32,
                extra: 0,
            };
            hash = hash.wrapping_mul(31).wrapping_add(e.pos).wrapping_mul(31).wrapping_add(e.pattern).wrapping_mul(31).wrapping_add(e.prio);
        }
        hash
    }
}

mod bench_aabb {
    use super::*;
    pub fn run(boxes: &[Aabb2]) -> u32 {
        let mut count = 0;
        for (i, a) in boxes.iter().enumerate() {
            for b in &boxes[i + 1..] {
                if a.overlaps(b) { count += 1; }
            }
        }
        count
    }
}

mod bench_mat4 {
    use super::*;
    pub fn run(m: &[Mat4]) -> u32 {
        let (v, rest) = m.split_first().unwrap();
        let mut hash = 0u32;
        for mi in rest {
            for bits in v.mul(mi).to_f32_bits() {
                hash = hash.wrapping_mul(31).wrapping_add(bits);
            }
        }
        hash
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_sprites(buffer: *mut u32, n: u32) -> u32 {
    let n = n as usize;
    assert!(n <= 256);
    // SAFETY: the harness buffer has 8192 words; sprites at [0, 4n), SAT at [1024, 1024 + 4n).
    let (sprites, sat) = unsafe {
        (core::slice::from_raw_parts_mut(buffer.cast::<Sprite>(), n),
         core::slice::from_raw_parts_mut(buffer.add(1024).cast::<SatEntry>(), n))
    };
    bench_sprites::run(sprites, sat)
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_aabb(buffer: *mut u32, n: u32) -> u32 {
    assert!(n <= 1024);
    // SAFETY: n boxes of 4 words fit in the harness buffer.
    bench_aabb::run(unsafe { core::slice::from_raw_parts(buffer.cast::<Aabb2>(), n as usize) })
}

#[unsafe(no_mangle)]
pub extern "C" fn bench_mat4(buffer: *mut u32, n: u32) -> u32 {
    assert!(n <= 400);
    // SAFETY: n + 1 matrices of 16 words fit in the harness buffer.
    bench_mat4::run(unsafe { core::slice::from_raw_parts(buffer.cast::<Mat4>(), n as usize + 1) })
}
