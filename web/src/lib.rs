//! CPT32 for the browser: a plain `cdylib` with a C ABI (no wasm-bindgen).
//!
//! `web/www/worker.js` instantiates it in a Web Worker and provides the
//! imports of `cpt32::web_host`. The page describes the machine first
//! (`cpt32_option`, `cpt32_set_bios`, `cpt32_set_program`,
//! `cpt32_insert_disk`), then `cpt32_power_on` builds it. The description
//! survives `cpt32_power_on`, which therefore is also the power cycle.
//!
//! One machine lives in a thread-local. Returned pointers are valid until the
//! next call of the same function.

mod debug;

use std::cell::RefCell;
use std::rc::Rc;

use cpt32::bus::{Bus, connect_bmc_dmac};
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::bios::{BIOS_BASE, BiosRom};
use cpt32::devices::pec::idc::idc::{Drive, DriveType, Idc, connect_idc};
use cpt32::devices::pec::pec::{HostInputEvent, PeCInputHandle, connect_pec_input_sync};
use cpt32::devices::pec::rng::connect_rng;
use cpt32::devices::pec::serial::{UartHandle, connect_uart_handle};
use cpt32::devices::pec::timing::RtcSettings;
use cpt32::devices::ram::connect_ram_with_size;
use cpt32::devices::sgu::s3w2::SguVersion;
use cpt32::devices::sgu::sgu::{SoundUnits, connect_sound_with_version};
use cpt32::devices::vdp::chr_rom::{UNIFONT_BMP_ROM, lookup_row};
use cpt32::devices::vdp::vdp::{MAX_VDP_VRAM_SIZE, Vdp, connect_vdp_with_timing};
use cpt32::web_host::now_ms;

const PCG_FONT: &[u8] = include_bytes!("../../assets/UNSCII.F08");
const DRIVES: usize = 4;
/// Slices of a frame between checks of the time budget.
const SLICES: usize = 32;
/// PeC interrupt source of the vertical blank.
const VSYNC_IRQ: u8 = 0;

#[derive(Clone, Copy)]
struct Disk {
    kind: DriveType,
    bytes: u64,
    read_only: bool,
}

impl Disk {
    fn drive(self, slot: usize) -> Option<Drive> {
        Drive::from_page(self.kind, slot as u32, self.bytes, self.read_only)
    }
}

/// The font of the 80x30 text mode, in code page 437 like `PCG_FONT`. The
/// repository has no 8x16 font file, so it is taken from the SGC's Unifont.
/// Characters that are 16 pixels wide there are squeezed.
fn font_8x16() -> Vec<u8> {
    const LOW: &str = "\0☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼";
    const HIGH: &str = "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u{a0}";
    let characters = LOW.chars().chain('\x20'..='\x7e').chain(['⌂']).chain(HIGH.chars());
    characters
        .flat_map(|c| (0..16).map(move |row| glyph_row(c, row)))
        .collect()
}

fn glyph_row(c: char, row: usize) -> u8 {
    let wide = |c: char| (0..16).any(|row| lookup_row(UNIFONT_BMP_ROM, c as u16, row).unwrap()[1] != 0);
    let row = lookup_row(UNIFONT_BMP_ROM, c as u16, row).unwrap();
    if c == '\0' {
        0
    } else if wide(c) {
        let pixels = u16::from_be_bytes(row);
        (0..8).fold(0, |out, x| out << 1 | u8::from(pixels >> (14 - x * 2) & 3 != 0))
    } else {
        row[0]
    }
}

/// What `cpt32_power_on` builds.
struct Config {
    cpu: CpuKind,
    ram_mib: u32,
    clock_mhz: u32,
    gpu: bool,
    gpu_timing: bool,
    realtime: bool,
    bios: Vec<u8>,
    program: Vec<u8>,
    disks: [Option<Disk>; DRIVES],
    breakpoints: Vec<u32>,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            cpu: CpuKind::JitRelaxed,
            ram_mib: 16,
            clock_mhz: 48,
            gpu: true,
            gpu_timing: false,
            realtime: true,
            bios: Vec::new(),
            program: Vec::new(),
            disks: [None; DRIVES],
            breakpoints: Vec::new(),
        }
    }
}

