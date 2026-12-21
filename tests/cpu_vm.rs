//! Extension V (doc/spec_CPU_vm.md) on every CPU kind.

use cpt32::bus::Bus;
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::cpu::{BUS_ERROR_VECTOR, ILLEGAL_INSTRUCTION_VECTOR, SYSCALL_VECTOR};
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

const SR_STATUS: i16 = 0x00;
const SR_EPC: i16 = 0x01;
const SR_CAUSE: i16 = 0x02;
const SR_USP: i16 = 0x08;
const SR_VCTL: i16 = 0x40;
const VCTL_SEN: i16 = 2;
const SR_PTBR: i16 = 0x41;
const SR_VFAULT: i16 = 0x42;
const SR_TLBFLUSH: i16 = 0x43;
const SR_TLBINV: i16 = 0x44;

const V: u32 = 1;
const R: u32 = 2;
const W: u32 = 4;
const X: u32 = 8;
const U: u32 = 16;

const L1: u32 = 0x6000;
const L2_LOW: u32 = 0x7000;
const L2_HIGH: u32 = 0x5000;
const USER_CODE_PA: u32 = 0x1000;
const USER_CODE_VA: i16 = 0x2000;
const FAULT_HANDLER: u32 = 0x300;
const SYSCALL_HANDLER: u32 = 0x200;

fn r(op: u32, rd: u32, rs1: u32, rs2: u32) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | (rs2 << 11)
}

fn i(op: u32, rd: u32, rs1: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | u32::from(imm as u16)
}

fn addi(rd: u32, rs1: u32, imm: i16) -> u32 {
    i(0x04, rd, rs1, imm)
}

fn mfsr(rd: u32, sr: i16) -> u32 {
    i(0x24, rd, 0, sr)
}

fn mtsr(sr: i16, rs: u32) -> u32 {
    i(0x25, 0, rs, sr)
}

fn ld(rd: u32, base: u32, offset: i16) -> u32 {
    i(0x01, rd, base, offset)
}

fn st(src: u32, base: u32, offset: i16) -> u32 {
    i(0x02, src, base, offset)
}

fn ldb(rd: u32, base: u32, offset: i16) -> u32 {
    i(0x13, rd, base, offset)
}

fn syscall(number: u8) -> u32 {
    i(0x23, 0, 0, i16::from(number))
}

fn jmp_self() -> u32 {
    i(0x09, 0, 0, -4)
}

const HALT: u32 = 0x3F << 26;
const IRET: u32 = 0x20 << 26;

fn words(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_be_bytes()).collect()
}

/// S-mode boot code: install the tables, enable V and IRET into U.
fn kernel() -> Vec<u32> {
    vec![
        addi(1, 0, L1 as i16),
        mtsr(SR_PTBR, 1),
        addi(1, 0, 1),
        mtsr(SR_VCTL, 1),
        addi(1, 0, 0x1800),
        mtsr(SR_USP, 1),
        addi(28, 0, 0x0F00),
        addi(1, 0, USER_CODE_VA),
        mtsr(SR_EPC, 1),
        addi(1, 0, 0x08),
        mtsr(SR_STATUS, 1),
        IRET,
    ]
}

/// CAUSE in R11, EPC in R12, VFAULT in R13.
fn report_and_halt() -> Vec<u32> {
    vec![
        mfsr(11, SR_CAUSE),
        mfsr(12, SR_EPC),
        mfsr(13, SR_VFAULT),
        HALT,
    ]
}

fn pte(pa: u32, flags: u32) -> u32 {
    pa | flags
}

/// VA 0x2000 code (RX) -> 0x1000, 0x3000 RW -> 0x2000, 0x4000 RW -> 0x4000,
/// 0x5000 R -> 0x2000, 0x7000 RW without U -> 0x3000, 0x8000 RW without X ->
/// 0x3000. 0x6000 stays unmapped. VA 0xFFFFF000 -> 0x3000 RW U.
fn standard_map() -> Vec<(u32, u32, u32)> {
    vec![
        (L2_LOW, 2, pte(USER_CODE_PA, V | R | X | U)),
        (L2_LOW, 3, pte(0x2000, V | R | W | U)),
        (L2_LOW, 4, pte(0x4000, V | R | W | U)),
        (L2_LOW, 5, pte(0x2000, V | R | U)),
        (L2_LOW, 7, pte(0x3000, V | R | W)),
        (L2_LOW, 8, pte(0x3000, V | R | W | U)),
        (L2_HIGH, 1023, pte(0x3000, V | R | W | U)),
    ]
}

