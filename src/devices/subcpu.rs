//! Optional sub-CPU: a 12 MHz SRC32u-ALI core with 64 KiB of private SRAM,
//! mailbox ports and main-configured grant windows onto the system bus
//! (`doc/spec_SubCPU.md`, ISA in `doc/spec_CPU_u.md`).
//!
//! The core is caught up lazily: [`SubCpuShared::run_to`] is called from
//! `Bus::advance_system_cycles` with the current system cycle and executes the
//! sub-clocks (one per four system cycles) that have elapsed. Timing is only
//! specified to the millisecond (spec §8), so bus contention is not modelled:
//! a window access costs a fixed number of sub-clocks.

use std::cell::RefCell;
use std::path::Path;
use std::rc::Rc;

use crate::bus::{Bus, Device};

pub const SUBCPU_CTRL_BASE: u32 = 0x8007_0000;
pub const SUBCPU_CTRL_SIZE: u32 = 0x1_0000;
pub const SUBCPU_SRAM_BASE: u32 = 0x8008_0000;
pub const SUBCPU_SRAM_SIZE: u32 = 0x1_0000;
pub const SUBCPU_CLOCK_HZ: u32 = 12_000_000;
/// System clock (48 MHz) cycles per sub-CPU clock.
pub const SYSTEM_CYCLES_PER_CLOCK: u64 = 4;
pub const WINDOW_COUNT: usize = 8;
/// IRQC source the sub-CPU raises towards the main CPU.
pub const SUBCPU_IRQC_SOURCE: u32 = 13;
/// Longest stretch of system cycles the bus may defer a runnable sub-CPU.
pub const RUN_WINDOW_CYCLES: u64 = 256;

const ID: u32 = 0x5355_4201;
const WINDOW_FLAG_R: u32 = 1;
const WINDOW_FLAG_W: u32 = 2;
const MIN_WINDOW_BASE: u64 = 0x0001_0000;
const MAX_WINDOW_END: u64 = 0xFFFF_0000;
const HALT_WORD: u32 = 0xFC00_0000;

// Nominal sub-clock costs (spec §8 only promises millisecond accuracy).
const COST_BASE: i64 = 1;
const COST_SRAM_ACCESS: i64 = 1;
const COST_PORT_ACCESS: i64 = 1;
const COST_WINDOW_ACCESS: i64 = 2;

/// IRQ source bits of the sub-side `IRQ_PENDING`: timer and doorbells.
const IRQ_TIMER: u32 = 1;
const IRQ_DOORBELL_SHIFT: u32 = 8;
const IRQ_MASK: u32 = 0x0000_FF01;

/// Result of one bus beat issued by the sub-CPU.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Beat {
    Done(u32),
    /// Unmapped, faulted, or not accessible: bus error for the sub-CPU.
    Fault,
    /// The BMC grants no sub-CPU beat right now (arbitration disabled).
    Stall,
}

/// The system bus as the sub-CPU sees it (implemented by [`Bus`]).
pub trait SubBus {
    fn sub_beat(&mut self, addr: u32, width: u8, write: bool, value: u32) -> Beat;
}

