//! Extension F on every CPU engine. The operations themselves are tested in
//! `src/cpu_fpu.rs`; this checks decode, hazards, timing and traps.

use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::ram::connect_ram;

const ILLEGAL_VECTOR: u32 = 0xFFFF_0004;
const HALT: u32 = 0x3F << 26;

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

fn f(op2: u32, rd: u32, rs1: u32, rs2: u32, rs3: u32) -> u32 {
    (0x39 << 26) | (op2 << 20) | (rd << 15) | (rs1 << 10) | (rs2 << 5) | rs3
}

fn imm(op: u32, rd: u32, rs1: u32, value: i16) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | u32::from(value as u16)
}

fn ldih(rd: u32, high: u16) -> u32 {
    imm(0x3D, rd, 0, high as i16)
}

fn boot(kind: CpuKind, words: &[u32]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    #[cfg(feature = "jit")]
    cpu.set_jit_tier_thresholds(16, 0);
    let image: Vec<u8> = words.iter().flat_map(|word| word.to_be_bytes()).collect();
    cpu.load_program(0, &image);
    cpu
}

#[test]
fn every_instruction_with_dependent_operands_on_each_cpu_kind() {
    let setup = [
        ldih(1, 0x3FC0),         // 1.5
        ldih(2, 0x4000),         // 2.0
        ldih(3, 0x4040),         // 3.0
        ldih(4, 0x7FC1),         // NaN with a payload
        imm(0x04, 24, 0, 200),   // loop counter
        imm(0x02, 3, 0, 0x1000), // ST [R0 + 0x1000], R3
    ];
    let body = [
        f(0x00, 5, 1, 2, 0),      // FADD  3.5
        f(0x01, 6, 5, 3, 0),      // FSUB  0.5
        f(0x02, 7, 6, 5, 0),      // FMUL  1.75
        f(0x03, 8, 7, 6, 0),      // FDIV  3.5
        f(0x06, 9, 2, 0, 0),      // FSQRT sqrt(2)
        imm(0x01, 11, 0, 0x1000), // LD R11: load-use on rs3
        f(0x0E, 10, 1, 2, 11),    // FMAD  6.0
        f(0x05, 12, 10, 0, 0),    // FNEG
        f(0x04, 13, 12, 0, 0),    // FABS
        f(0x07, 14, 7, 0, 0),     // FFTS  1
        f(0x08, 15, 14, 0, 0),    // FSTF  1.0
        f(0x09, 16, 12, 0, 0),    // FFTU  0
        f(0x0A, 17, 3, 0, 0),     // FUTF
        f(0x0B, 18, 5, 8, 0),     // FEQ   1
        f(0x0C, 19, 1, 2, 0),     // FLT   1
        f(0x0D, 20, 2, 1, 0),     // FLE   0
        f(0x0F, 21, 4, 1, 0),     // FMAX  1.5
        f(0x10, 22, 12, 1, 0),    // FMIN  -6.0
        f(0x0E, 23, 8, 6, 21),    // FMAD  3.5 * 0.5 + 1.5
        imm(0x04, 24, 24, -1),
    ];
    let mut program = setup.to_vec();
    program.extend(body);
    // BNE R24, R0, loop
    let back = -((body.len() as i16 + 1) * 4);
    program.push(imm(0x08, 0, 24, back));
    program.push(HALT);

    let expected: [(usize, u32); 19] = [
        (5, 3.5f32.to_bits()),
        (6, 0.5f32.to_bits()),
        (7, 1.75f32.to_bits()),
        (8, 3.5f32.to_bits()),
        (9, 2.0f32.sqrt().to_bits()),
        (10, 6.0f32.to_bits()),
        (12, (-6.0f32).to_bits()),
        (13, 6.0f32.to_bits()),
        (14, 1),
        (15, 1.0f32.to_bits()),
        (16, 0),
        (17, (0x4040_0000u32 as f32).to_bits()),
        (18, 1),
        (19, 1),
        (20, 0),
        (21, 1.5f32.to_bits()),
        (22, (-6.0f32).to_bits()),
        (23, 3.25f32.to_bits()),
        (24, 0),
    ];
    for kind in kinds() {
        let mut cpu = boot(kind, &program);
        cpu.run(200_000);
        assert!(!cpu.is_running(), "{kind:?}");
        for (register, value) in expected {
            assert_eq!(cpu.read_reg(register), value, "{kind:?} R{register}");
        }
    }
}

#[test]
fn cached_timing_follows_the_operation_class() {
    let program = [
        f(0x00, 1, 0, 0, 0), // FADD: 3
        f(0x03, 2, 1, 1, 0), // FDIV: 16
        f(0x06, 3, 1, 0, 0), // FSQRT: 16
        f(0x0E, 4, 1, 1, 1), // FMAD: 3
        f(0x0B, 5, 1, 1, 0), // FEQ: 1
        HALT,                // 1
    ];
    let mut kinds = vec![CpuKind::Cached];
    #[cfg(feature = "jit")]
    kinds.push(CpuKind::Jit);
    for kind in kinds {
        let mut cpu = boot(kind, &program);
        cpu.run(39);
        assert!(cpu.is_running(), "{kind:?}");
        cpu.run(1);
        assert!(!cpu.is_running(), "{kind:?}");
        assert_eq!(cpu.instructions_executed(), 6, "{kind:?}");
    }
}

#[test]
fn undefined_encodings_trap_as_illegal_instructions() {
    for word in [
        f(0x11, 1, 2, 3, 0), // undefined op2
        f(0x00, 1, 2, 3, 4), // rs3 on a two-source operation
        f(0x06, 1, 2, 3, 0), // rs2 on a one-source operation
    ] {
        for kind in kinds() {
            let mut cpu = boot(kind, &[word]);
            cpu.write_reg(27, 0x100).unwrap();
            cpu.write_mem_u32_be(ILLEGAL_VECTOR, (0x0B << 26) | (27 << 21)); // JR R27
            cpu.load_program(0x100, &HALT.to_be_bytes());
            cpu.run(128);
            assert!(!cpu.is_running(), "{kind:?} {word:08X}");
            assert_eq!(cpu.epc(), 0, "{kind:?} {word:08X}");
            assert_eq!(cpu.pc(), 0x104, "{kind:?} {word:08X}");
            assert_eq!(cpu.read_reg(1), 0, "{kind:?} {word:08X}");
        }
    }
}