/// Point a vector slot at `handler`: the slot runs `JR reg`.
fn set_handler(cpu: &mut AnyCpu, vector: u32, reg: usize, handler: u32) {
    cpu.write_reg(reg, handler).unwrap();
    cpu.write_mem_u32_be(vector, (0x0B << 26) | ((reg as u32) << 21));
}

fn boot(kind: CpuKind, user: &[u32], handler: &[u32], map: &[(u32, u32, u32)]) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    let mut cpu = AnyCpu::new(kind, bus);
    // Compile relaxed JIT blocks at the second visit so these short
    // programs run translated user code natively.
    #[cfg(feature = "jit")]
    if kind == CpuKind::JitRelaxed {
        cpu.set_jit_tier_thresholds(2, 0);
    }
    cpu.load_program(0, &words(&kernel()));
    cpu.load_program(SYSCALL_HANDLER, &words(handler));
    cpu.load_program(FAULT_HANDLER, &words(&report_and_halt()));
    cpu.load_program(USER_CODE_PA, &words(user));
    set_handler(&mut cpu, SYSCALL_VECTOR, 25, SYSCALL_HANDLER);
    set_handler(&mut cpu, BUS_ERROR_VECTOR, 26, FAULT_HANDLER);
    set_handler(&mut cpu, ILLEGAL_INSTRUCTION_VECTOR, 27, 0x400);
    cpu.write_mem_u32_be(L1, pte(L2_LOW, V));
    cpu.write_mem_u32_be(L1 + 4 * 1023, pte(L2_HIGH, V));
    for &(table, index, value) in map {
        cpu.write_mem_u32_be(table + 4 * index, value);
    }
    cpu.set_pc(0);
    cpu
}

fn run_fault(kind: CpuKind, user: &[u32], map: &[(u32, u32, u32)]) -> AnyCpu {
    let mut cpu = boot(kind, user, &[IRET], map);
    cpu.run(4000);
    assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
    cpu
}

#[test]
fn cpuid_reports_extension_v() {
    for &kind in KINDS {
        let mut cpu = boot(kind, &[], &[IRET], &[]);
        cpu.load_program(0, &words(&[r(0x3E, 0, 0, 0), HALT]));
        cpu.run(64);
        assert_ne!(cpu.read_reg(2) & 0x200, 0, "{kind:?}");
    }
}

#[test]
fn user_accesses_are_translated() {
    for &kind in KINDS {
        let user = [
            addi(2, 0, 0x3000),
            addi(3, 0, 0x55),
            st(3, 2, 8), // VA 0x3008 -> PA 0x2008
            ld(4, 2, 8),
            addi(5, 0, 0x5000),
            ldb(6, 5, 11), // read-only alias of the same frame
            syscall(1),
        ];
        let handler = [mfsr(7, SR_CAUSE), HALT];
        let mut cpu = boot(kind, &user, &handler, &standard_map());
        cpu.run(4000);
        assert_eq!(cpu.read_mem_u32_be(0x2008), 0x55, "{kind:?} frame");
        assert_eq!(cpu.read_mem_u32_be(0x3008), 0, "{kind:?} not identity");
        assert_eq!(cpu.read_reg(4), 0x55, "{kind:?} load");
        assert_eq!(cpu.read_reg(6), 0x55, "{kind:?} alias byte");
        assert_eq!(cpu.read_reg(7), 0x8003_0001, "{kind:?} ran to SYSCALL");
    }
}

#[test]
fn missing_and_denied_pages_raise_precise_page_faults() {
    let cases: [(&str, Vec<u32>, u32, u32, u32); 5] = [
        // (name, user code, CAUSE, EPC, VFAULT)
        (
            "unmapped read",
            vec![addi(2, 0, 0x6000), ld(4, 2, 4)],
            0x8006_0001,
            0x2004,
            0x6004,
        ),
        (
            "write to read-only",
            vec![addi(2, 0, 0x5000), st(2, 2, 0)],
            0x8006_000A,
            0x2004,
            0x5000,
        ),
        (
            "supervisor-only page",
            vec![addi(2, 0, 0x7000), ld(4, 2, 0)],
            0x8006_0009,
            0x2004,
            0x7000,
        ),
        (
            "fetch from non-executable",
            vec![i(0x3C, 2, 0, 0x8000u16 as i16), r(0x0B, 2, 0, 0)],
            0x8006_000C,
            0x8000,
            0x8000,
        ),
        (
            "reserved top page",
            vec![addi(2, 0, -4096), ld(4, 2, 0)],
            0x8006_0009,
            0x2004,
            0xFFFF_F000,
        ),
    ];
    for &kind in KINDS {
        for (name, user, cause, epc, vfault) in &cases {
            let cpu = run_fault(kind, user, &standard_map());
            assert_eq!(cpu.read_reg(11), *cause, "{kind:?} {name} CAUSE");
            assert_eq!(cpu.read_reg(12), *epc, "{kind:?} {name} EPC");
            assert_eq!(cpu.read_reg(13), *vfault, "{kind:?} {name} VFAULT");
        }
    }
}

