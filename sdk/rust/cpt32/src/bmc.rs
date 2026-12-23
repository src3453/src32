//! BMC system information (`<cpt32/bmc.h>`, `doc/spec_BMC_DMAC.md` §1.6).

use crate::mmio;

const SYSTEM_CLOCK: u32 = 0x8006_0090;
const SYSTEM_CLOCK_DEFAULT: u32 = 48_000_000;

/// The system clock in Hz, the base of the PeC timers and CPU cycle counts.
/// Hardware that does not report it (0) is taken to run at 48 MHz.
pub fn system_clock_hz() -> u32 {
    match mmio::read32(SYSTEM_CLOCK) {
        0 => SYSTEM_CLOCK_DEFAULT,
        hz => hz,
    }
}
