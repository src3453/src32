//! Debugger breakpoints: `run` stops in front of the instruction in every
//! engine that supports them, and continuing gets past it.
use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::ram::connect_ram;

fn i(op: u32, rd: u32, a: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (a << 16) | u32::from(imm as u16)
}

fn boot(kind: CpuKind) -> AnyCpu {
    let words = [
        i(0x04, 1, 1, 1), // 0: ADDI R1, R1, 1
        i(0x04, 2, 2, 1), // 4: ADDI R2, R2, 1
        i(0x04, 3, 3, 1), // 8: ADDI R3, R3, 1
        i(0x09, 0, 0, -16), // 12: JMP 0
    ];
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    let image: Vec<u8> = words.iter().flat_map(|word| word.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu.set_pc(0);
    cpu
}

fn stops_and_continues(kind: CpuKind) {
    let mut cpu = boot(kind);
    // Hot before the breakpoint exists, so compiled code has to be dropped.
    cpu.run(50_000);
    assert_eq!(cpu.take_breakpoint_hit(), None);
    assert!(cpu.set_breakpoints(&[8]));
    let mut previous = None;
    for _ in 0..2_000 {
        cpu.run(10_000);
        assert_eq!(cpu.take_breakpoint_hit(), Some(8), "{kind:?}");
        assert_eq!(cpu.pc(), 8);
        // R2 of this iteration is done and R3 is not.
        assert_eq!(cpu.read_reg(2), cpu.read_reg(3) + 1);
        if let Some(previous) = previous {
            assert_eq!(cpu.read_reg(2), previous + 1, "exactly one iteration");
        }
        previous = Some(cpu.read_reg(2));
    }
    assert!(cpu.set_breakpoints(&[]));
    let before = cpu.read_reg(2);
    cpu.run(10_000);
    assert_eq!(cpu.take_breakpoint_hit(), None);
    assert!(cpu.read_reg(2) > before + 10);
}

#[test]
fn interpreters_stop_at_breakpoints() {
    for kind in [CpuKind::Scalar, CpuKind::Cached, CpuKind::CachedRelaxed] {
        stops_and_continues(kind);
    }
}

#[cfg(feature = "jit")]
#[test]
fn native_code_stops_at_breakpoints() {
    stops_and_continues(CpuKind::Jit);
    stops_and_continues(CpuKind::JitRelaxed);
}

#[test]
fn the_pipeline_reports_that_it_has_none() {
    assert!(!boot(CpuKind::Pipelined).set_breakpoints(&[8]));
}