#[test]
fn page_crossing_access_uses_both_frames_or_faults_whole() {
    for &kind in KINDS {
        // VA 0x3FFE..0x4001 spans PA 0x2FFE..0x2FFF and 0x4000..0x4001.
        let user = [
            addi(2, 0, 0x3FFE),
            addi(3, 0, 0x1234),
            st(3, 2, 0),
            ld(4, 2, 0),
            syscall(1),
        ];
        let mut cpu = boot(kind, &user, &[HALT], &standard_map());
        cpu.run(4000);
        assert_eq!(cpu.read_reg(4), 0x1234, "{kind:?} crossing load");
        assert_eq!(
            cpu.read_mem_u32_be(0x2FFC) & 0xFFFF,
            0x1234 >> 16,
            "{kind:?}"
        );
        assert_eq!(
            cpu.read_mem_u32_be(0x4000) >> 16,
            0x1234 & 0xFFFF,
            "{kind:?}"
        );

        // Second page unmapped: neither byte of the first page is written.
        let user = [addi(2, 0, 0x5FFE), addi(3, 0, -1), st(3, 2, 0)];
        let mut map = standard_map();
        map.push((L2_LOW, 5, pte(0x2000, V | R | W | U)));
        let mut cpu = run_fault(kind, &user, &map);
        assert_eq!(cpu.read_reg(11), 0x8006_0002, "{kind:?} CAUSE");
        assert_eq!(cpu.read_reg(13), 0x6000, "{kind:?} first faulting page");
        assert_eq!(cpu.read_mem_u32_be(0x2FFC), 0, "{kind:?} nothing written");
    }
}

#[test]
fn tlb_caches_until_invalidated() {
    for invalidate in [None, Some(SR_TLBINV), Some(SR_TLBFLUSH)] {
        for &kind in KINDS {
            // The first load primes the TLB. On the first SYSCALL the handler
            // repoints the PTE of VA 0x3000 at the frame 0x3000 and optionally
            // invalidates; the second SYSCALL halts.
            let user = [
                addi(2, 0, 0x3000),
                ld(4, 2, 0),
                syscall(1),
                ld(5, 2, 0),
                syscall(2),
            ];
            let mut handler = vec![
                ld(8, 0, 0x7F00), // call counter in S memory
                addi(9, 8, 1),
                st(9, 0, 0x7F00),
                i(0x07, 0, 8, 4), // BEQ R8, R0, +4: first call patches
                HALT,
                addi(9, 0, 0x3000 | (V | R | W | U) as i16),
                st(9, 0, (L2_LOW + 12) as i16),
                addi(8, 0, 0x3000),
            ];
            if let Some(sr) = invalidate {
                handler.push(mtsr(sr, 8));
            }
            handler.push(IRET);
            let mut cpu = boot(kind, &user, &handler, &standard_map());
            cpu.write_mem_u32_be(0x2000, 0xAAAA_0001);
            cpu.write_mem_u32_be(0x3000, 0xBBBB_0002);
            cpu.run(4000);
            assert!(!cpu.is_running(), "{kind:?} {invalidate:?}");
            assert_eq!(cpu.read_reg(4), 0xAAAA_0001, "{kind:?} first load");
            let expected = if invalidate.is_some() {
                0xBBBB_0002
            } else {
                0xAAAA_0001
            };
            assert_eq!(
                cpu.read_reg(5),
                expected,
                "{kind:?} {invalidate:?} second load"
            );
        }
    }
}

#[test]
fn disabled_v_leaves_extension_p_regions_in_charge() {
    for &kind in KINDS {
        // VCTL stays 0: the region allows 0x1000..0x2000, so a fetch there
        // works untranslated and an access outside faults as in Extension P.
        let kernel = [
            addi(1, 0, 0x1000),
            mtsr(0x10, 1),
            addi(1, 0, 0x2000),
            mtsr(0x11, 1),
            addi(1, 0, 7),
            mtsr(0x12, 1),
            addi(1, 0, 0x1800),
            mtsr(SR_USP, 1),
            addi(1, 0, 0x1000),
            mtsr(SR_EPC, 1),
            addi(1, 0, 0x08),
            mtsr(SR_STATUS, 1),
            IRET,
        ];
        let user = [addi(2, 0, 0x3000), ld(4, 2, 0)];
        let mut cpu = boot(kind, &user, &[IRET], &[]);
        cpu.load_program(0, &words(&kernel));
        cpu.run(4000);
        assert_eq!(cpu.read_reg(11), 0x8005_0001, "{kind:?} region fault");
    }
}

