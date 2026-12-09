//! Browser frontend for the CPT32 emulator.
//!
//! The crate is a plain `cdylib` with a C ABI: no wasm-bindgen, so the page
//! instantiates the module directly and talks to linear memory. One emulator
//! instance lives in a thread-local (wasm is single-threaded).
//!
//! Frame loop from JS: `cpt32_init` -> `cpt32_load` -> per rAF `cpt32_run_frame`
//! then read `cpt32_framebuffer` / `cpt32_width` / `cpt32_height` (RGBA8).

use std::cell::RefCell;
use std::rc::Rc;

use cpt32::bus::{Bus, connect_bmc_dmac};
use cpt32::cpu_select::{AnyCpu, CpuKind};
use cpt32::devices::pec::pec::{HostInputEvent, PeCInputHandle, connect_pec_input_sync};
use cpt32::devices::pec::rng::connect_rng;
use cpt32::devices::ram::{DEFAULT_RAM_SIZE, connect_ram_with_size};
use cpt32::devices::sgu::sgu::connect_sgu;
use cpt32::devices::vdp::vdp::{
    DEFAULT_VDP_VRAM_SIZE, Vdp, connect_vdp_with_vram_size,
};

/// VDP framebuffer bound (320x240, or 640x480 with HD/SGC/VPU modes).
const MAX_WIDTH: usize = 640;
const MAX_HEIGHT: usize = 480;
const MAX_RGBA: usize = MAX_WIDTH * MAX_HEIGHT * 4;

const PCG_FONT: &[u8] = include_bytes!("../../assets/UNSCII.F08");

struct Emulator {
    cpu: AnyCpu,
    vdp: Rc<RefCell<Vdp>>,
    input: PeCInputHandle,
    /// Stable RGBA8 buffer: `cpt32_framebuffer` hands out this pointer once.
    rgba: Vec<u8>,
    width: u32,
    height: u32,
    frame: u64,
    cycles_per_frame: usize,
}

impl Emulator {
    fn new() -> Result<Self, String> {
        let mut bus = Bus::new();
        let input = connect_pec_input_sync(&mut bus);
        connect_rng(&mut bus);
        connect_ram_with_size(&mut bus, DEFAULT_RAM_SIZE);
        connect_bmc_dmac(&mut bus);
        // Map the SGU MMIO even though the web build has no audio output yet:
        // unmapped guest stores latch a bus error.
        let _sound = connect_sgu(&mut bus);
        let vdp = connect_vdp_with_vram_size(&mut bus, DEFAULT_VDP_VRAM_SIZE);
        vdp.borrow()
            .load_pcg_font_bytes(PCG_FONT)
            .map_err(|error| format!("PCG font: {error}"))?;
        let cpu = AnyCpu::new(CpuKind::Pipelined, bus);
        let cycles_per_frame = cpu.cycles_per_frame();
        Ok(Self {
            cpu,
            vdp,
            input,
            rgba: vec![0; MAX_RGBA],
            width: 0,
            height: 0,
            frame: 0,
            cycles_per_frame,
        })
    }

    fn load(&mut self, image: &[u8]) -> Result<(), String> {
        if image.is_empty() {
            return Err("empty program image".into());
        }
        if cpt32::wax::is_wax(image) {
            let parsed = cpt32::wax::parse(image).map_err(|error| error.to_string())?;
            if parsed.is_lib {
                return Err(".wal libraries are not runnable".into());
            }
            cpt32::wax::reject_protected_direct_load(&parsed)?;
            for block in &parsed.blocks {
                self.cpu.load_program(block.load_address, block.data);
            }
            self.cpu.set_pc(parsed.entry);
        } else {
            self.cpu.load_program(0, image);
        }
        Ok(())
    }

    fn run_frame(&mut self) {
        self.vdp.borrow_mut().tick();
        self.cpu.set_irq_source(0, true);
        self.cpu.set_irq_source(0, false);
        self.cpu.run(self.cycles_per_frame);
        self.render();
        self.frame += 1;
    }

    fn render(&mut self) {
        let Self {
            vdp,
            rgba,
            width,
            height,
            ..
        } = self;
        let vdp = vdp.borrow();
        let framebuffer = vdp.framebuffer();
        let (w, h) = framebuffer.dimensions();
        *width = w as u32;
        *height = h as u32;
        for y in 0..h {
            for x in 0..w {
                let (r, g, b) = framebuffer.get_pixel(x, y);
                let index = (y * w + x) * 4;
                rgba[index] = r;
                rgba[index + 1] = g;
                rgba[index + 2] = b;
                rgba[index + 3] = 0xFF;
            }
        }
    }
}

