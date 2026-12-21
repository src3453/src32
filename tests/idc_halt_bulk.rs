//! A CPU halted while an IDC command runs must advance in bulk (seek latency
//! and sector waits to their deadline, the beats of one staged sector back to
//! back) without any visible difference from per-cycle ticking. The guest
//! issues DMA READ/WRITE/READ commands, waits for each with HALT woken by the
//! IDC completion IRQ, and takes a periodic timer IRQ meanwhile. Every CPU
//! kind runs once with uneven run budgets (bulk) and once with `run(1)`
//! calls (one tick per call, no bulk); registers, counters, controller
//! registers, memory and the written image must match at every checkpoint.
//! The polled variant checks the spin fast-forward over IDC DMA beats the
//! same way, including loops that read REMAIN and the destination memory.
use cpt32::bus::{Bus, connect_devices_with_vdp};
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::pec::idc::idc::{Idc, connect_idc};
use cpt32::devices::pec::pec::connect_pec_input;
use cpt32::devices::pec::rng::connect_rng;
use std::path::{Path, PathBuf};

const DMAC: u32 = 0x8005_0000;
const BMC: u32 = 0x8006_0000;
const PEC: u32 = 0x8004_0000;
const IDC: u32 = 0x8004_1000;
const IDC_DATA: u32 = 0x8004_1024;
const IRQC: u32 = 0xFFFF_0000;
const HANDLER: u32 = 0x800;
const BUF_A: u32 = 0x0010_0000;
const BUF_B: u32 = 0x0012_0000;
const SECTORS: u32 = 8;
const STACK: u32 = 0x0000_8000;

fn r(op: u32, rd: u32, a: u32, b: u32) -> u32 {
    (op << 26) | (rd << 21) | (a << 16) | (b << 11)
}

fn i(op: u32, rd: u32, a: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (a << 16) | u32::from(imm as u16)
}

fn load_constant(words: &mut Vec<u32>, rd: u32, value: u32) {
    words.push(i(0x3d, rd, 0, (value >> 16) as i16));
    words.push(i(0x3c, rd, 0, value as i16));
}

fn store(words: &mut Vec<u32>, value: u32, base: u32, offset: i16) {
    load_constant(words, 1, value);
    words.push(i(0x02, 1, base, offset));
}

/// How the guest waits for the IDC.
#[derive(Clone, Copy, PartialEq, Debug)]
enum Wait {
    /// HALT, woken by the IDC completion (or timer) IRQ.
    Halt,
    /// A C-like STATUS polling loop with a stack spill; the first command
    /// also waits on the channel's REMAIN and the last one on its
    /// destination memory.
    Poll,
}

fn branch_back(words: &mut Vec<u32>, op: u32, a: u32, b: u32, target: usize) {
    let offset = (target as i32 - words.len() as i32 - 1) * 4;
    words.push(i(op, a, b, offset as i16));
}