#[test]
fn debugger_lists_tlb_and_translates_without_side_effects() {
    use cpt32::cpu_privilege::DebugTranslation;
    for &kind in KINDS {
        let user = [addi(2, 0, 0x3000), ld(4, 2, 0), syscall(1)];
        let mut cpu = boot(kind, &user, &[HALT], &standard_map());
        cpu.run(4000);
        let snapshot = cpu.mmu_snapshot();
        assert!(snapshot.enabled, "{kind:?}");
        assert_eq!(snapshot.ptbr, L1, "{kind:?}");
        let valid: Vec<_> = snapshot
            .entries
            .iter()
            .filter(|entry| entry.valid)
            .map(|entry| (entry.virtual_page, entry.physical_page))
            .collect();
        assert!(
            valid.contains(&(0x2000, 0x1000)),
            "{kind:?} code page {valid:?}"
        );
        assert!(
            valid.contains(&(0x3000, 0x2000)),
            "{kind:?} data page {valid:?}"
        );

        match cpu.mmu_translate(0x3008) {
            DebugTranslation::Mapped {
                physical,
                in_tlb,
                flags,
            } => {
                assert_eq!(
                    (physical, in_tlb, flags.write),
                    (0x2008, true, true),
                    "{kind:?}"
                );
            }
            other => panic!("{kind:?} {other:?}"),
        }
        // 0x4000 was never touched: found by a walk, and the TLB stays as is.
        match cpu.mmu_translate(0x4010) {
            DebugTranslation::Mapped {
                physical, in_tlb, ..
            } => {
                assert_eq!((physical, in_tlb), (0x4010, false), "{kind:?}");
            }
            other => panic!("{kind:?} {other:?}"),
        }
        assert_eq!(cpu.mmu_snapshot(), snapshot, "{kind:?} no side effects");
        assert_eq!(
            cpu.mmu_translate(0x6000),
            DebugTranslation::Unmapped,
            "{kind:?}"
        );
    }
}

#[test]
fn debugger_system_snapshot_reports_trap_state() {
    use cpt32::cpu_privilege::describe_cause;
    for &kind in KINDS {
        let user = [addi(2, 0, 0x3000), ld(4, 2, 0), syscall(1)];
        let mut cpu = boot(kind, &user, &[HALT], &standard_map());
        cpu.run(4000);
        let before = cpu.system_snapshot();
        assert_eq!(before.cause, 0x8003_0001, "{kind:?}");
        assert_eq!(describe_cause(before.cause), "SYSCALL #1 ctx 0x00");
        assert!(!before.user && before.pu, "{kind:?} trapped from U into S");
        assert!(before.mmu.enabled, "{kind:?}");
        assert_eq!(before.mmu, cpu.mmu_snapshot(), "{kind:?}");
        assert_eq!(before.status, cpu.status(), "{kind:?}");
        assert_eq!(before.epc, cpu.epc(), "{kind:?}");
        assert_eq!(before.irq_pending, None, "{kind:?}");
        // Reading is side-effect free.
        assert_eq!(cpu.system_snapshot(), before, "{kind:?}");
    }
    assert_eq!(describe_cause(3), "IRQ3");
    assert_eq!(describe_cause(0x8005_0002), "Protection fault (-W-)");
    assert_eq!(describe_cause(0x8006_000D), "Page fault (R-X, protection)");
}

/// `jit-relaxed` runs translated U-mode loops natively (loads and stores go
/// through the TLB without a walk) and leaves misses and faults to the
/// interpreter, which reports them precisely.
#[cfg(feature = "jit")]
#[test]
fn relaxed_jit_runs_translated_user_loops_and_faults_precisely() {
    let user = [
        addi(2, 0, 0x3000),
        addi(3, 0, 0),
        addi(9, 0, 500),
        // loop: VA 0x200C
        st(3, 2, 8), // VA 0x3008 -> PA 0x2008
        ld(4, 2, 8),
        r(0x03, 5, 5, 4), // R5 += R4
        ldb(6, 2, 11),
        addi(3, 3, 1),
        i(0x08, 3, 9, -24), // BNE R3, R9, loop
        addi(7, 0, 0x6000),
        ld(8, 7, 4), // unmapped: page fault
    ];
    let run = |kind| {
        let mut cpu = boot(kind, &user, &[IRET], &standard_map());
        cpu.run(20_000);
        assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
        cpu
    };
    let cached = run(CpuKind::CachedRelaxed);
    let mut jit = run(CpuKind::JitRelaxed);
    for reg in 0..32 {
        assert_eq!(cached.read_reg(reg), jit.read_reg(reg), "R{reg}");
    }
    assert_eq!(cached.instructions_executed(), jit.instructions_executed());
    assert_eq!(jit.read_mem_u32_be(0x2008), 499);
    assert_eq!(jit.read_reg(5), (0..500).sum::<u32>());
    assert_eq!(jit.read_reg(12), 0x2028, "EPC of the faulting load");
    assert_eq!(jit.read_reg(13), 0x6004, "VFAULT");
    let stats = jit.jit_stats().unwrap();
    assert!(stats.native_instructions > 2000, "{stats:?}");
}

