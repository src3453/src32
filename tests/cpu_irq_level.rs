//! Level-sensitive IRQ input and the WAIT instruction (doc/spec_CPU.md §4.6)
//! on every CPU kind.

use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::cpu::INTERRUPT_VECTOR;
use cpt32::devices::ram::connect_ram;

const KINDS: &[CpuKind] = &[
    CpuKind::Scalar,
    CpuKind::Cached,
    CpuKind::CachedRelaxed,
    CpuKind::Pipelined,
    #[cfg(feature = "jit")]
    CpuKind::Jit,
    #[cfg(feature = "jit")]
    CpuKind::JitRelaxed,
];

fn i(op: u32, rd: u32, rs1: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | u32::from(imm as u16)
}

fn addi(rd: u32, rs1: u32, imm: i16) -> u32 {
    i(0x04, rd, rs1, imm)
}

fn mtsr_status(rs: u32) -> u32 {
    i(0x25, 0, rs, 0)
}

const HALT: u32 = 0x3F << 26;
const WAIT: u32 = HALT | 1;
const IRET: u32 = 0x20 << 26;

fn boot(kind: CpuKind, program: &[u32]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    let image: Vec<u8> = program.iter().flat_map(|w| w.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu
}

/// A request that nobody acknowledges is taken again after every IRET, and it
/// stops as soon as the source goes away.
#[test]
fn unacknowledged_request_reenters_until_the_line_drops() {
    for &kind in KINDS {
        let mut cpu = boot(kind, &[addi(1, 1, 1), i(0x09, 0, 0, -8)]);
        // IRQ 0: count the entry in R20, then IRET from the next slot.
        cpu.write_mem_u32_be(INTERRUPT_VECTOR, addi(20, 20, 1));
        cpu.write_mem_u32_be(INTERRUPT_VECTOR + 4, IRET);
        cpu.run(64);
        assert_eq!(cpu.read_reg(20), 0, "{kind:?}");
        cpu.set_irq_input(true, 0);
        cpu.run(200);
        let entries = cpu.read_reg(20);
        assert!(entries > 3, "{kind:?} entered {entries} times");
        cpu.set_irq_input(false, 0);
        cpu.run(50);
        let settled = cpu.read_reg(20);
        cpu.run(200);
        assert_eq!(cpu.read_reg(20), settled, "{kind:?}");
        assert!(cpu.read_reg(1) > 0, "{kind:?} main loop starved");
    }
}

/// With IE = 0, WAIT sleeps until any request and then continues at the next
/// instruction without entering a handler.
#[test]
fn wait_wakes_on_a_request_while_interrupts_are_masked() {
    for &kind in KINDS {
        let mut cpu = boot(
            kind,
            &[mtsr_status(0), WAIT, addi(1, 0, 7), HALT],
        );
        cpu.write_mem_u32_be(INTERRUPT_VECTOR + 8, addi(20, 20, 1));
        cpu.run(64);
        assert!(!cpu.is_running(), "{kind:?} WAIT must sleep");
        assert_eq!(cpu.read_reg(1), 0, "{kind:?}");
        assert_eq!(cpu.pc(), 8, "{kind:?}");

        cpu.set_irq_input(true, 2);
        cpu.run(64);
        assert_eq!(cpu.read_reg(1), 7, "{kind:?} continued after WAIT");
        assert_eq!(cpu.read_reg(20), 0, "{kind:?} no handler with IE = 0");
        assert!(!cpu.irq_enabled(), "{kind:?}");
        assert!(!cpu.is_running(), "{kind:?} stopped at the HALT");
    }
}

/// A request that is already up when WAIT executes makes it a no-op, so the
/// "check a flag, then sleep" sequence cannot lose a wake-up.
#[test]
fn wait_with_a_request_already_up_does_not_sleep() {
    for &kind in KINDS {
        let mut cpu = boot(
            kind,
            &[mtsr_status(0), WAIT, addi(1, 0, 7), HALT],
        );
        cpu.set_irq_input(true, 2);
        cpu.run(64);
        assert_eq!(cpu.read_reg(1), 7, "{kind:?}");
        assert!(!cpu.is_running(), "{kind:?}");
    }
}

/// With IE = 1 a waiting CPU takes the interrupt; EPC is the instruction
/// after WAIT, like HALT.
#[test]
fn wait_with_interrupts_enabled_takes_the_interrupt() {
    for &kind in KINDS {
        let mut cpu = boot(kind, &[WAIT, addi(1, 0, 7), HALT]);
        cpu.write_mem_u32_be(INTERRUPT_VECTOR + 8, addi(20, 20, 1));
        cpu.write_mem_u32_be(INTERRUPT_VECTOR + 12, IRET);
        cpu.run(32);
        assert!(!cpu.is_running(), "{kind:?}");
        cpu.set_irq_input(true, 2);
        for _ in 0..64 {
            cpu.run(1);
            if !cpu.irq_enabled() {
                cpu.set_irq_input(false, 2);
            }
        }
        assert_eq!(cpu.read_reg(20), 1, "{kind:?} handler ran once");
        assert_eq!(cpu.read_reg(1), 7, "{kind:?} returned past WAIT");
        assert_eq!(cpu.irq_cause(), 2, "{kind:?}");
        assert_eq!(cpu.epc(), 4, "{kind:?}");
    }
}

/// Plain HALT is not woken by a request while IE = 0.
#[test]
fn halt_stays_stopped_while_interrupts_are_masked() {
    for &kind in KINDS {
        let mut cpu = boot(kind, &[mtsr_status(0), HALT, addi(1, 0, 7), HALT]);
        cpu.run(32);
        cpu.set_irq_input(true, 2);
        cpu.run(64);
        assert!(!cpu.is_running(), "{kind:?}");
        assert_eq!(cpu.read_reg(1), 0, "{kind:?}");
    }
}

/// Every IRQ slot resets to HALT, so an unhandled IRQ stops at its own slot.
#[test]
fn unhandled_irq_stops_at_its_own_slot() {
    for &kind in KINDS {
        let mut cpu = boot(kind, &[addi(1, 1, 1), i(0x09, 0, 0, -8)]);
        cpu.set_irq_input(true, 5);
        cpu.run(64);
        assert!(!cpu.is_running(), "{kind:?}");
        assert_eq!(cpu.irq_cause(), 5, "{kind:?}");
        assert_eq!(cpu.read_mem_u32_be(INTERRUPT_VECTOR + 5 * 4), HALT, "{kind:?}");
    }
}
