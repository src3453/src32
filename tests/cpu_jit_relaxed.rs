//! `jit-relaxed` (doc/cpu-jit-design.md): native regions, IRQs sampled
//! between runs, blocks revalidated by their physical page generation.
//! Without IRQs the architectural state matches cached-relaxed at every run
//! boundary; with IRQs only acceptance may move to a basic-block boundary.
#![cfg(feature = "jit")]

use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::ram::connect_ram;

fn r(op: u32, rd: u32, a: u32, b: u32) -> u32 {
    (op << 26) | (rd << 21) | (a << 16) | (b << 11)
}

fn i(op: u32, rd: u32, a: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (a << 16) | u32::from(imm as u16)
}

fn boot(kind: CpuKind, words: &[u32]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    // Compile at the second visit so short tests exercise native code.
    cpu.set_jit_tier_thresholds(2, 0);
    let image: Vec<u8> = words.iter().flat_map(|word| word.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu.set_pc(0);
    cpu
}

fn same(a: &AnyCpu, b: &AnyCpu) {
    for reg in 0..32 {
        assert_eq!(a.read_reg(reg), b.read_reg(reg), "R{reg}, PC={:#x}", a.pc());
    }
    assert_eq!(a.pc(), b.pc());
    assert_eq!(a.cycles(), b.cycles());
    assert_eq!(a.running_cycles(), b.running_cycles());
    assert_eq!(a.instructions_executed(), b.instructions_executed());
    assert_eq!(a.is_running(), b.is_running());
}

#[test]
fn kind_parses_and_reports_relaxed() {
    assert_eq!("jit-relaxed".parse::<CpuKind>(), Ok(CpuKind::JitRelaxed));
    assert_eq!(CpuKind::JitRelaxed.as_str(), "jit-relaxed");
    let cpu = boot(CpuKind::JitRelaxed, &[]);
    assert_eq!(cpu.kind(), CpuKind::JitRelaxed);
    assert_eq!(boot(CpuKind::Jit, &[]).kind(), CpuKind::Jit);
}

/// A loop of several basic blocks (an inner `if`, a load/store, a back edge
/// and a call every 64 iterations) runs as one region: internal branches
/// stay in native code, so a run covers many blocks. State matches
/// cached-relaxed at every run boundary.
#[test]
fn multi_block_loops_run_as_one_region() {
    let words = [
        i(0x04, 9, 0, 0),
        i(0x04, 10, 0, 3),
        i(0x04, 13, 0, 63),
        // loop: 12
        i(0x04, 9, 9, 1),
        r(0x0c, 11, 9, 10),
        i(0x08, 11, 0, 8), // BNE R11, R0 -> 32 (skip the store)
        i(0x04, 5, 5, 1),
        i(0x02, 5, 0, 0x1000), // ST
        // 32
        i(0x01, 6, 0, 0x1000), // LD
        r(0x0c, 12, 9, 13),
        i(0x08, 12, 0, -32), // BNE R12, R0 -> 12
        i(0x0a, 0, 0, 8),    // JAL 56
        r(0x03, 7, 7, 6),
        i(0x09, 0, 0, -44), // JMP 12
        // 56: subroutine
        i(0x04, 8, 8, 2),
        i(0x0b, 31, 0, 0), // JR R31
    ];
    let mut cached = boot(CpuKind::CachedRelaxed, &words);
    let mut jit = boot(CpuKind::JitRelaxed, &words);
    for step in 0..5_000 {
        let budget = [1, 7, 300, 13, 2, 1000][step % 6];
        cached.run(budget);
        jit.run(budget);
        same(&cached, &jit);
        assert_eq!(cached.read_mem_u32_be(0x1000), jit.read_mem_u32_be(0x1000));
    }
    let before = jit.jit_stats().unwrap();
    cached.run(1_000_000);
    jit.run(1_000_000);
    same(&cached, &jit);
    let stats = jit.jit_stats().unwrap();
    assert_eq!(stats.compile_failures, 0, "{stats:?}");
    let instructions = stats.native_instructions - before.native_instructions;
    let runs = u128::from(stats.native_batches - before.native_batches);
    assert!(instructions > 900_000, "{stats:?}");
    // Basic blocks here are 2-5 instructions; whole loop iterations per run
    // show that internal branches did not return to Rust.
    assert!(instructions >= 20 * runs, "{instructions} in {runs} runs");
}

#[test]
fn alu_memory_and_self_modifying_stores_match_cached_relaxed() {
    let addi = i(0x04, 5, 5, 0);
    let mut words = vec![
        i(0x04, 12, 0, 7),
        i(0x04, 13, 0, 0xff),
        i(0x3c, 14, 0, addi as i16),
        i(0x3d, 14, 0, (addi >> 16) as i16),
    ];
    let start = words.len() as i16 * 4;
    words.extend([
        i(0x04, 1, 1, 1),
        i(0x02, 1, 0, 0x1000), // ST
        i(0x01, 2, 0, 0x1000), // LD
        i(0x15, 1, 0, 0x1005), // STB
        i(0x13, 3, 0, 0x1005), // LDB
        i(0x16, 2, 0, 0x100a), // STH
        i(0x14, 4, 0, 0x100a), // LDH
        r(0x18, 7, 1, 12),     // MUL
        r(0x19, 8, 1, 12),     // DIV
        // R11 = ADDI R5,R5,(R1 >> 7) & 0xFF: changes once per 128 iterations.
        r(0x10, 11, 1, 12),
        r(0x0c, 11, 11, 13),
        r(0x0d, 11, 11, 14),
        i(0x02, 11, 0, 0x2000), // phase 2 retargets this store at the ADDI
        r(0x18, 6, 1, 2),
    ]);
    let addi_address = words.len() as i16 * 4;
    words.push(addi);
    words.push(i(0x09, 0, 0, start - (words.len() as i16 + 1) * 4));
    let mut cached = boot(CpuKind::CachedRelaxed, &words);
    let mut jit = boot(CpuKind::JitRelaxed, &words);
    let lockstep = |cached: &mut AnyCpu, jit: &mut AnyCpu| {
        for step in 0..20_000 {
            let budget = [1, 5, 13, 40, 300, 2][step % 6];
            cached.run(budget);
            jit.run(budget);
            same(cached, jit);
            for address in [0x1000, 0x1004, 0x1008, 0x2000, addi_address as u32] {
                assert_eq!(
                    cached.read_mem_u32_be(address),
                    jit.read_mem_u32_be(address)
                );
            }
        }
    };
    // Phase 1: data stores to another page; blocks stay valid.
    lockstep(&mut cached, &mut jit);
    let stats = jit.jit_stats().unwrap();
    assert_eq!(stats.compile_failures, 0, "{stats:?}");
    assert!(stats.native_instructions > 100_000, "{stats:?}");
    assert_eq!(stats.invalidations, 0, "{stats:?}");
    // Seven loads/stores per 17 instructions, almost all through the
    // software TLB without the Rust helper.
    assert!(stats.fast_page_fills > 0, "{stats:?}");
    assert!(
        stats.memory_helper_calls * 100 < stats.native_instructions as u64,
        "{stats:?}"
    );
    // Phase 2: each iteration rewrites an instruction later in its own block.
    for cpu in [&mut cached, &mut jit] {
        cpu.write_mem_u32_be(start as u32 + 48, i(0x02, 11, 0, addi_address));
    }
    lockstep(&mut cached, &mut jit);
    let stats = jit.jit_stats().unwrap();
    assert!(stats.invalidations > 0, "{stats:?}");
    assert!(jit.read_reg(5) > 0);
}

#[test]
fn mmio_and_unsupported_instructions_fall_back_between_blocks() {
    // The IRQC MMIO store and HALT run in the interpreter between blocks.
    let words = [
        i(0x3d, 9, 0, -1), // R9 = 0xFFFF_0000
        i(0x04, 1, 1, 1),
        i(0x04, 2, 2, 3),
        i(0x16, 0, 9, 0x44), // STH to IRQC MMIO
        i(0x04, 3, 3, 1),
        i(0x04, 4, 0, 2000),
        i(0x08, 1, 4, 4), // BNE R1, R4: skip HALT
        r(0x3f, 0, 0, 0), // HALT
        i(0x09, 0, 0, -32),
    ];
    let mut cached = boot(CpuKind::CachedRelaxed, &words);
    let mut jit = boot(CpuKind::JitRelaxed, &words);
    for step in 0..4_000 {
        let budget = [7, 1, 64, 3][step % 4];
        cached.run(budget);
        jit.run(budget);
        same(&cached, &jit);
    }
    assert!(!jit.is_running());
    assert_eq!(jit.read_reg(1), 2000);
    let stats = jit.jit_stats().unwrap();
    assert!(stats.native_instructions > 1000, "{stats:?}");
}

#[test]
fn timer_irq_is_accepted_at_a_block_boundary() {
    use cpt32::devices::pec::timing::connect_pec_timer_rtc;
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    connect_pec_timer_rtc(&mut bus);
    let mut cpu = AnyCpu::new(CpuKind::JitRelaxed, bus);
    cpu.set_jit_tier_thresholds(2, 0);
    // Increment R1 in a native loop. IRQ4 increments R2 and IRETs.
    let words = [i(4, 1, 1, 1), i(4, 3, 3, 2), i(9, 0, 0, -12)];
    let image: Vec<u8> = words.iter().flat_map(|word| word.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu.write_mem_u32_be(0xffff_0110, i(4, 2, 2, 1));
    // Acknowledge IRQC source 4 (the request is a level), then IRET.
    cpu.write_mem_u32_be(0xffff_0114, i(0x15, 26, 27, 0)); // STB R26, [R27]
    cpu.write_mem_u32_be(0xffff_0118, 0x8000_0000); // IRET
    cpu.write_reg(26, 1 << 4).unwrap();
    cpu.write_reg(27, 0xffff_0041).unwrap();
    cpu.write_mem_u8(0xffff_0045, 1 << 4);
    cpu.write_mem_u32_be(0x8004_0184, 1);
    cpu.write_mem_u32_be(0x8004_0410, 73);
    cpu.write_mem_u32_be(0x8004_0400, 12);
    cpu.run(500);
    let stats = cpu.jit_stats().unwrap();
    assert!(stats.native_instructions > 0, "{stats:?}");
    assert_eq!(cpu.irq_cause(), 4);
    assert!(cpu.irq_enabled());
    assert_eq!(cpu.read_reg(2), 1);
    assert!(cpu.read_reg(1) > 100);
}