/// The relaxed JIT's user-mode software TLB follows remapping: the SYSCALL
/// handler points VA 0x3000 at another frame and invalidates the TLB entry,
/// and the same native load then reads the new frame.
#[cfg(feature = "jit")]
#[test]
fn relaxed_jit_software_tlb_follows_remapping() {
    let user = [
        addi(2, 0, 0x3000),
        addi(9, 0, 200),
        addi(3, 0, 0),
        // loop 1: VA 0x200C
        ld(4, 2, 8),
        r(0x03, 5, 5, 4),
        addi(3, 3, 1),
        i(0x08, 3, 9, -16),
        syscall(1),
        addi(3, 0, 0),
        // loop 2: VA 0x2024
        ld(4, 2, 8),
        st(4, 2, 12),
        r(0x03, 6, 6, 4),
        addi(3, 3, 1),
        i(0x08, 3, 9, -20),
        syscall(2),
    ];
    let handler = [
        addi(20, 20, 1),
        addi(21, 0, 2),
        i(0x07, 20, 21, 24), // BEQ R20, R21: HALT on the second call
        addi(22, 0, (L2_LOW + 4 * 3) as i16),
        addi(23, 0, pte(0x4000, V | R | W | U) as i16),
        st(23, 22, 0),
        addi(24, 0, 0x3000),
        mtsr(SR_TLBINV, 24),
        IRET,
        HALT,
    ];
    let run = |kind| {
        let mut cpu = boot(kind, &user, &handler, &standard_map());
        cpu.write_mem_u32_be(0x2008, 7);
        cpu.write_mem_u32_be(0x4008, 11);
        cpu.run(40_000);
        assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
        cpu
    };
    let cached = run(CpuKind::CachedRelaxed);
    let mut jit = run(CpuKind::JitRelaxed);
    for reg in 0..32 {
        assert_eq!(cached.read_reg(reg), jit.read_reg(reg), "R{reg}");
    }
    assert_eq!(jit.read_reg(5), 200 * 7);
    assert_eq!(jit.read_reg(6), 200 * 11);
    assert_eq!(
        jit.read_mem_u32_be(0x400C),
        11,
        "store went to the new frame"
    );
    assert_eq!(jit.read_mem_u32_be(0x200C), 0);
    assert_eq!(jit.pc(), SYSCALL_HANDLER + 10 * 4, "halted in the handler");
    let stats = jit.jit_stats().unwrap();
    assert!(stats.fast_page_fills >= 2, "{stats:?}");
    assert!(stats.memory_helper_calls < 100, "{stats:?}");
}

#[cfg(feature = "jit")]
#[test]
fn relaxed_jit_dispatch_follows_code_remapping() {
    // The same virtual code page runs from two frames that differ only in
    // the loop's increment. Dispatch is cached by virtual PC, so a stale
    // slot would keep adding the first frame's constant after the remap.
    let program = |step| {
        vec![
            addi(9, 0, 200),
            addi(3, 0, 0),
            // loop: VA 0x2008
            addi(5, 5, step),
            addi(3, 3, 1),
            i(0x08, 3, 9, -12),
            syscall(1),
            i(0x08, 9, 0, -28), // back to VA 0x2000
        ]
    };
    let handler = [
        addi(20, 20, 1),
        addi(21, 0, 2),
        i(0x07, 20, 21, 24), // BEQ R20, R21: HALT on the second call
        addi(22, 0, (L2_LOW + 4 * 2) as i16),
        addi(23, 0, pte(0x4000, V | R | X | U) as i16),
        st(23, 22, 0),
        addi(24, 0, USER_CODE_VA),
        mtsr(SR_TLBINV, 24),
        IRET,
        HALT,
    ];
    let run = |kind| {
        let mut cpu = boot(kind, &program(3), &handler, &standard_map());
        cpu.load_program(0x4000, &words(&program(5)));
        cpu.run(40_000);
        assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
        cpu
    };
    let cached = run(CpuKind::CachedRelaxed);
    let jit = run(CpuKind::JitRelaxed);
    for reg in 0..32 {
        assert_eq!(cached.read_reg(reg), jit.read_reg(reg), "R{reg}");
    }
    assert_eq!(jit.read_reg(5), 200 * 3 + 200 * 5);
    assert_eq!(jit.pc(), SYSCALL_HANDLER + 10 * 4, "halted in the handler");
    let stats = jit.jit_stats().unwrap();
    assert!(stats.batch_compilations >= 2, "{stats:?}");
}

