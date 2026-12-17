//! Extension a on every CPU engine: results, hazards, traps, interrupts.
//! User-mode permission checks are in `cpu_privilege` and `tests/cpu_vm.rs`.

use cpt32::bus::{Bus, connect_devices};
use cpt32::cpu::IRQ_VECTOR_BASE;
use cpt32::cpu_select::{AnyCpu, CpuKind};

const ILLEGAL_VECTOR: u32 = 0xFFFF_0004;
const FAULT_VECTOR: u32 = 0xFFFF_0008;
const HANDLER: u32 = 0x400;
const DATA: u32 = 0x1000;
const HALT: u32 = 0x3F << 26;
const IRET: u32 = 0x20 << 26;
const FENCE: u32 = (0x39 << 26) | (0x2F << 20);

fn kinds() -> Vec<CpuKind> {
    vec![
        CpuKind::Scalar,
        CpuKind::Cached,
        CpuKind::CachedRelaxed,
        CpuKind::Pipelined,
        #[cfg(feature = "jit")]
        CpuKind::Jit,
        #[cfg(feature = "jit")]
        CpuKind::JitRelaxed,
    ]
}

fn extr(op2: u32, rd: u32, rs1: u32, rs2: u32, rs3: u32) -> u32 {
    (0x39 << 26) | (op2 << 20) | (rd << 15) | (rs1 << 10) | (rs2 << 5) | rs3
}

fn cas(rd: u32, address: u32, expected: u32, new: u32) -> u32 {
    extr(0x20, rd, address, expected, new)
}

fn aswap(rd: u32, address: u32, value: u32) -> u32 {
    extr(0x21, rd, address, value, 0)
}

fn aadd(rd: u32, address: u32, value: u32) -> u32 {
    extr(0x22, rd, address, value, 0)
}

fn imm(op: u32, rd: u32, rs1: u32, value: i16) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | u32::from(value as u16)
}

fn addi(rd: u32, rs1: u32, value: i16) -> u32 {
    imm(0x04, rd, rs1, value)
}

fn words(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_be_bytes()).collect()
}