/// DMA READ (`read`) or WRITE of `SECTORS` sectors at `lba` of `slot`
/// to/from `buffer`, then wait until the IDC is no longer busy.
fn command(
    words: &mut Vec<u32>,
    wait: Wait,
    index: u32,
    read: bool,
    slot: u32,
    lba: u32,
    buffer: u32,
) {
    store(words, 6, 10, 0x110); // clear channel 0 DONE/ERROR
    store(words, 6, 11, 0x08); // clear IDC DONE/ERROR
    store(words, slot, 11, 0x14);
    store(words, lba, 11, 0x1c);
    store(words, SECTORS, 11, 0x20);
    let (src, dst, control) = if read {
        (IDC_DATA, buffer, 0x104)
    } else {
        (buffer, IDC_DATA, 0x110)
    };
    store(words, src, 10, 0x100);
    store(words, dst, 10, 0x104);
    store(words, SECTORS * 512, 10, 0x108);
    store(words, if read { 1 } else { 2 }, 11, 0x18);
    store(words, control, 10, 0x10c);
    if wait == Wait::Poll && index == 0 {
        // REMAIN changes with every beat while the comparison repeats.
        load_constant(words, 4, 0x300);
        let head = words.len();
        words.push(i(0x01, 3, 10, 0x114)); // LD R3, [CH0_REMAIN]
        words.push(r(0x17, 3, 3, 4)); // SLTU R3, R3, R4
        branch_back(words, 0x07, 3, 0, head); // BEQ R3, R0
        words.push(i(0x01, 7, 10, 0x114)); // R7 = REMAIN just after the exit
    }
    if wait == Wait::Poll && index == 2 {
        // Wait for the DMA to reach a word in the 5th destination sector.
        let head = words.len();
        load_constant(words, 9, buffer + 4 * 512 + 4);
        words.push(i(0x01, 3, 9, 0)); // LD R3, [watched]
        branch_back(words, 0x07, 3, 0, head); // BEQ R3, R0
        words.push(i(0x01, 8, 10, 0x114)); // R8 = REMAIN when it was seen
    }
    let head = words.len();
    match wait {
        Wait::Halt => words.push(r(0x3f, 0, 0, 0)), // HALT
        Wait::Poll => {
            words.push(i(0x01, 3, 11, 0x08)); // LD R3, [IDC STATUS]
            words.push(i(0x02, 3, 29, -4)); // ST [SP-4], R3
            words.push(i(0x01, 3, 29, -4)); // LD R3, [SP-4]
        }
    }
    if wait == Wait::Halt {
        words.push(i(0x01, 3, 11, 0x08)); // LD R3, [IDC STATUS]
    }
    words.push(r(0x0c, 3, 3, 2)); // AND R3, R3, R2 (BUSY)
    words.push(i(
        0x08,
        0,
        3,
        ((head as i32 - words.len() as i32 - 1) * 4) as i16,
    )); // BNE
    words.push(i(0x01, 4, 11, 0x38)); // R4 = ERROR_CODE
    words.push(r(0x0d, 5, 5, 4)); // OR R5, R5, R4
}

fn program(wait: Wait) -> Vec<u8> {
    let mut words = Vec::new();
    load_constant(&mut words, 10, DMAC);
    load_constant(&mut words, 11, IDC);
    load_constant(&mut words, 21, PEC);
    load_constant(&mut words, 22, IRQC);
    load_constant(&mut words, 29, STACK);
    load_constant(&mut words, 30, HANDLER); // every IRQ vector is JR R30
    words.push(i(0x04, 2, 0, 1));
    words.push(i(0x04, 24, 0, (1 << 2) | (1 << 4))); // IRQC: IDC, PeC timer
    words.push(i(0x16, 24, 22, 0x44));
    store(&mut words, 6999, 21, 0x410); // timer 0 compare
    store(&mut words, 6999, 21, 0x418); // timer 0 reload
    store(&mut words, 1 | 4 | 8, 21, 0x400); // periodic, enable, IRQ
    store(&mut words, 1, 21, 0x184); // timer channel 0 enable
    store(&mut words, 1, 10, 0x04); // DMAC enable
    store(&mut words, 1, 10, 0x08); // channel 0 enable
    store(&mut words, 3, 11, 0x0c); // IDC completion and error IRQs
    command(&mut words, wait, 0, true, 0, 3, BUF_A);
    command(&mut words, wait, 1, false, 1, 5, BUF_A);
    command(&mut words, wait, 2, true, 1, 4, BUF_B);
    store(&mut words, 0, 21, 0x400); // stop the timer
    words.push(i(0x04, 6, 0, 1)); // R6 = 1: finished
    words.push(r(0x3f, 0, 0, 0)); // HALT
    words.iter().flat_map(|word| word.to_be_bytes()).collect()
}

fn handler() -> Vec<u8> {
    [
        i(0x04, 20, 20, 1),
        i(0x04, 23, 0, 3),
        i(0x02, 23, 11, 0x10), // IDC IRQ_STATUS W1C
        i(0x04, 23, 0, 1),
        i(0x02, 23, 21, 0x18c), // timer ACK
        i(0x04, 23, 0, (1 << 2) | (1 << 4)),
        i(0x16, 23, 22, 0x40), // IRQC pending W1C
        0x8000_0000,           // IRET
    ]
    .iter()
    .flat_map(|word| word.to_be_bytes())
    .collect()
}