#[test]
fn tlbinv_reaches_translations_the_tlb_already_evicted() {
    // VA 0x3000 is loaded in a loop, evicted by touching 20 other pages and
    // then remapped with TLBINV. `jit-relaxed` keeps translations across TLB
    // eviction, so the TLBINV alone has to drop its copy: one page, or
    // everything once there are more TLBINVs than it tracks page by page.
    let user = [
        addi(2, 0, 0x3000),
        // VA 0x2004: each pass starts here.
        addi(3, 0, 0),
        addi(9, 0, 10),
        ld(4, 2, 0),
        r(0x03, 5, 5, 4), // ADD
        addi(3, 3, 1),
        i(0x08, 3, 9, -16),
        addi(6, 0, 0x7000),
        addi(6, 6, 0x2000), // VA 0x9000
        addi(3, 0, 0),
        addi(9, 0, 20),
        ld(7, 6, 0),
        addi(6, 6, 0x1000),
        addi(3, 3, 1),
        i(0x08, 3, 9, -16),
        syscall(1),
        i(0x09, 0, 0, -64), // back to VA 0x2004
    ];
    let mut map = standard_map();
    map.extend((9..29).map(|index| (L2_LOW, index, pte(0x3000, V | R | U))));
    for others in [0, 12] {
        let mut handler = vec![
            addi(20, 20, 1),
            addi(21, 0, 2),
            i(0x07, 20, 21, 0), // BEQ to the HALT: patched below
            addi(22, 0, (L2_LOW + 4 * 3) as i16),
            addi(23, 0, pte(0x4000, V | R | W | U) as i16),
            st(23, 22, 0),
            addi(24, 0, 0x3000),
            mtsr(SR_TLBINV, 24),
        ];
        for page in 0..others {
            handler.push(addi(24, 0, 0x1000 * (page % 7)));
            handler.push(mtsr(SR_TLBINV, 24));
        }
        handler.push(IRET);
        handler[2] = i(0x07, 20, 21, 4 * (handler.len() as i16 - 3));
        handler.push(HALT);
        for &kind in KINDS {
            let mut cpu = boot(kind, &user, &handler, &map);
            cpu.write_mem_u32_be(0x2000, 1);
            cpu.write_mem_u32_be(0x4000, 100);
            cpu.run(40_000);
            assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
            assert_eq!(cpu.read_reg(5), 10 + 1000, "{kind:?} others={others}");
        }
    }
}

#[test]
fn atomic_accesses_are_translated_and_fault_as_writes() {
    // ASWAP R4, [R2], R3
    let aswap = (0x39 << 26) | (0x21 << 20) | (4 << 15) | (2 << 10) | (3 << 5);
    for &kind in KINDS {
        let user = [addi(2, 0, 0x3000), addi(3, 0, 0x55), aswap, syscall(1)];
        let mut cpu = boot(kind, &user, &[HALT], &standard_map());
        cpu.run(4000);
        assert_eq!(cpu.read_mem_u32_be(0x2000), 0x55, "{kind:?} frame");
        assert_eq!(cpu.read_mem_u32_be(0x3000), 0, "{kind:?} not identity");

        // A read-only (copy-on-write) page reports the same fault as ST,
        // and a missing page reports a write.
        for (va, cause) in [(0x5000, 0x8006_000A), (0x6000, 0x8006_0002)] {
            let user = [addi(2, 0, va), addi(3, 0, 0x55), aswap];
            let cpu = run_fault(kind, &user, &standard_map());
            assert_eq!(cpu.read_reg(11), cause, "{kind:?} {va:X}");
            assert_eq!(cpu.read_reg(12), 0x2008, "{kind:?} {va:X}");
            assert_eq!(cpu.read_reg(13), va as u32, "{kind:?} {va:X}");
            assert_eq!(cpu.read_reg(4), 0, "{kind:?} {va:X}");
        }
    }
}

