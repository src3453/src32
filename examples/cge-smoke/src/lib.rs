//! Phase 0 build check for CGE (doc/spec_CGE.md 3.3): the cge core linked into
//! a Foundation WAX v3. Prints a few engine results (no fmt of floats).
#![no_std]

extern crate alloc;

use cge::{Fx, collide::Grid, entity::Entities, float::fx_to_f32_bits, trig};

fnd::main!(run);

fn run() -> i32 {
    fnd::println!("cge smoke");
    fnd::println!("sin(1/8 turn) raw = {}", trig::sin(8192).raw());
    fnd::println!("atan2(1,1) = {}", trig::atan2(Fx::ONE, Fx::ONE));
    fnd::println!("sqrt(2) raw = {}", Fx::from_int(2).sqrt().raw());
    fnd::println!("f32 bits(1.5) = {:#x}", fx_to_f32_bits(Fx::ratio(3, 2)));
    let mut world = Entities::with_capacity(8);
    let a = world.spawn().unwrap();
    world.despawn(a);
    fnd::println!("stale alive = {}", world.is_alive(a));
    let _ = Grid::new(320, 240, 32);
    0
}