struct Machine {
    cpu: AnyCpu,
    vdp: Rc<RefCell<Vdp>>,
    idc: Rc<RefCell<Idc>>,
    sound: SoundUnits,
    uart: UartHandle,
    input: PeCInputHandle,
    rgba: Vec<u8>,
    size: (usize, usize),
    frames: u64,
    /// Slices of the current frame still to run, after a breakpoint.
    slices_left: usize,
    /// Drives accessed since the page last asked: bits 0-3 read, 4-7 write.
    lamps: u32,
    /// Sectors read and written per slot when `lamps` was last updated.
    sectors: [(u64, u64); DRIVES],
}

impl Machine {
    fn new(config: &Config) -> Result<Self, String> {
        cpt32::sys::set_master_clock(config.clock_mhz * 1_000_000);
        cpt32::devices::vpu::wgsl::engine::reset();
        let mut bus = Bus::new();
        let input = connect_pec_input_sync(&mut bus);
        bus.configure_rtc(RtcSettings { realtime: config.realtime, start_seconds: 0 });
        connect_ram_with_size(&mut bus, (config.ram_mib as usize) << 20);
        connect_bmc_dmac(&mut bus);
        let uart = UartHandle::new();
        uart.enable_capture();
        connect_uart_handle(&mut bus, &uart);
        connect_rng(&mut bus);
        let drives = std::array::from_fn(|slot| config.disks[slot].and_then(|d| d.drive(slot)));
        let idc = connect_idc(&mut bus, drives);
        let sound = connect_sound_with_version(&mut bus, SguVersion::default());
        let vdp = connect_vdp_with_timing(&mut bus, MAX_VDP_VRAM_SIZE, config.gpu_timing);
        vdp.borrow().set_vpu_gpu(config.gpu);
        vdp.borrow()
            .load_pcg_font_bytes(PCG_FONT)
            .and_then(|()| vdp.borrow().load_pcg_font_8x16_bytes(&font_8x16()))
            .map_err(|error| format!("PCG font: {error}"))?;
        let entry = if config.bios.is_empty() {
            None
        } else if cpt32::wax::is_wax(&config.bios) {
            let image = cpt32::wax::parse(&config.bios).map_err(|error| error.to_string())?;
            let (rom, entry) = BiosRom::from_wax(&image)?;
            bus.add_device(BIOS_BASE, "BIOS ROM", Box::new(rom));
            Some(entry)
        } else {
            bus.add_device(BIOS_BASE, "BIOS ROM", Box::new(BiosRom::from_raw(&config.bios)?));
            Some(BIOS_BASE)
        };
        let mut machine = Self {
            cpu: AnyCpu::new(config.cpu, bus),
            vdp,
            idc,
            sound,
            uart,
            input,
            rgba: Vec::new(),
            size: (0, 0),
            frames: 0,
            slices_left: 0,
            lamps: 0,
            sectors: [(0, 0); DRIVES],
        };
        let program_entry = machine.load(&config.program)?;
        machine.cpu.set_pc(entry.unwrap_or(program_entry));
        machine.cpu.set_breakpoints(&config.breakpoints);
        Ok(machine)
    }

    /// Put a raw or WAX v2 program into RAM and return its entry.
    fn load(&mut self, image: &[u8]) -> Result<u32, String> {
        if !cpt32::wax::is_wax(image) {
            self.cpu.load_program(0, image);
            return Ok(0);
        }
        let parsed = cpt32::wax::parse(image).map_err(|error| error.to_string())?;
        if parsed.is_lib {
            return Err(".wal libraries are not runnable".into());
        }
        cpt32::wax::reject_protected_direct_load(&parsed)?;
        for block in &parsed.blocks {
            self.cpu.load_program(block.load_address, block.data);
        }
        Ok(parsed.entry)
    }