/// VA 0 (kernel) -> PA 0 RWX, the tables identity mapped, and then the pages
/// of `standard_map`.
fn supervisor_map() -> Vec<(u32, u32, u32)> {
    let mut map = standard_map();
    map.push((L2_LOW, 0, pte(0, V | R | W | X)));
    map
}

/// Runs `code` in S mode at 0x800 with `VCTL = vctl`.
fn run_supervisor(kind: CpuKind, vctl: i16, code: &[u32], map: &[(u32, u32, u32)]) -> AnyCpu {
    let mut cpu = boot(kind, &[], &[IRET], map);
    let mut boot_code = vec![
        addi(1, 0, L1 as i16),
        mtsr(SR_PTBR, 1),
        addi(1, 0, vctl),
        mtsr(SR_VCTL, 1),
        addi(28, 0, 0x0F00),
    ];
    boot_code.extend_from_slice(code);
    cpu.load_program(0x800, &words(&boot_code));
    cpu.set_pc(0x800);
    cpu.run(8000);
    assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
    cpu
}

#[test]
fn supervisor_accesses_are_translated_only_with_sen() {
    for &kind in KINDS {
        let code = [
            addi(2, 0, 0x3000),
            addi(3, 0, 0x55),
            st(3, 2, 8),
            ld(4, 2, 8),
            mfsr(5, SR_VCTL),
            HALT,
        ];
        let mut on = run_supervisor(kind, VCTL_SEN, &code, &supervisor_map());
        assert_eq!(on.read_mem_u32_be(0x2008), 0x55, "{kind:?}");
        assert_eq!(on.read_mem_u32_be(0x3008), 0, "{kind:?}");
        assert_eq!((on.read_reg(4), on.read_reg(5)), (0x55, 2), "{kind:?}");
        // EN alone leaves S mode untranslated.
        let mut off = run_supervisor(kind, 1, &code, &supervisor_map());
        assert_eq!(off.read_mem_u32_be(0x2008), 0, "{kind:?}");
        assert_eq!(off.read_mem_u32_be(0x3008), 0x55, "{kind:?}");
    }
}

#[test]
fn supervisor_page_faults_are_precise_and_honour_the_pte() {
    // (access, expected CAUSE, VFAULT)
    let cases: [(u32, u32, u32); 3] = [
        (ld(4, 2, 4), 0x8006_0001, 0x6004), // missing page
        (st(4, 6, 4), 0x8006_000A, 0x5004), // read-only page
        (st(4, 2, 4), 0x8006_0002, 0x6004),
    ];
    for &kind in KINDS {
        for (access, cause, vfault) in cases {
            let code = [
                addi(2, 0, 0x6000),
                addi(6, 0, 0x5000),
                addi(4, 0, 0x77),
                access,
                addi(10, 0, 1),
                HALT,
            ];
            let cpu = run_supervisor(kind, VCTL_SEN, &code, &supervisor_map());
            let epc = 0x800 + 4 * (5 + 3);
            assert_eq!(cpu.read_reg(11), cause, "{kind:?}");
            assert_eq!(cpu.read_reg(12), epc, "{kind:?}");
            assert_eq!(cpu.read_reg(13), vfault, "{kind:?}");
            assert_eq!((cpu.read_reg(4), cpu.read_reg(10)), (0x77, 0), "{kind:?}");
        }
    }
}

#[test]
fn supervisor_reads_user_pages_but_does_not_execute_them() {
    for &kind in KINDS {
        // VA 0x2000 is an executable user page, VA 0x7000 has no U bit.
        let code = [
            addi(2, 0, 0x2000),
            ld(4, 2, 0),
            addi(3, 0, 0x7000),
            st(4, 3, 0),
            r(0x0B, 2, 0, 0), // JR R2
        ];
        let mut cpu = boot(kind, &[HALT], &[IRET], &supervisor_map());
        let mut program = vec![
            addi(1, 0, L1 as i16),
            mtsr(SR_PTBR, 1),
            addi(1, 0, VCTL_SEN),
            mtsr(SR_VCTL, 1),
        ];
        program.extend_from_slice(&code);
        cpu.load_program(0x800, &words(&program));
        cpu.set_pc(0x800);
        cpu.run(8000);
        assert!(!cpu.is_running(), "{kind:?}");
        assert_eq!(cpu.read_reg(4), HALT, "{kind:?}");
        assert_eq!(cpu.read_mem_u32_be(0x3000), HALT, "{kind:?}");
        assert_eq!(cpu.read_reg(11), 0x8006_000C, "{kind:?}");
        assert_eq!(cpu.read_reg(12), 0x2000, "{kind:?}");
    }
}

