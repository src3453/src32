//! wasm32 stand-in for the VPU WGSL GPU path.
//!
//! The approximate GPU recompiler needs wgpu and a native compute queue; the
//! web build renders with the CPU pipeline, which is the reference anyway.
//! `draw_target` always returns `None` so `Vpu` falls back before touching
//! VRAM.

use super::pipeline::{DrawState, RasterStats};
use super::shader::{CONSTANTS, Program};

/// The GPU path is never available here.
pub fn available() -> bool {
    false
}

/// Never draws: the caller must use the CPU pipeline.
#[allow(clippy::too_many_arguments)]
pub fn draw_target(
    _mem: &mut [u8],
    _state: &DrawState<'_>,
    _vs: &Program,
    _vs_constants: &[[f32; 4]; CONSTANTS],
    _attributes: &[[f32; 4]],
    _indices: &[u32],
    _topology: u32,
) -> Option<RasterStats> {
    None
}

/// GPU draws performed (always zero here).
pub fn draws() -> u64 {
    0
}
