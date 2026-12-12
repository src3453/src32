// Extension D (doc/spec_CPU_dispatch.md): DIS grouping on the `dispatch` CPU,
// and DIS / CPUID R3 on the CPUs without the extension.
use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::ram::connect_ram;

const HALT: u32 = 0x3F << 26;
const CPUID: u32 = 0x3E << 26;

fn dis(count: i16) -> u32 {
    (0x26 << 26) | u32::from(count as u16)
}
fn addi(rd: u32, rs1: u32, imm: i16) -> u32 {
    (0x04 << 26) | (rd << 21) | (rs1 << 16) | u32::from(imm as u16)
}
fn reg_op(op: u32, rd: u32, rs1: u32, rs2: u32) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | (rs2 << 11)
}

fn run(kind: CpuKind, words: &[u32]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    let image: Vec<u8> = words.iter().chain([&HALT]).flat_map(|w| w.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu.run(1000);
    assert!(!cpu.is_running(), "{kind:?} did not halt");
    cpu
}

/// Cycles of a program without its HALT.
fn cycles(words: &[u32]) -> u128 {
    run(CpuKind::Dispatch, words).running_cycles() - run(CpuKind::Dispatch, &[]).running_cycles()
}

const KINDS: [CpuKind; 4] = [CpuKind::Scalar, CpuKind::Cached, CpuKind::Pipelined, CpuKind::Dispatch];

#[test]
fn a_group_of_independent_instructions_takes_one_cycle() {
    assert_eq!(cycles(&[addi(1, 0, 1), addi(2, 0, 2)]), 2);
    assert_eq!(cycles(&[dis(2), addi(1, 0, 1), addi(2, 0, 2)]), 1);
    // A later write of an earlier source is allowed in the same cycle.
    assert_eq!(cycles(&[dis(2), addi(2, 1, 0), addi(1, 0, 9)]), 1);
}

#[test]
fn ignored_counts_issue_one_at_a_time() {
    for count in [-1, i16::MIN, 0, 1, 3, i16::MAX] {
        assert_eq!(cycles(&[dis(count), addi(1, 0, 1), addi(2, 0, 2)]), 3, "DIS {count}");
    }
}

#[test]
fn dependencies_split_the_group_without_changing_results() {
    let cases: [&[u32]; 4] = [
        &[dis(2), addi(1, 0, 5), addi(2, 1, 1)],           // true dependency
        &[dis(2), addi(1, 0, 5), addi(1, 0, 6)],           // same destination
        &[dis(2), (0x02 << 26) | (1 << 21) | 0x100, (0x01 << 26) | (2 << 21) | 0x100], // two accesses
        &[dis(2), reg_op(0x18, 1, 0, 0), reg_op(0x18, 2, 0, 0)], // two multiplies
    ];
    let expected = [2, 2, 2, 6];
    for (words, expected) in cases.iter().zip(expected) {
        assert_eq!(cycles(words), expected, "{words:08X?}");
        let grouped = run(CpuKind::Dispatch, words);
        let reference = run(CpuKind::Scalar, words);
        for reg in 0..32 {
            assert_eq!(grouped.read_reg(reg), reference.read_reg(reg), "R{reg}");
        }
    }
}

#[test]
fn load_use_and_branch_penalties() {
    let load = (0x01 << 26) | (1 << 21) | 0x100;
    assert_eq!(cycles(&[load, addi(2, 1, 1)]), 3);
    assert_eq!(cycles(&[load, addi(2, 0, 1)]), 2);
    // Forward branch, taken: mispredicted. Not taken: free.
    assert_eq!(cycles(&[reg_op(0x07, 0, 0, 0) | 4, addi(1, 0, 1)]), 3);
    assert_eq!(cycles(&[(0x08 << 26) | 4, addi(1, 0, 1)]), 2);
}

#[test]
fn cpuid_reports_the_execution_units_only_with_extension_d() {
    for kind in KINDS {
        let cpu = run(kind, &[addi(3, 0, 77), CPUID]);
        let dispatch = kind == CpuKind::Dispatch;
        assert_eq!(cpu.read_reg(3), if dispatch { 2 } else { 0 }, "{kind:?}");
        assert_eq!(cpu.read_reg(2) & 0x1000 != 0, dispatch, "{kind:?}");
    }
}

#[test]
fn every_cpu_runs_dis_with_sequential_results() {
    let words = [addi(4, 0, 3), dis(2), addi(1, 4, 1), addi(2, 1, 1), dis(-5), CPUID, addi(5, 3, 40)];
    for kind in KINDS {
        let cpu = run(kind, &words);
        assert_eq!((cpu.read_reg(4), cpu.read_reg(5) - cpu.read_reg(3)), (3, 40), "{kind:?}");
        assert_eq!(cpu.instructions_executed(), words.len() as u128 + 1, "{kind:?}");
    }
}