    /// Run one video frame, or the rest of one that a breakpoint interrupted.
    /// With a budget, the CPU gets fewer cycles when the host is too slow, so
    /// that VSYNC and audio keep their rate. Returns the breakpoint hit.
    fn run_frame(&mut self, budget_ms: f64) -> Option<u32> {
        if self.slices_left == 0 {
            self.vdp.borrow_mut().tick();
            self.cpu.set_irq_source(VSYNC_IRQ, true);
            self.cpu.set_irq_source(VSYNC_IRQ, false);
            self.slices_left = SLICES;
        }
        let slice = self.cpu.cycles_per_frame().div_ceil(SLICES);
        let start = now_ms();
        let mut hit = None;
        while self.slices_left > 0 {
            self.cpu.run(slice);
            hit = self.cpu.take_breakpoint_hit();
            if hit.is_some() {
                break;
            }
            self.slices_left -= 1;
            if budget_ms > 0.0 && now_ms() - start > budget_ms {
                self.slices_left = 0;
            }
        }
        self.update_lamps();
        if hit.is_none() {
            self.frames += 1;
        }
        hit
    }

    fn update_lamps(&mut self) {
        for disk in self.cpu.disk_debug_info() {
            let now = (disk.guest.sectors_read, disk.guest.sectors_written);
            let before = std::mem::replace(&mut self.sectors[disk.slot], now);
            // A finished command adds its sectors; a running one is `busy`.
            let writes = now.1 != before.1 || (disk.busy && disk.writing);
            let reads = now.0 != before.0 || (disk.busy && !disk.writing);
            self.lamps |= u32::from(reads) << disk.slot | u32::from(writes) << (disk.slot + 4);
        }
    }

    fn render(&mut self) {
        let vdp = self.vdp.borrow();
        let framebuffer = vdp.framebuffer();
        let (width, height) = framebuffer.dimensions();
        self.size = (width, height);
        self.rgba.clear();
        match framebuffer.pixels() {
            Some(pixels) => self.rgba.extend(pixels.iter().flat_map(|&[r, g, b]| [r, g, b, 0xff])),
            None => self.rgba.extend([0, 0, 0, 0xff].repeat(width * height)),
        }
    }

    /// Mix `frames` samples at the 48 kHz SGU rate as interleaved floats.
    fn render_audio(&mut self, frames: usize, out: &mut Vec<f32>) {
        let mut left = vec![0i16; frames];
        let mut right = vec![0i16; frames];
        for sgu in &self.sound.sgus {
            sgu.borrow_mut().clock_mixed_into(&mut left, &mut right);
        }
        if let Some(si22) = &self.sound.si22 {
            si22.borrow_mut().clock_mixed_into(&mut left, &mut right);
        }
        out.clear();
        out.extend(left.iter().zip(&right).flat_map(|(&l, &r)| [l, r].map(|s| f32::from(s) / 32768.0)));
    }
}

#[derive(Default)]
struct State {
    config: Config,
    machine: Option<Machine>,
    /// Backs the pointers returned to the page.
    text: Vec<u8>,
    audio: Vec<f32>,
    image: (usize, usize, Vec<u8>),
}

thread_local! {
    static STATE: RefCell<State> = RefCell::default();
}

fn with_state<R>(f: impl FnOnce(&mut State) -> R) -> R {
    STATE.with_borrow_mut(f)
}

fn with_machine<R: Default>(f: impl FnOnce(&mut Machine) -> R) -> R {
    with_state(|state| state.machine.as_mut().map(f).unwrap_or_default())
}

unsafe fn bytes<'a>(ptr: *const u8, len: usize) -> &'a [u8] {
    if len == 0 { &[] } else { unsafe { std::slice::from_raw_parts(ptr, len) } }
}

/// Reserve `len` bytes for the page to fill.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_alloc(len: usize) -> *mut u8 {
    Box::into_raw(vec![0u8; len].into_boxed_slice()).cast()
}

/// Release a buffer from [`cpt32_alloc`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_free(ptr: *mut u8, len: usize) {
    drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(ptr, len)) });
}

/// Address and length of the last text: an error or a `cpt32_query` answer.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_text_ptr() -> *const u8 {
    with_state(|state| state.text.as_ptr())
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_text_len() -> usize {
    with_state(|state| state.text.len())
}