fn boot(kind: CpuKind, program: &[u32]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_devices(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    #[cfg(feature = "jit")]
    cpu.set_jit_tier_thresholds(2, 0);
    cpu.load_program(0, &words(program));
    cpu
}

fn run(cpu: &mut AnyCpu, kind: CpuKind) {
    cpu.run(200_000);
    assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
}

#[test]
fn operations_and_dependent_operands() {
    let program = [
        addi(1, 0, DATA as i16),
        addi(2, 0, 5),
        imm(0x02, 2, 1, 0), // ST [DATA], 5
        addi(3, 0, 9),
        cas(4, 1, 2, 3), // 5 == 5: store 9, R4 = 5
        cas(5, 1, 2, 3), // 9 != 5: keep 9, R5 = 9
        aswap(6, 1, 2),  // store 5, R6 = 9
        aadd(7, 1, 6),   // load-use on rs2: 5 + 9, R7 = 5
        aadd(8, 1, 7),   // load-use again: 14 + 5, R8 = 14
        addi(9, 8, 1),   // load-use of rd: 15
        aadd(0, 1, 3),   // rd = R0 still adds: 28
        FENCE,
        addi(10, 0, -1),
        aadd(11, 1, 10), // wraps: 27
        addi(12, 0, 27),
        cas(12, 1, 12, 2),   // rd = rs2 is read first: succeeds, stores 5
        imm(0x01, 13, 1, 0), // LD
        aswap(1, 1, 1),      // rd = rs1 = rs2: stores the address
        imm(0x01, 14, 0, DATA as i16),
        HALT,
    ];
    let expected = [
        (0, 0),
        (4, 5),
        (5, 9),
        (6, 9),
        (7, 5),
        (8, 14),
        (9, 15),
        (11, 28),
        (12, 27),
        (13, 5),
        (1, 5),
        (14, DATA),
    ];
    for kind in kinds() {
        let mut cpu = boot(kind, &program);
        run(&mut cpu, kind);
        for (register, value) in expected {
            assert_eq!(cpu.read_reg(register), value, "{kind:?} R{register}");
        }
        assert_eq!(cpu.read_mem_u32_be(DATA), DATA, "{kind:?}");
    }
}

#[test]
fn faults_are_precise_and_touch_nothing() {
    // (address high half, address low half, CAUSE)
    let cases = [
        (0, 0x1002, 0x8007_0000),      // misaligned
        (0x1000, 0, 0x8002_0000),      // VRAM
        (0xFFFF, 0x0008, 0x8002_0000), // vector word, outside Main RAM
        (0x1000, 1, 0x8007_0000),      // alignment is checked first
    ];
    for kind in kinds() {
        for (high, low, cause) in cases {
            for atomic in [cas(5, 1, 0, 2), aswap(5, 1, 2), aadd(5, 1, 2)] {
                let program = [
                    imm(0x3D, 1, 0, high as u16 as i16),
                    imm(0x3C, 1, 0, low),
                    addi(2, 0, 7),
                    addi(5, 0, 99),
                    atomic,
                    HALT,
                ];
                let mut cpu = boot(kind, &program);
                cpu.write_reg(27, HANDLER).unwrap();
                cpu.write_mem_u32_be(FAULT_VECTOR, (0x0B << 26) | (27 << 21)); // JR R27
                cpu.load_program(HANDLER, &words(&[HALT]));
                let target = (high << 16 | u32::from(low as u16)) & !3;
                let before = cpu.read_mem_u32_be(target);
                run(&mut cpu, kind);
                let case = format!("{kind:?} {atomic:08X} cause {cause:08X}");
                assert_eq!(cpu.irq_cause(), cause, "{case}");
                assert_eq!(cpu.epc(), 16, "{case}");
                assert_eq!(cpu.pc(), HANDLER + 4, "{case}");
                assert_eq!(cpu.read_reg(5), 99, "{case}");
                assert_eq!(cpu.read_mem_u32_be(target), before, "{case}");
            }
        }
    }
}

#[test]
fn undefined_encodings_trap_as_illegal_instructions() {
    for word in [
        extr(0x23, 1, 2, 3, 0), // reserved AAND
        extr(0x21, 1, 2, 3, 4), // rs3 on ASWAP
        extr(0x22, 1, 2, 3, 4), // rs3 on AADD
        FENCE | 1,              // any field on FENCE
        FENCE | (1 << 15),
    ] {
        for kind in kinds() {
            let mut cpu = boot(kind, &[word]);
            cpu.write_reg(27, HANDLER).unwrap();
            cpu.write_mem_u32_be(ILLEGAL_VECTOR, (0x0B << 26) | (27 << 21)); // JR R27
            cpu.load_program(HANDLER, &words(&[HALT]));
            run(&mut cpu, kind);
            assert_eq!(cpu.irq_cause(), 0x8001_0000, "{kind:?} {word:08X}");
            assert_eq!(cpu.epc(), 0, "{kind:?} {word:08X}");
        }
    }
}

/// An interrupt at any cycle must not repeat an update: `IRET` resumes after
/// every atomic instruction that already wrote memory.
#[test]
fn interrupts_never_repeat_an_update() {
    const COUNT: u32 = 12;
    let mut program = vec![
        addi(1, 0, DATA as i16),
        addi(2, 0, 1),
        addi(3, 0, COUNT as i16),
    ];
    program.extend([
        aadd(4, 1, 2),
        aadd(5, 1, 2),
        addi(3, 3, -1),
        imm(0x08, 0, 3, -16), // BNE R3, R0, loop
        // The second HALT catches an IRQ that arrives after the first.
        HALT,
        HALT,
    ]);
    for kind in kinds() {
        for delay in 0..160 {
            let mut cpu = boot(kind, &program);
            // IRQ 0 handler: count entries in R20. The vector jumps to it.
            cpu.write_mem_u32_be(IRQ_VECTOR_BASE, addi(21, 0, HANDLER as i16));
            cpu.write_mem_u32_be(IRQ_VECTOR_BASE + 4, imm(0x0B, 21, 0, 0)); // JR R21
            cpu.load_program(HANDLER, &words(&[addi(20, 20, 1), IRET]));
            for _ in 0..delay {
                cpu.tick();
            }
            cpu.set_irq_input(true, 0);
            for _ in 0..400 {
                cpu.tick();
                // The line is a level: lower it once the CPU has entered.
                if !cpu.irq_enabled() {
                    cpu.set_irq_input(false, 0);
                }
            }
            run(&mut cpu, kind);
            let case = format!("{kind:?} delay {delay}");
            assert_eq!(cpu.read_mem_u32_be(DATA), 2 * COUNT, "{case}");
            assert_eq!(cpu.read_reg(5), 2 * COUNT - 1, "{case}");
            assert_eq!(cpu.read_reg(20), 1, "{case}");
        }
    }
}

#[test]
fn cached_timing_is_two_cycles_and_one_for_fence() {
    let program = [
        cas(1, 0, 0, 0), // 2
        aadd(1, 0, 0),   // 2
        FENCE,           // 1
        HALT,            // 1
    ];
    let mut cpu = boot(CpuKind::Cached, &program);
    cpu.run(5);
    assert!(cpu.is_running());
    cpu.run(1);
    assert!(!cpu.is_running());
}
