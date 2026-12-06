// System constants and utilities

use std::sync::atomic::{AtomicU32, Ordering};

/// Default master clock (48MHz). The running value is `master_clock()`.
pub const MASTER_CLOCK: u32 = 48000000;
pub const FRAME_RATE: u32 = 60; // 60Hz

static MASTER_CLOCK_HZ: AtomicU32 = AtomicU32::new(MASTER_CLOCK);

/// Master clock in Hz, as set by `cpu.clock_mhz` in config.yaml.
#[inline]
pub fn master_clock() -> u32 {
    MASTER_CLOCK_HZ.load(Ordering::Relaxed)
}

pub fn set_master_clock(hz: u32) {
    MASTER_CLOCK_HZ.store(hz, Ordering::Relaxed);
}