thread_local! {
    static EMULATOR: RefCell<Option<Emulator>> = const { RefCell::new(None) };
    static LAST_ERROR: RefCell<String> = const { RefCell::new(String::new()) };
}

fn set_error(message: impl Into<String>) {
    LAST_ERROR.with(|slot| *slot.borrow_mut() = message.into());
}

fn with_emulator<R>(f: impl FnOnce(&mut Emulator) -> R) -> Option<R> {
    EMULATOR.with(|slot| slot.borrow_mut().as_mut().map(f))
}

/// Reserve `len` bytes in linear memory; the page copies a program there.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_alloc(len: u32) -> *mut u8 {
    let mut bytes = vec![0u8; len as usize];
    let ptr = bytes.as_mut_ptr();
    std::mem::forget(bytes);
    ptr
}

/// Release a buffer from [`cpt32_alloc`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_free(ptr: *mut u8, len: u32) {
    if !ptr.is_null() && len != 0 {
        drop(unsafe { Vec::from_raw_parts(ptr, len as usize, len as usize) });
    }
}

/// Create (or replace) the machine. Returns 1 on success.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_init() -> i32 {
    match Emulator::new() {
        Ok(emulator) => {
            EMULATOR.with(|slot| *slot.borrow_mut() = Some(emulator));
            1
        }
        Err(error) => {
            set_error(error);
            0
        }
    }
}

/// Load a raw `.bin` or a WAX v2 image. Returns 0 on success.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn cpt32_load(ptr: *const u8, len: u32) -> i32 {
    if ptr.is_null() {
        set_error("null program pointer");
        return 1;
    }
    let image = unsafe { std::slice::from_raw_parts(ptr, len as usize) };
    let loaded = with_emulator(|emulator| emulator.load(image));
    match loaded {
        Some(Ok(())) => 0,
        Some(Err(error)) => {
            set_error(error);
            1
        }
        None => {
            set_error("emulator is not initialized");
            1
        }
    }
}

/// Advance one video frame (VDP tick, VSYNC/IRQ0 pulse, CPU budget, render).
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_run_frame() {
    let _ = with_emulator(Emulator::run_frame);
}

/// RGBA8 pixels of the last rendered frame, valid until the next call.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_framebuffer() -> *const u8 {
    with_emulator(|emulator| emulator.rgba.as_ptr()).unwrap_or(std::ptr::null())
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_width() -> u32 {
    with_emulator(|emulator| emulator.width).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_height() -> u32 {
    with_emulator(|emulator| emulator.height).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_frame_count() -> u32 {
    with_emulator(|emulator| emulator.frame.min(u64::from(u32::MAX)) as u32).unwrap_or(0)
}

/// Deliver a HID keyboard usage (page 0x07) press or release.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_key(usage: u32, down: u32) {
    let _ = with_emulator(|emulator| {
        emulator.input.send(HostInputEvent::Key {
            usage: usage as u8,
            down: down != 0,
        });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_position(x: u32, y: u32) {
    let _ = with_emulator(|emulator| {
        emulator.input.send(HostInputEvent::MousePosition {
            x: x.min(u32::from(u16::MAX)) as u16,
            y: y.min(u32::from(u16::MAX)) as u16,
        });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_button(button: u32, down: u32) {
    let _ = with_emulator(|emulator| {
        emulator.input.send(HostInputEvent::MouseButton {
            button: button as u8,
            down: down != 0,
        });
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_mouse_wheel(vertical: i32, horizontal: i32) {
    let _ = with_emulator(|emulator| {
        emulator.input.send(HostInputEvent::MouseWheel {
            vertical: vertical.clamp(-32768, 32767) as i16,
            horizontal: horizontal.clamp(-32768, 32767) as i16,
        });
    });
}

/// Debugger read of CPU memory (PCG text plane, registers, ...).
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_peek_u8(address: u32) -> u32 {
    with_emulator(|emulator| u32::from(emulator.cpu.read_mem_u8(address))).unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_pc() -> u32 {
    with_emulator(|emulator| emulator.cpu.pc()).unwrap_or(0)
}

/// Last error message from `cpt32_init` / `cpt32_load`.
#[unsafe(no_mangle)]
pub extern "C" fn cpt32_error_ptr() -> *const u8 {
    LAST_ERROR.with(|slot| slot.borrow().as_ptr())
}

#[unsafe(no_mangle)]
pub extern "C" fn cpt32_error_len() -> u32 {
    LAST_ERROR.with(|slot| slot.borrow().len() as u32)
}
