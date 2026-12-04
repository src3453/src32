//! Host speed of a load/store loop in S mode and in translated U mode
//! (Extension V), as a Foundation process runs it, with idle platform devices.
//!
//! usage: cpu_user_bench [cycles [samples [FILTER]]], FILTER like `cached-relaxed/U+V`
use cpt32::bus::{Bus, connect_bmc_dmac};
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::pec::idc::idc::connect_idc;
use cpt32::devices::pec::pec::connect_pec_input;
use cpt32::devices::ram::connect_ram;
use std::time::{Duration, Instant};

const SR_STATUS: i16 = 0x00;
const SR_EPC: i16 = 0x01;
const SR_USP: i16 = 0x08;
const SR_VCTL: i16 = 0x40;
const SR_PTBR: i16 = 0x41;

const L1: u32 = 0x6000;
const L2: u32 = 0x7000;
const CODE_PA: u32 = 0x1000;
const CODE_VA: u32 = 0x2000;
const DATA_PA: u32 = 0x2000;
const DATA_VA: u32 = 0x3000;

fn i(op: u32, rd: u32, rs1: u32, imm: i16) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | u32::from(imm as u16)
}
fn addi(rd: u32, rs1: u32, imm: i16) -> u32 {
    i(0x04, rd, rs1, imm)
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
const IRET: u32 = 0x20 << 26;

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_be_bytes()).collect()
}

/// R3 points at the data page. Half of the instructions access memory, and
/// every pass stores a new value, so the loop is never a spin.
fn body() -> Vec<u32> {
    let mut words = vec![
        ld(4, 3, 0),
        addi(4, 4, 1),
        st(4, 3, 0),
        ldb(5, 3, 3),
        st(5, 3, 8),
        ld(6, 3, 12),
        addi(6, 6, 3),
        st(6, 3, 12),
    ];
    words.push(i(0x09, 0, 0, -((words.len() as i16 + 1) * 4)));
    words
}

fn boot(kind: CpuKind, user: bool) -> AnyCpu {
    let mut bus = Bus::new();
    connect_ram(&mut bus);
    connect_bmc_dmac(&mut bus);
    let _input = connect_pec_input(&mut bus);
    connect_idc(&mut bus, std::array::from_fn(|_| None));
    let mut cpu = AnyCpu::new(kind, bus);
    let mut code = vec![addi(3, 0, if user { DATA_VA } else { DATA_PA } as i16)];
    code.extend(body());
    cpu.load_program(CODE_PA, &bytes(&code));
    if user {
        cpu.load_program(
            0,
            &bytes(&[
                addi(1, 0, L1 as i16),
                mtsr(SR_PTBR, 1),
                addi(1, 0, 1),
                mtsr(SR_VCTL, 1),
                addi(1, 0, 0x1800),
                mtsr(SR_USP, 1),
                addi(1, 0, CODE_VA as i16),
                mtsr(SR_EPC, 1),
                addi(1, 0, 0x08),
                mtsr(SR_STATUS, 1),
                IRET,
            ]),
        );
        cpu.write_mem_u32_be(L1, L2 | 1);
        cpu.write_mem_u32_be(L2 + (CODE_VA >> 12) * 4, CODE_PA | 0x1B); // V R X U
        cpu.write_mem_u32_be(L2 + (DATA_VA >> 12) * 4, DATA_PA | 0x17); // V R W U
        cpu.set_pc(0);
    } else {
        cpu.set_pc(CODE_PA);
    }
    cpu.run(4096); // boot, enter U mode and warm the caches
    cpu
}

fn timed(cpu: &mut AnyCpu, cycles: usize) -> Duration {
    let start = Instant::now();
    cpu.run(cycles);
    start.elapsed()
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let cycles = args.first().map_or(Ok(2_000_000), |v| v.parse::<usize>())?;
    let samples = args.get(1).map_or(Ok(7), |v| v.parse::<usize>())?;
    let filter = args.get(2);
    let kinds = [CpuKind::CachedRelaxed, CpuKind::Cached, CpuKind::Pipelined];
    for kind in kinds {
        for user in [false, true] {
            let name = format!("{}/{}", kind.as_str(), if user { "U+V" } else { "S" });
            if filter.is_some_and(|filter| !name.contains(filter.as_str())) {
                continue;
            }
            let mut times = Vec::new();
            let mut stored = None;
            for _ in 0..samples {
                let mut cpu = boot(kind, user);
                times.push(timed(&mut cpu, cycles));
                let value = cpu.read_mem_u32_be(DATA_PA);
                assert!(stored.is_none_or(|v| v == value), "runs disagree");
                assert!(value > 1000, "loop did not run (value {value})");
                stored = Some(value);
            }
            times.sort_unstable();
            let ms = times[times.len() / 2].as_secs_f64() * 1000.0;
            println!(
                "{:<14} {:<4} {cycles} cycles: {ms:8.3} ms  {:7.1} MHz",
                kind.as_str(),
                if user { "U+V" } else { "S" },
                cycles as f64 / ms / 1000.0
            );
        }
    }
    Ok(())
}