#[test]
fn supervisor_reaches_the_cpu_area_without_a_mapping() {
    // The standard map sends VA 0xFFFFF000 to a RAM page; S mode must still
    // get the vectors, and the SYSCALL must run its slot.
    for &kind in KINDS {
        let code = [
            addi(2, 0, i16::MIN),
            r(0x03, 2, 2, 2), // R2 = 0xFFFF0000
            ld(4, 2, 0x0C),
            syscall(3),
            addi(5, 0, 9),
            HALT,
        ];
        let cpu = run_supervisor(kind, VCTL_SEN, &code, &supervisor_map());
        assert_eq!(cpu.read_reg(4), (0x0B << 26) | (25 << 21), "{kind:?}");
        assert_eq!(cpu.read_reg(5), 9, "{kind:?}");
    }
}

#[test]
fn supervisor_translation_leaves_user_mode_to_the_regions() {
    // EN = 0, SEN = 1: U uses physical addresses and the Extension P regions.
    for &kind in KINDS {
        let user = [addi(2, 0, 0x3000), ld(4, 2, 0), ld(5, 2, 0x100)];
        let mut cpu = boot(kind, &[], &[IRET], &supervisor_map());
        let program = [
            addi(1, 0, 0x1000),
            mtsr(0x10, 1),
            addi(1, 0, 0x3100),
            mtsr(0x11, 1),
            addi(1, 0, 7),
            mtsr(0x12, 1),
            addi(1, 0, L1 as i16),
            mtsr(SR_PTBR, 1),
            addi(1, 0, VCTL_SEN),
            mtsr(SR_VCTL, 1),
            addi(1, 0, USER_CODE_PA as i16),
            mtsr(SR_EPC, 1),
            addi(1, 0, 0x08),
            mtsr(SR_STATUS, 1),
            IRET,
        ];
        cpu.load_program(USER_CODE_PA, &words(&user));
        cpu.load_program(0x800, &words(&program));
        cpu.write_mem_u32_be(0x3000, 0x1234);
        cpu.write_mem_u32_be(0x2000, 0x9999);
        cpu.set_pc(0x800);
        cpu.run(8000);
        assert!(!cpu.is_running(), "{kind:?}");
        assert_eq!(cpu.read_reg(4), 0x1234, "{kind:?}");
        assert_eq!(cpu.read_reg(11), 0x8005_0001, "{kind:?}");
    }
}

/// A hot S-mode loop runs natively under translation, and a remap with
/// TLBINV inside the same run reaches the native code's software TLB.
#[test]
fn supervisor_loops_follow_remapping() {
    for &kind in KINDS {
        let code = [
            addi(2, 0, 0x3000),
            addi(9, 0, 100),
            addi(3, 0, 0),
            // loop 1
            ld(4, 2, 8),
            r(0x03, 5, 5, 4),
            addi(3, 3, 1),
            i(0x08, 3, 9, -16),
            addi(22, 0, 0x7000),
            addi(23, 0, pte(0x4000, V | R | W | U) as i16),
            st(23, 22, 4 * 3),
            mtsr(SR_TLBINV, 2),
            addi(3, 0, 0),
            // loop 2
            ld(4, 2, 8),
            r(0x03, 6, 6, 4),
            addi(3, 3, 1),
            i(0x08, 3, 9, -16),
            HALT,
        ];
        let mut map = supervisor_map();
        // The tables themselves must be reachable: VA 0x7000 -> PA 0x7000.
        map.push((L2_LOW, 7, pte(L2_LOW, V | R | W)));
        let mut cpu = boot(kind, &[], &[IRET], &map);
        let mut program = vec![
            addi(1, 0, L1 as i16),
            mtsr(SR_PTBR, 1),
            addi(1, 0, VCTL_SEN),
            mtsr(SR_VCTL, 1),
        ];
        program.extend_from_slice(&code);
        cpu.load_program(0x800, &words(&program));
        cpu.write_mem_u32_be(0x2008, 7);
        cpu.write_mem_u32_be(0x4008, 11);
        cpu.set_pc(0x800);
        cpu.run(40_000);
        assert!(!cpu.is_running(), "{kind:?} pc={:08X}", cpu.pc());
        assert_eq!((cpu.read_reg(5), cpu.read_reg(6)), (700, 1100), "{kind:?}");
        #[cfg(feature = "jit")]
        if kind == CpuKind::JitRelaxed {
            let stats = cpu.jit_stats().unwrap();
            assert!(stats.native_instructions > 200, "{stats:?}");
        }
    }
}
