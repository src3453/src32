//! What the debugger page can ask for, as JSON. Asking has no side effect on
//! the guest.
use std::fmt::{Display, Write as _};

use crate::Machine;
use cpt32::cpu::InstructionMode;
use cpt32::cpu_privilege::{DebugTranslation, describe_cause};
use cpt32::devices::debug::{CommandLog, DebugImage};
use cpt32::devices::irqc::irqc::IRQC_BASE;
use cpt32::devices::sgc::sgc::opcode_name as sgc_opcode;
use cpt32::devices::vpu::vpu::opcode_name as vpu_opcode;
use cpt32::devices::vpu::wgsl::engine as gpu;

/// Command log lines sent at once.
const LOG_LINES: usize = 200;

/// Escape a JSON string, quotes included.
fn text(value: &str) -> String {
    let mut out = String::from("\"");
    for c in value.chars() {
        match c {
            '"' | '\\' => out.extend(['\\', c]),
            c if c < ' ' => write!(out, "\\u{:04x}", c as u32).unwrap(),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

fn list<T>(items: impl IntoIterator<Item = T>, show: impl FnMut(T) -> String) -> String {
    format!("[{}]", items.into_iter().map(show).collect::<Vec<_>>().join(","))
}

fn numbers<T: Display>(items: impl IntoIterator<Item = T>) -> String {
    list(items, |item| item.to_string())
}

fn option<T: Display>(value: Option<T>) -> String {
    value.map_or("null".into(), |value| value.to_string())
}

/// A finite float; JSON has no others.
fn float(value: f64) -> String {
    if value.is_finite() { value.to_string() } else { "null".into() }
}

/// Questions: 0 status, 1 CPU registers, 2 `b` instructions from `a`,
/// 3 `b` memory bytes from `a`, 4 memory map, 5 VPU, 6 SGC, 7 translate `a`,
/// 8 disks, 9 command capture on (`a` = 1) or off.
pub fn query(machine: &mut Machine, what: u32, a: u32, b: u32) -> String {
    match what {
        0 => status(machine),
        1 => registers(machine),
        2 => disassembly(machine, a, b.min(512)),
        3 => memory(machine, a, b.min(4096)),
        4 => list(machine.cpu.bus_memory_map(), |region| {
            format!(
                r#"{{"start":{},"size":{},"name":{}}}"#,
                region.start,
                region.size,
                text(region.name)
            )
        }),
        5 => vpu(machine),
        6 => sgc(machine),
        7 => translate(machine, a),
        8 => disks(machine),
        9 => {
            let vdp = machine.vdp.borrow();
            vdp.vpu().borrow_mut().set_debug_capture(a != 0);
            vdp.sgc().set_debug_capture(a != 0);
            "true".into()
        }
        _ => "null".into(),
    }
}

/// Pictures: 0 VPU color target, 1 VPU depth, 2 VPU display, 3 texture `id`,
/// 4 SGC command surface, 5 SGC display surface.
pub fn image(machine: &Machine, what: u32, id: u32) -> Option<DebugImage> {
    let vdp = machine.vdp.borrow();
    let vpu = vdp.vpu().borrow();
    match what {
        0 => vpu.debug_color_target(),
        1 => vpu.debug_depth_target().map(|(image, _)| image),
        2 => vpu.debug_display(),
        3 => vpu.debug_texture(id, 0, 0),
        4 => vdp.sgc().debug_surface(false),
        5 => vdp.sgc().debug_surface(true),
        _ => None,
    }
}

fn status(machine: &mut Machine) -> String {
    let counters = machine.cpu.counters();
    let jit = counters.jit.map_or("null".into(), |jit| {
        format!(
            r#"{{"blocks":{},"code_bytes":{},"compilations":{},"compile_ms":{},"failures":{},"native_instructions":{},"fallback_cycles":{},"invalidations":{},"resets":{},"memory_helper_calls":{}}}"#,
            jit.cached_blocks,
            jit.native_code_bytes,
            jit.compilations + jit.batch_compilations,
            float(jit.compile_time.as_secs_f64() * 1000.0),
            jit.compile_failures,
            jit.native_instructions,
            jit.fallback_cycles,
            jit.invalidations,
            jit.cache_resets,
            jit.memory_helper_calls,
        )
    });
    let [draws, readbacks, surfaces, textures] = gpu::statistics();
    format!(
        r#"{{"cpu":{},"frames":{},"cycles":{},"running_cycles":{},"instructions":{},"running":{},"pc":{},"clock_hz":{},"decode_cache":{},"spin_skipped":{},"jit":{jit},"gpu":{{"draws":{draws},"readbacks":{readbacks},"surfaces":{surfaces},"textures":{textures},"available":{}}}}}"#,
        text(counters.kind.as_str()),
        machine.frames,
        counters.cycles,
        machine.cpu.running_cycles(),
        counters.instructions,
        machine.cpu.is_running(),
        machine.cpu.pc(),
        cpt32::sys::master_clock(),
        counters.decode_cache.map_or("null".into(), |(hits, misses)| numbers([hits, misses])),
        counters.spin_skipped_cycles,
        gpu::available(),
    )
}

fn registers(machine: &mut Machine) -> String {
    let system = machine.cpu.system_snapshot();
    // PENDING and ENABLE are 16-bit registers in the upper halves.
    let mut irqc =
        |offset| option(machine.cpu.read_debug_mem_u32_be(IRQC_BASE + offset).map(|v| v >> 16));
    let irqc = format!("[{},{}]", irqc(0), irqc(4));
    let cpu = &machine.cpu;
    format!(
        r#"{{"r":{},"pc":{},"short":{},"running":{},"status":{},"ie":{},"user":{},"epc":{},"cause":{},"cause_text":{},"irq_pending":{},"translating":{},"ptbr":{},"vfault":{},"tlb":{},"irqc":{irqc}}}"#,
        numbers((0..32).map(|n| cpu.read_reg(n))),
        cpu.pc(),
        cpu.instruction_mode() == InstructionMode::Short,
        cpu.is_running(),
        system.status,
        system.ie,
        system.user,
        system.epc,
        system.cause,
        text(&describe_cause(system.cause)),
        option(system.irq_pending),
        system.mmu.translating,
        system.mmu.ptbr,
        system.mmu.vfault,
        system.mmu.entries.len(),
    )
}

/// The bytes come through the current translation, like an instruction fetch.
fn disassembly(machine: &mut Machine, mut address: u32, count: u32) -> String {
    let mut mode = machine.cpu.instruction_mode();
    list(0..count, |_| {
        let decoded = machine.cpu.decode_at(address, mode);
        let line = format!(
            r#"{{"a":{address},"n":{},"t":{}}}"#,
            decoded.size,
            text(&decoded.text)
        );
        address = address.wrapping_add(u32::from(decoded.size.max(2)));
        mode = decoded.next_mode;
        line
    })
}

/// Virtual memory as the CPU sees it; `null` where nothing can be read.
fn memory(machine: &mut Machine, address: u32, count: u32) -> String {
    list(0..count, |n| {
        let va = address.wrapping_add(n);
        let pa = match machine.cpu.system_snapshot().mmu.translating {
            false => Some(va),
            true => match machine.cpu.mmu_translate(va) {
                DebugTranslation::Mapped { physical, .. } => Some(physical),
                _ => None,
            },
        };
        option(pa.and_then(|pa| machine.cpu.read_debug_mem_u8(pa)))
    })
}

fn translate(machine: &mut Machine, address: u32) -> String {
    match machine.cpu.mmu_translate(address) {
        DebugTranslation::Mapped { physical, flags, in_tlb } => format!(
            r#"{{"physical":{physical},"read":{},"write":{},"execute":{},"user":{},"in_tlb":{in_tlb}}}"#,
            flags.read, flags.write, flags.execute, flags.user
        ),
        DebugTranslation::Unmapped => r#"{"error":"unmapped"}"#.into(),
        DebugTranslation::BusError => r#"{"error":"bus error"}"#.into(),
    }
}

fn log(log: Option<&CommandLog>, name: fn(u8) -> &'static str) -> String {
    let Some(log) = log else { return "null".into() };
    let entries = log.entries();
    let recent = entries.iter().skip(entries.len().saturating_sub(LOG_LINES));
    list(recent, |entry| {
        format!(
            r#"{{"seq":{},"op":{},"name":{},"words":{},"total":{},"ok":{}}}"#,
            entry.seq,
            entry.opcode,
            text(name(entry.opcode)),
            numbers(entry.words.iter().take(16)),
            entry.total_words,
            entry.ok
        )
    })
}

fn vpu(machine: &Machine) -> String {
    let vdp = machine.vdp.borrow();
    let vpu = vdp.vpu().borrow();
    let s = vpu.debug_snapshot();
    let t = s.target;
    format!(
        r#"{{"status":{},"fifo":{},"resolution":[{},{}],"gpu":{},"target":{{"color":{},"depth":{},"width":{},"height":{}}},"display":{},"depth_test":{},"depth_func":{},"color888":{},"programs":[{},{}],"shaders":{},"textures":{},"models":{},"samplers":{},"last_draw_cycles":{},"log":{}}}"#,
        s.status,
        s.fifo_depth,
        s.resolution.0,
        s.resolution.1,
        s.gpu,
        t.color_base,
        t.z_base,
        t.width,
        t.height,
        s.display_base,
        s.rop.depth_test,
        s.rop.depth_func,
        s.rop.color888,
        option(s.bound[0]),
        option(s.bound[1]),
        numbers(s.shaders.iter().map(|(id, _)| id)),
        list(&s.textures, |(id, texture)| format!(
            r#"{{"id":{id},"width":{},"height":{},"levels":{},"format":{},"where":{}}}"#,
            texture.width,
            texture.height,
            texture.levels,
            text(&format!("{:?}", texture.format)),
            text(&texture.storage_kind())
        )),
        s.models.len(),
        list(&s.samplers, |(id, _)| option(*id)),
        s.last_draw_cycles,
        log(vpu.debug_log(), vpu_opcode),
    )
}

fn sgc(machine: &Machine) -> String {
    let vdp = machine.vdp.borrow();
    let s = vdp.sgc().debug_snapshot();
    format!(
        r#"{{"enabled":{},"status":{},"resolution":[{},{}],"surface":{},"display":{},"index8":{},"geometry":[{},{},{}],"color":{},"fifo":{},"sprites":{},"log":{}}}"#,
        s.enabled,
        s.status,
        s.resolution.0,
        s.resolution.1,
        s.surface_base,
        s.display_base,
        s.index8,
        s.geometry.0,
        s.geometry.1,
        s.geometry.2,
        s.color_index,
        s.fifo.len(),
        s.sprites.len(),
        log(vdp.sgc().debug_log().as_ref(), sgc_opcode),
    )
}

fn disks(machine: &Machine) -> String {
    list(machine.cpu.disk_debug_info(), |disk| {
        let guest = &disk.guest;
        format!(
            r#"{{"slot":{},"kind":{},"sectors":{},"read_only":{},"busy":{},"writing":{},"lba":{},"rate":{},"latency_ms":{},"reads":{},"writes":{},"errors":{},"sectors_read":{},"sectors_written":{},"busy_ratio":{}}}"#,
            disk.slot,
            text(match disk.kind {
                cpt32::devices::pec::idc::idc::DriveType::Fdd => "fdd",
                cpt32::devices::pec::idc::idc::DriveType::Hdd => "hdd",
            }),
            disk.capacity_sectors,
            disk.read_only,
            disk.busy,
            disk.writing,
            option(disk.lba),
            disk.transfer_rate_bytes_per_second,
            disk.access_latency_ms,
            guest.reads.count,
            guest.writes.count,
            guest.errors,
            guest.sectors_read,
            guest.sectors_written,
            float(guest.busy_cycles as f64 / (disk.cycle - disk.since_cycle).max(1) as f64),
        )
    })
}