/// Slot 0 transfers faster than its DMA beats drain a sector (the next
/// deadline has passed when a sector ends); slot 1 waits ~10k cycles per
/// sector with no seek latency.
fn disk_dir(name: &str) -> PathBuf {
    let dir =
        std::env::temp_dir().join(format!("cpt32-idc-halt-bulk-{}-{name}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    for (file, seed) in [("a.img", 7u32), ("b.img", 13)] {
        let image: Vec<u8> = (0..32 * 512u32)
            .map(|index| (index.wrapping_mul(2_654_435_761).wrapping_add(seed) >> 11) as u8)
            .collect();
        std::fs::write(dir.join(file), image).unwrap();
    }
    std::fs::write(
        dir.join("config.yaml"),
        "disk:\n\
         \x20 - slot: 0\n    type: hdd\n    image: a.img\n    transfer_rate_bytes_per_second: 48000000\n    access_latency_ms: 1\n\
         \x20 - slot: 1\n    type: hdd\n    image: b.img\n    transfer_rate_bytes_per_second: 2400000\n    access_latency_ms: 0\n",
    )
    .unwrap();
    dir
}

fn machine(kind: CpuKind, wait: Wait, dir: &Path) -> AnyCpu {
    let mut bus = Bus::new();
    let _input = connect_pec_input(&mut bus);
    connect_rng(&mut bus);
    connect_devices_with_vdp(&mut bus);
    connect_idc(
        &mut bus,
        Idc::load_drives(&dir.join("config.yaml")).expect("drive config"),
    );
    let mut cpu = AnyCpu::new(kind, bus);
    cpu.load_program(0, &program(wait));
    cpu.load_program(HANDLER, &handler());
    for vector in 0..16 {
        cpu.write_mem_u32_be(0xFFFF_0100 + vector * 4, r(0x0b, 30, 0, 0));
    }
    cpu.set_pc(0);
    cpu
}

fn same(a: &mut AnyCpu, b: &mut AnyCpu, step: usize) {
    let context = format!("{:?} step {step} pc={:#x}", a.kind(), a.pc());
    for reg in 0..32 {
        assert_eq!(a.read_reg(reg), b.read_reg(reg), "R{reg} {context}");
    }
    assert_eq!(a.pc(), b.pc(), "{context}");
    assert_eq!(a.cycles(), b.cycles(), "{context}");
    assert_eq!(a.running_cycles(), b.running_cycles(), "{context}");
    assert_eq!(
        a.instructions_executed(),
        b.instructions_executed(),
        "{context}"
    );
    assert_eq!(a.is_running(), b.is_running(), "{context}");
    assert_eq!(a.epc(), b.epc(), "{context}");
    assert_eq!(a.pipeline_stats(), b.pipeline_stats(), "{context}");
    for address in [
        DMAC + 0x10,
        DMAC + 0x110,
        DMAC + 0x114,
        BMC + 0x08,
        BMC + 0x0C,
        BMC + 0x10,
        IDC + 0x08,
        IDC + 0x10,
        IDC + 0x38,
        IRQC + 0x40,
        PEC + 0x408,
    ] {
        assert_eq!(
            a.read_debug_mem_u32_be(address),
            b.read_debug_mem_u32_be(address),
            "{address:#x} {context}"
        );
    }
    for base in [BUF_A, BUF_B] {
        for offset in (0..SECTORS * 512).step_by(256) {
            assert_eq!(
                a.read_debug_mem_u32_be(base + offset),
                b.read_debug_mem_u32_be(base + offset),
                "{:#x} {context}",
                base + offset
            );
        }
    }
}

fn kinds() -> Vec<CpuKind> {
    let mut kinds = vec![
        CpuKind::Pipelined,
        CpuKind::Scalar,
        CpuKind::Cached,
        CpuKind::CachedRelaxed,
    ];
    if cfg!(feature = "jit") {
        kinds.push(CpuKind::Jit);
    }
    kinds
}

/// Run every CPU kind with uneven budgets against `run(1)` (one tick per
/// call: no bulk HALT advance and no spin fast-forward, whose room is then
/// below one loop period).
fn check(wait: Wait) {
    for kind in kinds() {
        let ref_dir = disk_dir(&format!("{kind:?}-{wait:?}-ref"));
        let bulk_dir = disk_dir(&format!("{kind:?}-{wait:?}-bulk"));
        let mut reference = machine(kind, wait, &ref_dir);
        let mut bulk = machine(kind, wait, &bulk_dir);
        let budgets = [1, 13, 977, 50_000, 3, 20_000, 511, 512, 1023, 6999];
        let mut step = 0;
        let finished = |cpu: &AnyCpu| cpu.read_reg(6) == 1 && !cpu.is_running();
        while !finished(&reference) && step < 100_000 {
            let budget = budgets[step % budgets.len()];
            for _ in 0..budget {
                reference.run(1);
            }
            bulk.run(budget);
            same(&mut reference, &mut bulk, step);
            step += 1;
        }
        assert!(finished(&reference), "{kind:?} did not finish");
        assert_eq!(reference.read_reg(5), 0, "{kind:?} IDC error");
        assert!(reference.read_reg(20) > 10, "{kind:?} IRQs");
        if wait == Wait::Poll {
            let remain = reference.read_reg(7);
            assert!(remain < 0x300 && remain > 0x200, "{kind:?} R7 {remain:#x}");
            let seen = reference.read_reg(8);
            assert!(seen >= 0x7E0 && seen <= 0x800, "{kind:?} R8 {seen:#x}");
            if kind != CpuKind::Pipelined {
                assert!(bulk.spin_skipped_cycles() > 100_000, "{kind:?} skipped");
            }
        }
        // The written range read back equals what was read from slot 0.
        for offset in (0..SECTORS * 512).step_by(4) {
            let written = reference.read_debug_mem_u32_be(BUF_A + offset);
            let lba5 = offset as usize + 512;
            if lba5 < SECTORS as usize * 512 {
                assert_eq!(
                    reference.read_debug_mem_u32_be(BUF_B + lba5 as u32),
                    written,
                    "{kind:?} read-back {offset:#x}"
                );
            }
        }
        for file in ["a.img", "b.img"] {
            assert_eq!(
                std::fs::read(ref_dir.join(file)).unwrap(),
                std::fs::read(bulk_dir.join(file)).unwrap(),
                "{kind:?} {file}"
            );
        }
        std::fs::remove_dir_all(&ref_dir).ok();
        std::fs::remove_dir_all(&bulk_dir).ok();
    }
}

#[test]
fn halted_idc_dma_matches_per_cycle_ticks() {
    check(Wait::Halt);
}

#[test]
fn polled_idc_dma_fast_forward_matches_per_cycle_ticks() {
    check(Wait::Poll);
}

/// `jit-relaxed` samples IRQs per block, so it cannot run in lockstep; its
/// results must still match. It runs natively while the DMA waits for the
/// media, including the loop that watches the destination.
#[cfg(feature = "jit")]
#[test]
fn jit_relaxed_polled_idc_dma_sees_the_beats_in_order() {
    let dir = disk_dir("jit-relaxed");
    let mut cpu = machine(CpuKind::JitRelaxed, Wait::Poll, &dir);
    cpu.set_jit_tier_thresholds(2, 0);
    cpu.run(5_000_000);
    assert!(
        !cpu.is_running() && cpu.read_reg(6) == 1,
        "pc={:#x}",
        cpu.pc()
    );
    assert_eq!(cpu.read_reg(5), 0, "IDC error");
    let remain = cpu.read_reg(7);
    assert!(remain < 0x300 && remain > 0x200, "R7 {remain:#x}");
    let seen = cpu.read_reg(8);
    assert!((0x7E0..=0x800).contains(&seen), "R8 {seen:#x}");
    for offset in (0..SECTORS * 512 - 512).step_by(4) {
        assert_eq!(
            cpu.read_debug_mem_u32_be(BUF_B + 512 + offset),
            cpu.read_debug_mem_u32_be(BUF_A + offset),
            "read-back {offset:#x}"
        );
    }
    assert!(cpu.jit_stats().unwrap().native_instructions > 1000);
    std::fs::remove_dir_all(&dir).ok();
}
