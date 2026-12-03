//! CGE core（doc/spec_CGE.md §4.1）。ハードウェアに触らない `no_std` ライブラリ。
//! ホストで `cargo test` できる。`f32`/`f64` は `float` モジュールとテストの中だけで使う（§3.4）。
#![cfg_attr(not(test), no_std)]
extern crate alloc;

pub mod camera;
pub mod collide;
pub mod entity;
pub mod float;
pub mod fx;
pub mod mat;
pub mod pack;
pub mod resolution;
pub mod scene;
pub mod sprite;
mod tables;
pub mod tilemap;
pub mod trig;
pub mod vec;
pub mod vpu;
pub mod world;

pub use fx::Fx;
pub use resolution::Resolution;