/// Machine options for the next power on: 0 CPU kind (0 pipeline, 1 scalar,
/// 2 cached, 3 cached-relaxed, 4 jit-relaxed), 1 RAM MiB, 2 clock MHz,
/// 3 VPU on the GPU, 4 GPU timing, 5 RTC on the host's clock. Returns 0 for an unknown value.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_option(option: u32, value: u32) -> u32 {
    with_state(|State { config, machine, .. }| {
        match option {
            0 => {
                let kinds = [
                    CpuKind::Pipelined,
                    CpuKind::Scalar,
                    CpuKind::Cached,
                    CpuKind::CachedRelaxed,
                    CpuKind::JitRelaxed,
                ];
                let Some(&kind) = kinds.get(value as usize) else { return 0 };
                config.cpu = kind;
            }
            1 if (1..=64).contains(&value) => config.ram_mib = value,
            2 if (1..=1000).contains(&value) => config.clock_mhz = value,
            3 => {
                config.gpu = value != 0;
                if let Some(machine) = machine {
                    machine.vdp.borrow().set_vpu_gpu(config.gpu);
                }
            }
            4 => config.gpu_timing = value != 0,
            5 => config.realtime = value != 0,
            _ => return 0,
        }
        1
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_set_bios(ptr: *const u8, len: usize) {
    let image = unsafe { bytes(ptr, len) }.to_vec();
    with_state(|state| state.config.bios = image);
}

/// The program put into RAM at power on. A BIOS, if set, runs instead.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_set_program(ptr: *const u8, len: usize) {
    let image = unsafe { bytes(ptr, len) }.to_vec();
    with_state(|state| state.config.program = image);
}

/// Put the page's disk `slot` into the drive, now and at every power on.
/// `kind`: 0 floppy, 1 hard disk. Returns 0 for a bad slot or size.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_insert_disk(slot: usize, kind: u32, bytes: f64, read_only: u32) -> u32 {
    let kind = if kind == 0 { DriveType::Fdd } else { DriveType::Hdd };
    let disk = Disk { kind, bytes: bytes as u64, read_only: read_only != 0 };
    let (true, Some(drive)) = (slot < DRIVES, disk.drive(slot)) else {
        return 0;
    };
    with_state(|state| {
        state.config.disks[slot] = Some(disk);
        if let Some(machine) = &state.machine {
            machine.idc.borrow_mut().set_drive(slot, Some(drive));
        }
    });
    1
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_eject_disk(slot: usize) {
    if slot < DRIVES {
        with_state(|state| {
            state.config.disks[slot] = None;
            if let Some(machine) = &state.machine {
                machine.idc.borrow_mut().set_drive(slot, None);
            }
        });
    }
}

/// Build the machine and start it. Returns 0 on failure, with the reason in
/// the text buffer.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_power_on() -> u32 {
    with_state(|state| {
        // The old machine goes first: two would double the memory.
        state.machine = None;
        match Machine::new(&state.config) {
            Ok(machine) => {
                state.machine = Some(machine);
                1
            }
            Err(error) => {
                state.text = error.into_bytes();
                0
            }
        }
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_power_off() {
    with_state(|state| state.machine = None);
}

/// Run a frame (see `Machine::run_frame`). Returns 1 if a breakpoint stopped
/// it early.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_run_frame(budget_ms: f64) -> u32 {
    with_machine(|machine| u32::from(machine.run_frame(budget_ms).is_some()))
}

/// Execute `count` instructions.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_step(count: u32) {
    with_machine(|machine| {
        for _ in 0..count {
            machine.cpu.step_once();
        }
        machine.update_lamps();
    });
}

/// Compose the picture. Returns its RGBA8 pixels.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_render() -> *const u8 {
    with_state(|state| match &mut state.machine {
        Some(machine) => {
            machine.render();
            machine.rgba.as_ptr()
        }
        None => std::ptr::null(),
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_width() -> usize {
    with_machine(|machine| machine.size.0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_height() -> usize {
    with_machine(|machine| machine.size.1)
}

/// Drives accessed since the last call: bits 0-3 read, bits 4-7 written.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_take_lamps() -> u32 {
    with_machine(|machine| std::mem::take(&mut machine.lamps))
}

/// `frames` stereo samples at 48 kHz as interleaved binary32.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_audio(frames: usize) -> *const f32 {
    with_state(|state| {
        if let Some(machine) = &mut state.machine {
            machine.render_audio(frames, &mut state.audio);
        } else {
            state.audio.clear();
            state.audio.resize(frames * 2, 0.0);
        }
        state.audio.as_ptr()
    })
}

/// A HID keyboard usage (page 0x07) was pressed or released.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_key(usage: u32, down: u32) {
    with_machine(|machine| {
        machine.input.send(HostInputEvent::Key { usage: usage as u8, down: down != 0 });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_position(x: u32, y: u32) {
    let clamp = |v: u32| v.min(u32::from(u16::MAX)) as u16;
    with_machine(|machine| {
        machine.input.send(HostInputEvent::MousePosition { x: clamp(x), y: clamp(y) });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_button(button: u32, down: u32) {
    with_machine(|machine| {
        machine.input.send(HostInputEvent::MouseButton { button: button as u8, down: down != 0 });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_wheel(vertical: i32, horizontal: i32) {
    let clamp = |v: i32| v.clamp(i32::from(i16::MIN), i32::from(i16::MAX)) as i16;
    with_machine(|machine| {
        machine.input.send(HostInputEvent::MouseWheel {
            vertical: clamp(vertical),
            horizontal: clamp(horizontal),
        });
    });
}

/// Bytes for the guest's serial port.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_uart_send(ptr: *const u8, len: usize) {
    let data = unsafe { bytes(ptr, len) };
    with_machine(|machine| machine.uart.receive(data));
}

/// Put what the guest sent since the last call into the text buffer and
/// return its length.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_uart_take() -> usize {
    with_state(|state| {
        state.text = state.machine.as_ref().map(|m| m.uart.take_captured()).unwrap_or_default();
        state.text.len()
    })
}

/// Replace the breakpoints with `count` addresses at `ptr`. Returns 0 if the
/// selected CPU has none (the pipeline).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_set_breakpoints(ptr: *const u8, count: usize) -> u32 {
    let addresses = unsafe { bytes(ptr, count * 4) }
        .chunks_exact(4)
        .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
        .collect();
    with_state(|state| {
        state.config.breakpoints = addresses;
        state.machine.as_mut().is_none_or(|m| m.cpu.set_breakpoints(&state.config.breakpoints)) as u32
    })
}

/// Debugger writes: 0 memory byte, 1 memory word, 2 register, 3 PC.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_poke(kind: u32, address: u32, value: u32) {
    with_machine(|machine| match kind {
        0 => machine.cpu.write_mem_u8(address, value as u8),
        1 => machine.cpu.write_mem_u32_be(address, value),
        2 => drop(machine.cpu.write_reg(address as usize & 31, value)),
        3 => machine.cpu.set_pc(value),
        _ => {}
    });
}

/// Answer a debugger question (`debug::query`) as JSON in the text buffer.
/// Returns its length.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_query(what: u32, a: u32, b: u32) -> usize {
    with_state(|state| {
        state.text = match &mut state.machine {
            Some(machine) => debug::query(machine, what, a, b).into_bytes(),
            None => b"null".to_vec(),
        };
        state.text.len()
    })
}

/// Copy a picture for the debugger (`debug::image`). Returns its RGBA8
/// pixels, or null; the size is in `cpt32_image_width` and `_height`.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_image(what: u32, id: u32) -> *const u8 {
    with_state(|state| {
        let image = state.machine.as_ref().and_then(|machine| debug::image(machine, what, id));
        let Some(image) = image else { return std::ptr::null() };
        state.image = (image.width, image.height, image.rgba);
        state.image.2.as_ptr()
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_image_width() -> usize {
    with_state(|state| state.image.0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_image_height() -> usize {
    with_state(|state| state.image.1)
}