#[derive(Clone, Copy, Default)]
struct Window {
    sub_base: u32,
    bus_base: u32,
    size: u32,
    flags: u32,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Sleep {
    No,
    Halt,
    Wait,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Trap {
    Illegal,
    BusError(u32),
    /// `kind`: 1 read, 2 write, 4 fetch.
    Misaligned(u32),
}

enum Fail {
    Trap(Trap),
    Stall,
}

enum Step {
    Ran(i64),
    Stalled,
}

/// Everything the main-side registers, the SRAM window and the core share.
pub struct SubCpuShared {
    sram: Box<[u8]>,
    windows: [Window; WINDOW_COUNT],
    running: bool,
    last_cycle: u64,
    remainder: u64,
    /// Sub-clocks owed to the core; an instruction may overdraw it.
    balance: i64,
    regs: [u32; 16],
    pc: u32,
    ie: bool,
    pie: bool,
    epc: u32,
    cause: u32,
    sleep: Sleep,
    exception_slots: [u32; 4],
    irq_slots: [u32; 16],
    irq_pending: u32,
    irq_enable: u32,
    timer_count: u32,
    timer_period: u32,
    timer_phase: u32,
    m2s: [u32; 8],
    s2m: [u32; 8],
    s2m_status: u32,
    s2m_irq_enable: u32,
    bus_error: bool,
    fault_addr: u32,
}

impl SubCpuShared {
    pub fn new() -> Self {
        let mut shared = Self {
            sram: vec![0u8; SUBCPU_SRAM_SIZE as usize].into_boxed_slice(),
            windows: [Window::default(); WINDOW_COUNT],
            running: false,
            last_cycle: 0,
            remainder: 0,
            balance: 0,
            regs: [0; 16],
            pc: 0,
            ie: false,
            pie: false,
            epc: 0,
            cause: 0,
            sleep: Sleep::No,
            exception_slots: [HALT_WORD; 4],
            irq_slots: [HALT_WORD; 16],
            irq_pending: 0,
            irq_enable: 0,
            timer_count: 0,
            timer_period: 0,
            timer_phase: 0,
            m2s: [0; 8],
            s2m: [0; 8],
            s2m_status: 0,
            s2m_irq_enable: 0,
            bus_error: false,
            fault_addr: 0,
        };
        shared.reset_core();
        shared
    }

    /// Reset the CPU, its vector slots and the sub-side ports. The SRAM, the
    /// grant windows, the mailbox words and the main-side status survive.
    fn reset_core(&mut self) {
        self.regs = [0; 16];
        self.pc = 0;
        self.ie = false;
        self.pie = false;
        self.epc = 0;
        self.cause = 0;
        self.sleep = Sleep::No;
        self.exception_slots = [HALT_WORD; 4];
        self.irq_slots = [HALT_WORD; 16];
        self.irq_pending = 0;
        self.irq_enable = 0;
        self.timer_count = 0;
        self.timer_period = 0;
        self.timer_phase = 0;
        self.balance = 0;
        self.remainder = 0;
    }

    pub fn is_running(&self) -> bool {
        self.running
    }

    pub fn is_sleeping(&self) -> bool {
        self.sleep != Sleep::No
    }

    /// Level of the IRQC source towards the main CPU.
    pub fn main_irq_level(&self) -> bool {
        self.s2m_status & self.s2m_irq_enable & 0xFF != 0
    }

    pub fn pc(&self) -> u32 {
        self.pc
    }

    fn irq_valid(&self) -> bool {
        self.irq_pending & self.irq_enable & IRQ_MASK != 0
    }

    fn wake_ready(&self) -> bool {
        match self.sleep {
            Sleep::No => true,
            Sleep::Wait => self.irq_valid(),
            Sleep::Halt => self.ie && self.irq_valid(),
        }
    }

    /// System cycles until the core next needs the bus to run it (so that an
    /// effect on shared state is seen within the run window), or `None` when
    /// only the main CPU can make it runnable.
    pub fn cycles_until_event(&self) -> Option<u64> {
        if !self.running {
            return None;
        }
        if self.wake_ready() {
            return Some(RUN_WINDOW_CYCLES);
        }
        if self.timer_period != 0 {
            let clocks = u64::from(self.timer_period - self.timer_phase).max(1);
            let cycles = (clocks * SYSTEM_CYCLES_PER_CLOCK).saturating_sub(self.remainder);
            return Some(cycles.max(1));
        }
        None
    }

    /// Run the core up to system cycle `now`.
    pub fn run_to(&mut self, now: u64, bus: &mut dyn SubBus) {
        let elapsed = now.saturating_sub(self.last_cycle);
        self.last_cycle = now;
        if !self.running {
            return;
        }
        let total = self.remainder + elapsed;
        self.balance += (total / SYSTEM_CYCLES_PER_CLOCK) as i64;
        self.remainder = total % SYSTEM_CYCLES_PER_CLOCK;
        self.execute(bus);
    }

    fn advance_clocks(&mut self, clocks: u64) {
        self.timer_count = self.timer_count.wrapping_add(clocks as u32);
        if self.timer_period != 0 {
            let phase = u64::from(self.timer_phase) + clocks;
            let period = u64::from(self.timer_period);
            if phase >= period {
                self.irq_pending |= IRQ_TIMER;
            }
            self.timer_phase = (phase % period) as u32;
        }
    }

    fn execute(&mut self, bus: &mut dyn SubBus) {
        while self.running && self.balance > 0 {
            if self.sleep != Sleep::No {
                if self.wake_ready() {
                    self.sleep = Sleep::No;
                } else {
                    // Sleep through to the next timer event or the budget.
                    let to_event = if self.timer_period != 0 {
                        i64::from(self.timer_period - self.timer_phase).max(1)
                    } else {
                        i64::MAX
                    };
                    let skip = to_event.min(self.balance);
                    self.advance_clocks(skip as u64);
                    self.balance -= skip;
                    continue;
                }
            }
            if self.ie && self.irq_valid() {
                let number = (self.irq_pending & self.irq_enable & IRQ_MASK).trailing_zeros();
                self.epc = self.pc;
                self.cause = number;
                self.pie = self.ie;
                self.ie = false;
                self.pc = 0xFFFF_0100 + number * 4;
                self.balance -= COST_BASE;
                self.advance_clocks(COST_BASE as u64);
                continue;
            }
            match self.step(bus) {
                Step::Ran(cost) => {
                    self.balance -= cost;
                    self.advance_clocks(cost as u64);
                }
                Step::Stalled => {
                    // The beat could not be granted: the clocks are lost and
                    // the instruction is retried at the next run.
                    let lost = self.balance;
                    self.balance = 0;
                    self.advance_clocks(lost as u64);
                    return;
                }
            }
        }
    }

    fn enter_trap(&mut self, trap: Trap) {
        let (cause, vector) = match trap {
            Trap::Illegal => (0x8001_0000, 0xFFFF_0004),
            Trap::BusError(addr) => {
                self.bus_error = true;
                self.fault_addr = addr;
                (0x8002_0000, 0xFFFF_0008)
            }
            Trap::Misaligned(kind) => (0x8007_0000 | kind, 0xFFFF_0008),
        };
        self.epc = self.pc;
        self.cause = cause;
        self.pie = self.ie;
        self.ie = false;
        self.pc = vector;
    }

    fn fetch(&self) -> Result<u32, Trap> {
        let pc = self.pc;
        if pc & 3 != 0 {
            return Err(Trap::Misaligned(4));
        }
        if pc < SUBCPU_SRAM_SIZE {
            let at = pc as usize;
            return Ok(u32::from_be_bytes([
                self.sram[at],
                self.sram[at + 1],
                self.sram[at + 2],
                self.sram[at + 3],
            ]));
        }
        match pc {
            0xFFFF_0000 => Ok(HALT_WORD),
            0xFFFF_0004..=0xFFFF_000F => {
                Ok(self.exception_slots[((pc - 0xFFFF_0000) / 4) as usize])
            }
            0xFFFF_0100..=0xFFFF_013F => Ok(self.irq_slots[((pc - 0xFFFF_0100) / 4) as usize]),
            _ => Err(Trap::BusError(pc)),
        }
    }

    fn step(&mut self, bus: &mut dyn SubBus) -> Step {
        let raw = match self.fetch() {
            Ok(raw) => raw,
            Err(trap) => {
                self.enter_trap(trap);
                return Step::Ran(COST_BASE);
            }
        };
        match self.execute_instruction(raw, bus) {
            Ok(cost) => Step::Ran(cost),
            Err(Fail::Trap(trap)) => {
                self.enter_trap(trap);
                Step::Ran(COST_BASE)
            }
            Err(Fail::Stall) => Step::Stalled,
        }
    }

    fn reg(field: u32) -> Result<usize, Fail> {
        // Valid fields: R0-R11 and R28-R31 (spec_CPU_u §2.1).
        if (field >> 4) & 1 == (field >> 3) & (field >> 2) & 1 {
            Ok((field & 0xF) as usize)
        } else {
            Err(Fail::Trap(Trap::Illegal))
        }
    }

    fn write_reg(&mut self, index: usize, value: u32) {
        if index != 0 {
            self.regs[index] = value;
        }
    }

    fn execute_instruction(&mut self, raw: u32, bus: &mut dyn SubBus) -> Result<i64, Fail> {
        let op = raw >> 26;
        let rd_f = (raw >> 21) & 0x1F;
        let rs1_f = (raw >> 16) & 0x1F;
        let rs2_f = (raw >> 11) & 0x1F;
        let imm = (raw & 0xFFFF) as u16;
        let simm = i32::from(imm as i16) as u32;
        let next = self.pc.wrapping_add(4);
        let target = next.wrapping_add(simm);
        let mut cost = COST_BASE;
        let mut new_pc = next;

        match op {
            0x00 | 0x26 => {}
            0x01 | 0x13 | 0x14 => {
                let rd = Self::reg(rd_f)?;
                let base = Self::reg(rs1_f)?;
                let width = match op {
                    0x01 => 4,
                    0x14 => 2,
                    _ => 1,
                };
                let addr = self.regs[base].wrapping_add(simm);
                let (value, extra) = self.data_access(bus, addr, width, false, 0)?;
                self.write_reg(rd, value);
                cost += extra;
            }
            0x02 | 0x15 | 0x16 => {
                let rd = Self::reg(rd_f)?;
                let base = Self::reg(rs1_f)?;
                let width = match op {
                    0x02 => 4,
                    0x16 => 2,
                    _ => 1,
                };
                let addr = self.regs[base].wrapping_add(simm);
                let value = self.regs[rd];
                let (_, extra) = self.data_access(bus, addr, width, true, value)?;
                cost += extra;
            }
            0x03 | 0x05 | 0x06 | 0x0C..=0x12 | 0x17 => {
                let rd = Self::reg(rd_f)?;
                let a = self.regs[Self::reg(rs1_f)?];
                let b = self.regs[Self::reg(rs2_f)?];
                let result = match op {
                    0x03 => a.wrapping_add(b),
                    0x05 => a.wrapping_sub(b),
                    0x06 => u32::from((a as i32) < (b as i32)),
                    0x0C => a & b,
                    0x0D => a | b,
                    0x0E => a ^ b,
                    0x0F | 0x11 => a << (b & 31),
                    0x10 => a >> (b & 31),
                    0x12 => ((a as i32) >> (b & 31)) as u32,
                    _ => u32::from(a < b),
                };
                self.write_reg(rd, result);
            }
            0x04 => {
                let rd = Self::reg(rd_f)?;
                let a = self.regs[Self::reg(rs1_f)?];
                self.write_reg(rd, a.wrapping_add(simm));
            }
            0x07 | 0x08 => {
                // The second operand sits in the rd field of the immediate form.
                let a = self.regs[Self::reg(rs1_f)?];
                let b = self.regs[Self::reg(rd_f)?];
                if (a == b) == (op == 0x07) {
                    new_pc = target;
                }
            }
            0x09 => new_pc = target,
            0x0A => {
                self.regs[15] = next;
                new_pc = target;
            }
            0x0B | 0x21 => {
                let destination = self.regs[Self::reg(rd_f)?];
                if op == 0x21 {
                    self.regs[15] = next;
                }
                new_pc = destination;
            }
            0x3C => {
                let rd = Self::reg(rd_f)?;
                let value = (self.regs[rd] & 0xFFFF_0000) | u32::from(imm);
                self.write_reg(rd, value);
            }
            0x3D => {
                let rd = Self::reg(rd_f)?;
                let value = (self.regs[rd] & 0x0000_FFFF) | (u32::from(imm) << 16);
                self.write_reg(rd, value);
            }
            0x3E => {
                // "SRCU"; Base, A, L and I; no Extension D units.
                self.regs[1] = 0x5352_4355;
                self.regs[2] = 0x27;
                self.regs[3] = 0;
            }
            0x3F => {
                if raw & 1 != 0 {
                    if !self.irq_valid() {
                        self.sleep = Sleep::Wait;
                    }
                } else {
                    self.sleep = Sleep::Halt;
                }
            }
            0x20 => {
                new_pc = self.epc;
                self.ie = self.pie;
            }
            0x24 => {
                let rd = Self::reg(rd_f)?;
                let value = match imm {
                    0 => u32::from(self.ie) | (u32::from(self.pie) << 1),
                    1 => self.epc,
                    2 => self.cause,
                    _ => return Err(Fail::Trap(Trap::Illegal)),
                };
                self.write_reg(rd, value);
            }
            0x25 => {
                let value = self.regs[Self::reg(rs1_f)?];
                match imm {
                    0 => {
                        self.ie = value & 1 != 0;
                        self.pie = value & 2 != 0;
                    }
                    1 => self.epc = value,
                    2 => self.cause = value,
                    _ => return Err(Fail::Trap(Trap::Illegal)),
                }
            }
            _ => return Err(Fail::Trap(Trap::Illegal)),
        }
        self.pc = new_pc;
        Ok(cost)
    }

    /// One aligned load or store. Returns the loaded value and the extra
    /// sub-clocks the access costs.
    fn data_access(
        &mut self,
        bus: &mut dyn SubBus,
        addr: u32,
        width: u32,
        write: bool,
        value: u32,
    ) -> Result<(u32, i64), Fail> {
        let kind = if write { 2 } else { 1 };
        if addr % width != 0 {
            return Err(Fail::Trap(Trap::Misaligned(kind)));
        }
        let end = u64::from(addr) + u64::from(width);
        if end <= u64::from(SUBCPU_SRAM_SIZE) {
            let at = addr as usize;
            if write {
                for i in 0..width as usize {
                    self.sram[at + i] = (value >> ((width as usize - 1 - i) * 8)) as u8;
                }
                return Ok((0, COST_SRAM_ACCESS));
            }
            let loaded =
                (0..width as usize).fold(0u32, |v, i| (v << 8) | u32::from(self.sram[at + i]));
            return Ok((loaded, COST_SRAM_ACCESS));
        }
        if addr >= 0xFFFF_0000 {
            return match self.local_access(addr, width, write, value) {
                Some(loaded) => Ok((loaded, COST_PORT_ACCESS)),
                None => Err(Fail::Trap(Trap::BusError(addr))),
            };
        }
        let Some(bus_addr) = self.translate(addr, width, write) else {
            return Err(Fail::Trap(Trap::BusError(addr)));
        };
        match bus.sub_beat(bus_addr, width as u8, write, value) {
            Beat::Done(loaded) => Ok((loaded, COST_WINDOW_ACCESS)),
            Beat::Fault => Err(Fail::Trap(Trap::BusError(addr))),
            Beat::Stall => Err(Fail::Stall),
        }
    }

    /// Grant-window lookup and the fixed list of reachable bus targets.
    fn translate(&self, addr: u32, width: u32, write: bool) -> Option<u32> {
        let need = if write { WINDOW_FLAG_W } else { WINDOW_FLAG_R };
        let end = u64::from(addr) + u64::from(width);
        for window in &self.windows {
            if window.size == 0 || window.flags & need == 0 {
                continue;
            }
            let start = u64::from(window.sub_base);
            let window_end = start + u64::from(window.size);
            if !(start..window_end).contains(&u64::from(addr)) {
                continue;
            }
            // A window must lie in the translated part of the sub address
            // space, and the access must not leave it.
            if start < MIN_WINDOW_BASE || window_end > MAX_WINDOW_END || end > window_end {
                return None;
            }
            let bus_addr = u64::from(window.bus_base) + (u64::from(addr) - start);
            return target_allowed(bus_addr, u64::from(width)).then_some(bus_addr as u32);
        }
        None
    }

    /// CPU-private MMIO at `0xFFFF0000`: vector slots, CPU state, ports.
    /// `None` is a bus error.
    fn local_access(&mut self, addr: u32, width: u32, write: bool, value: u32) -> Option<u32> {
        let word_addr = addr & !3;
        let offset = addr - 0xFFFF_0000;
        let port = (0x400..0x500).contains(&offset);
        if port && width != 4 {
            return None;
        }
        if !write {
            let word = self.local_read_word(word_addr)?;
            let shift = (4 - (addr & 3) - width) * 8;
            let mask = if width == 4 {
                u32::MAX
            } else {
                (1u32 << (width * 8)) - 1
            };
            return Some((word >> shift) & mask);
        }
        match offset {
            0x004..=0x00F | 0x100..=0x13F => {
                let old = self.local_read_word(word_addr)?;
                let shift = (4 - (addr & 3) - width) * 8;
                let mask = if width == 4 {
                    u32::MAX
                } else {
                    ((1u32 << (width * 8)) - 1) << shift
                };
                let merged = (old & !mask) | ((value << shift) & mask);
                if offset < 0x100 {
                    self.exception_slots[(offset / 4) as usize] = merged;
                } else {
                    self.irq_slots[((offset - 0x100) / 4) as usize] = merged;
                }
                Some(0)
            }
            0x000..=0x003 => Some(0),
            0x200..=0x293 => Some(0), // CPU state is read-only
            0x400..=0x4FF => self.port_write(offset - 0x400, value).then_some(0),
            _ => None,
        }
    }

    fn local_read_word(&self, word_addr: u32) -> Option<u32> {
        let offset = word_addr - 0xFFFF_0000;
        match offset {
            0x000 => Some(HALT_WORD),
            0x004..=0x00F => Some(self.exception_slots[(offset / 4) as usize]),
            0x100..=0x13F => Some(self.irq_slots[((offset - 0x100) / 4) as usize]),
            0x200..=0x27F => {
                let n = ((offset - 0x200) / 4) as usize;
                Some(match n {
                    0 => 0,
                    1..=11 => self.regs[n],
                    28..=31 => self.regs[n - 16],
                    _ => 0,
                })
            }
            0x280 => Some(self.pc),
            0x284 => Some(self.epc),
            0x288 => Some(self.cause),
            0x28C => Some(u32::from(self.ie) | (u32::from(self.pie) << 1)),
            0x290 => Some(0),
            0x400..=0x4FF => Some(self.port_read(offset - 0x400)),
            _ => None,
        }
    }

    fn port_read(&self, offset: u32) -> u32 {
        match offset {
            0x00 => self.irq_pending & IRQ_MASK,
            0x04 => self.irq_enable,
            0x08 => self.timer_count,
            0x0C => self.timer_period,
            0x20..=0x3F => self.m2s[((offset - 0x20) / 4) as usize],
            0x40..=0x5F => self.s2m[((offset - 0x40) / 4) as usize],
            _ => 0,
        }
    }

    fn port_write(&mut self, offset: u32, value: u32) -> bool {
        match offset {
            0x00 => self.irq_pending &= !value,
            0x04 => self.irq_enable = value & IRQ_MASK,
            0x0C => {
                self.timer_period = value;
                self.timer_phase = 0;
            }
            0x40..=0x5F => self.s2m[((offset - 0x40) / 4) as usize] = value,
            0x60 => self.s2m_status |= value & 0xFF,
            _ => {}
        }
        true
    }

    fn control_read_word(&self, offset: u32) -> u32 {
        match offset {
            0x000 => ID,
            0x004 => u32::from(self.running),
            0x008 => {
                u32::from(self.running)
                    | (u32::from(self.running && self.sleep != Sleep::No) << 1)
                    | (u32::from(self.bus_error) << 2)
            }
            0x00C => self.fault_addr,
            0x014 => self.s2m_status,
            0x01C => self.s2m_irq_enable,
            0x020..=0x03F => self.m2s[((offset - 0x020) / 4) as usize],
            0x040..=0x05F => self.s2m[((offset - 0x040) / 4) as usize],
            0x100..=0x17F => {
                let window = &self.windows[((offset - 0x100) / 16) as usize];
                match (offset / 4) & 3 {
                    0 => window.sub_base,
                    1 => window.bus_base,
                    2 => window.size,
                    _ => window.flags,
                }
            }
            0x200 => SUBCPU_SRAM_SIZE,
            0x204 => SUBCPU_CLOCK_HZ,
            0x208 => WINDOW_COUNT as u32,
            _ => 0,
        }
    }

    fn control_write_byte(&mut self, offset: u32, lane: u32, value: u8) {
        let shift = (3 - lane) * 8;
        let merge = |old: u32| (old & !(0xFFu32 << shift)) | (u32::from(value) << shift);
        match offset {
            0x004 if lane == 3 => {
                let run = value & 1 != 0;
                if run != self.running {
                    self.reset_core();
                    self.running = run;
                }
            }
            0x008 if lane == 3 => {
                if value & 4 != 0 {
                    self.bus_error = false;
                }
            }
            0x010 if lane == 3 => self.irq_pending |= u32::from(value) << IRQ_DOORBELL_SHIFT,
            0x018 if lane == 3 => self.s2m_status &= !u32::from(value),
            0x01C if lane == 3 => self.s2m_irq_enable = u32::from(value),
            0x020..=0x03F => {
                let i = ((offset - 0x020) / 4) as usize;
                self.m2s[i] = merge(self.m2s[i]);
            }
            0x100..=0x17F => {
                let window = &mut self.windows[((offset - 0x100) / 16) as usize];
                match (offset / 4) & 3 {
                    0 => window.sub_base = merge(window.sub_base),
                    1 => window.bus_base = merge(window.bus_base),
                    2 => window.size = merge(window.size),
                    _ => window.flags = merge(window.flags),
                }
            }
            _ => {}
        }
    }
}

impl Default for SubCpuShared {
    fn default() -> Self {
        Self::new()
    }
}

/// Reachable bus targets (spec_SubCPU §4): Main RAM, VRAM and PCMRAM, the
/// MMIO of VDP..DMAC, and the expansion-card apertures. The BMC, this
/// device's own registers, the BIOS ROM and the CPU-reserved area are never
/// reachable, so the sub-CPU cannot widen its own grants.
fn target_allowed(addr: u64, width: u64) -> bool {
    const RANGES: [(u64, u64); 3] = [
        (0x0000_0000, 0x1810_0000),
        (0x8000_0000, 0x8006_0000),
        (0xA000_0000, 0xB000_0000),
    ];
    let end = addr + width;
    RANGES
        .iter()
        .any(|&(start, limit)| addr >= start && end <= limit)
}

struct SubCpuControl(Rc<RefCell<SubCpuShared>>);

impl Device for SubCpuControl {
    fn read(&mut self, addr: u32) -> u8 {
        let word = self.0.borrow().control_read_word(addr & !3);
        (word >> ((3 - (addr & 3)) * 8)) as u8
    }

    fn debug_read(&mut self, addr: u32) -> Option<u8> {
        Some(self.read(addr))
    }

    fn write(&mut self, addr: u32, value: u8) {
        self.0
            .borrow_mut()
            .control_write_byte(addr & !3, addr & 3, value);
    }

    fn size(&self) -> u32 {
        SUBCPU_CTRL_SIZE
    }
}

struct SubCpuSram(Rc<RefCell<SubCpuShared>>);

impl Device for SubCpuSram {
    fn read(&mut self, addr: u32) -> u8 {
        self.0.borrow().sram[addr as usize]
    }

    fn debug_read(&mut self, addr: u32) -> Option<u8> {
        self.0.borrow().sram.get(addr as usize).copied()
    }

    fn write(&mut self, addr: u32, value: u8) {
        self.0.borrow_mut().sram[addr as usize] = value;
    }

    fn size(&self) -> u32 {
        SUBCPU_SRAM_SIZE
    }
}

/// Map the sub-CPU's registers and SRAM window and attach it to the bus.
/// Call after `connect_bmc_dmac` so the BMC reports the feature.
pub fn connect_subcpu(bus: &mut Bus) -> Rc<RefCell<SubCpuShared>> {
    let shared = Rc::new(RefCell::new(SubCpuShared::new()));
    bus.add_device(
        SUBCPU_CTRL_BASE,
        "Sub-CPU control",
        Box::new(SubCpuControl(Rc::clone(&shared))),
    );
    bus.add_device(
        SUBCPU_SRAM_BASE,
        "Sub-CPU SRAM",
        Box::new(SubCpuSram(Rc::clone(&shared))),
    );
    bus.attach_subcpu(Rc::clone(&shared));
    shared
}

/// `subcpu.enabled` of `config_path` (default `false`; spec_SubCPU §2).
pub fn subcpu_enabled_from_config(config_path: &Path) -> Result<bool, String> {
    let contents = match std::fs::read_to_string(config_path) {
        Ok(contents) => contents,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(format!("cannot read {}: {error}", config_path.display())),
    };
    subcpu_enabled_from_yaml(&contents)
}

pub fn subcpu_enabled_from_yaml(contents: &str) -> Result<bool, String> {
    if contents.is_empty() {
        return Ok(false);
    }
    let root: yaml_serde::Value =
        yaml_serde::from_str(contents).map_err(|error| format!("invalid YAML: {error}"))?;
    let Some(section) = root.get("subcpu") else {
        return Ok(false);
    };
    if section.is_null() {
        return Ok(false);
    }
    let table = section.as_mapping().ok_or("`subcpu` must be a mapping")?;
    match table.get("enabled") {
        None => Ok(false),
        Some(value) => value
            .as_bool()
            .ok_or_else(|| "`subcpu.enabled` must be true or false".to_owned()),
    }
}

/// Connect the sub-CPU when `config.yaml` enables it.
pub fn connect_subcpu_from_config(
    config_path: &Path,
    bus: &mut Bus,
) -> Result<Option<Rc<RefCell<SubCpuShared>>>, String> {
    Ok(subcpu_enabled_from_config(config_path)?.then(|| connect_subcpu(bus)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn register_field_validity_follows_the_spec() {
        let valid: Vec<u32> = (0..32).filter(|&f| SubCpuShared::reg(f).is_ok()).collect();
        let expected: Vec<u32> = (0..=11).chain(28..=31).collect();
        assert_eq!(valid, expected);
        for f in 28..=31 {
            assert_eq!(SubCpuShared::reg(f).ok(), Some((f - 16) as usize));
        }
    }

    #[test]
    fn reachable_targets_exclude_the_control_plane() {
        assert!(target_allowed(0x0000_0000, 4));
        assert!(target_allowed(0x1800_0000, 4));
        assert!(target_allowed(0x8002_0800, 1));
        assert!(target_allowed(0xA000_0000, 4));
        for blocked in [
            0x8006_0000u64,
            0x8007_0000,
            0x8008_0000,
            0xFF00_0000,
            0xFFFF_0000,
        ] {
            assert!(!target_allowed(blocked, 4), "{blocked:#x}");
        }
        assert!(
            !target_allowed(0x8005_FFFE, 4),
            "an access may not straddle the limit"
        );
    }

    #[test]
    fn config_key_defaults_to_disabled() {
        assert_eq!(subcpu_enabled_from_yaml(""), Ok(false));
        assert_eq!(subcpu_enabled_from_yaml("memory: {}\n"), Ok(false));
        assert_eq!(
            subcpu_enabled_from_yaml("subcpu:\n  enabled: true\n"),
            Ok(true)
        );
        assert!(subcpu_enabled_from_yaml("subcpu:\n  enabled: 3\n").is_err());
        assert!(subcpu_enabled_from_yaml("subcpu: 1\n").is_err());
    }
}
