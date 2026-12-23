//! Coherence between VRAM and VPU targets that live on the GPU.
//!
//! The browser back end (`wgsl_web.rs`) leaves the color and depth targets of
//! `DRAW_V2` on the GPU. Everything else that touches VRAM announces it here
//! first: a read brings newer pixels back, a write also drops the GPU copy.
//! On native hosts VRAM is always current and these are no-ops.

use std::cell::RefCell;

/// `vram[start..start + len]` is about to be read.
#[inline]
pub fn before_read(_vram: &mut [u8], _start: usize, _len: usize) {
    #[cfg(target_arch = "wasm32")]
    super::wgsl::engine::before_read(_vram, _start, _len);
}

/// `vram[start..start + len]` is about to be written (or read and written).
#[inline]
pub fn before_write(_vram: &mut [u8], _start: usize, _len: usize) {
    #[cfg(target_arch = "wasm32")]
    super::wgsl::engine::before_write(_vram, _start, _len);
}

/// `before_read` for VRAM that is not borrowed.
#[inline]
pub fn before_read_cell(_vram: &RefCell<Vec<u8>>, _start: usize, _len: usize) {
    #[cfg(target_arch = "wasm32")]
    if super::wgsl::engine::is_stale(_start, _len) {
        super::wgsl::engine::before_read(&mut _vram.borrow_mut(), _start, _len);
    }
}
