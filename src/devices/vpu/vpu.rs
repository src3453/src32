//! FIFO command interpreter for the VPU (doc/spec_VPU.md). The color (RGBA8888,
//! RGB555-quantized) and depth (binary32) targets live in VRAM at the addresses
//! set by `SET_TARGET` (§5). Every triangle, v1 or v2, goes through the v2
//! pipeline in `pipeline.rs` (§11): v1 draw commands are a built-in vertex stage
//! (the fixed T&L below) followed by built-in fragment programs.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;
use std::sync::{Arc, OnceLock};

use crate::devices::gpu_timing::{
    CommandTimer, PixelShader, vpu_command_cycles, vpu_geometry_cycles, vpu_raster_cycles, vpu_v2_draw_cycles,
};
use crate::devices::vpu::fmath;
use crate::devices::vpu::pipeline::{
    self, Blend, BlendEquation, ClipVertex, Coverage, DrawState, RasterStats, RopState,
};
use crate::devices::vpu::shader::{
    self, ATTRIBUTES, Bank, CONSTANTS, LANES, Machine, Op, Program, SAMPLERS, Stage, VARYINGS,
};
use crate::devices::vpu::texture::{SamplerMode, Texture};
use crate::devices::vpu::vram_sync;
use crate::devices::vpu::wgsl;

pub(crate) const VPU_MMIO_BASE: u32 = 0x80030000;
pub(crate) const VPU_MMIO_SIZE: u32 = 0x10000;
pub const VPU_WIDTH: usize = 320;
pub const VPU_HEIGHT: usize = 240;
pub const VPU_HD_WIDTH: usize = 640;
pub const VPU_HD_HEIGHT: usize = 480;
/// Reset-time targets as VRAM byte offsets (spec_VPU §5), valid for both resolutions.
pub const VPU_DEFAULT_COLOR_BASE: u32 = 0x40_0000;
pub const VPU_DEFAULT_Z_BASE: u32 = 0x52_C000;
/// CAPS (spec_VPU §7): shaders, blending, FP16, filtering and mipmaps, cube
/// maps, VRAM textures with RGBA8888, RGB888 output, the H flag and VS FP16,
/// packed FP16, 8-bit colour arithmetic, RGBA16F/RGBA32F textures, and VSIv2.
pub const VPU_CAPS: u32 = 0x1fff;
/// LIMITS: VS instructions / 4, FS instructions / 4, constants / 8, samplers.
pub const VPU_LIMITS: u32 = ((shader::VS_MAX_INSTRUCTIONS as u32 / 4) << 24)
    | ((shader::FS_MAX_INSTRUCTIONS as u32 / 4) << 16)
    | ((CONSTANTS as u32 / 8) << 8)
    | SAMPLERS as u32;
const FAR_DEPTH: f32 = 1.0;
const FIFO_CAPACITY: usize = 4096;
/// Largest payload (a 1024x1024 v1 TEXTURE_UPLOAD).
const MAX_COMMAND_WORDS: usize = 3 + 1024 * 1024 / 2;
const MAX_DRAW_VERTICES: u32 = 65536;
const MAX_DRAW_INDICES: u32 = 1 << 20;
const NO_ID: u32 = 0xffff_ffff;

const COMMAND_ERROR: u32 = 1 << 3;
const TARGET_ERROR: u32 = 1 << 4;

#[derive(Clone, Copy)]
struct Light {
    enabled: bool,
    ambient: [f32; 3],
    diffuse: [f32; 3],
    specular: [f32; 3],
    emission: [f32; 3],
    position: [f32; 3],
}

impl Light {
    const DISABLED: Self = Self {
        enabled: false,
        ambient: [0.0; 3],
        diffuse: [0.0; 3],
        specular: [0.0; 3],
        emission: [0.0; 3],
        position: [0.0; 3],
    };
}

/// One attribute of `SET_ATTR_LAYOUT`.
#[derive(Clone, Copy, Debug)]
struct Attribute {
    slot: usize,
    kind: u32,
    components: usize,
    offset: usize,
}

#[derive(Clone, Debug)]
struct AttrLayout {
    stride: usize,
    attributes: Vec<Attribute>,
}

/// v1 vertex before clipping: clip position, colour and UV.
#[derive(Clone, Copy)]
struct V1Vertex {
    position: [f32; 4],
    view_position: [f32; 3],
    normal: [f32; 3],
    color: [f32; 4],
    uv: [f32; 2],
}

impl V1Vertex {
    const ZERO: Self = Self { position: [0.0; 4], view_position: [0.0; 3], normal: [0.0; 3], color: [0.0; 4], uv: [0.0; 2] };

    fn clip(&self) -> ClipVertex {
        let mut varyings = [[0.0; 4]; VARYINGS];
        varyings[0] = self.color;
        varyings[1] = [self.uv[0], self.uv[1], 0.0, 1.0];
        ClipVertex { position: self.position, varyings }
    }
}

mod debug;
pub use debug::{STATUS_ERROR_BITS, VpuSnapshot, opcode_name};

pub struct Vpu {
    vram: Rc<RefCell<Vec<u8>>>,
    /// Executed commands for the debug GUI; `None` unless capture is on.
    log: Option<crate::devices::debug::CommandLog>,
    matrices: [[f32; 16]; 3],
    shading_mode: u32,
    lighting_enabled: bool,
    lights: [Light; 8],
    textures: HashMap<u32, Texture>,
    models: HashMap<u32, Arc<[u32]>>,
    rop: RopState,
    shaders: HashMap<u32, Arc<Program>>,
    vs_id: u32,
    fs_id: u32,
    constants: [Box<[[f32; 4]; CONSTANTS]>; 2],
    layout: Option<AttrLayout>,
    /// Texture ID and mode per sampler unit.
    samplers: [(u32, SamplerMode); SAMPLERS],
    pub(crate) fifo: Vec<u32>,
    pub(crate) command: Vec<u32>,
    pub(crate) expected: Option<usize>,
    pub(crate) status: u32,
    pub(crate) write_latch: u32,
    pub(crate) write_mask: u8,
    pub(crate) output_gp: u8,
    hi_res: bool,
    target: Target,
    /// DISPLAY_BASE: VRAM offset the VDP scans out. Always a valid surface.
    display_base: u32,
    display_latch: u32,
    /// RTL cycle accounting (`gpu_timing: rtl`); `None` runs commands in zero time.
    timer: Option<CommandTimer>,
    /// Cycles the current command has been charged so far (geometry and rasterizer).
    work_cycles: u64,
    /// Approximate GPU path for v2 draws (`doc/plan_VPU_wgsl_recompiler.md`).
    gpu: bool,
    /// The last draw ran on the GPU. A guest that draws with v1 commands only
    /// should not have its clears sent there.
    #[cfg_attr(not(target_arch = "wasm32"), allow(dead_code))]
    gpu_drew: bool,
}

fn gpu_requested() -> bool {
    std::env::var_os("CPT32_VPU_GPU").is_some_and(|value| value != "0" && value != "off")
}

/// `vpu.gpu` in config.yaml: enables the approximate WGSL path for v2 draws.
/// `None` when the key is absent, so the environment default applies.
pub fn gpu_from_config(path: &std::path::Path) -> Result<Option<bool>, String> {
    let contents = match std::fs::read_to_string(path) {
        Ok(contents) => contents,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(format!("{}: {error}", path.display())),
    };
    gpu_from_yaml(&contents)
}

pub fn gpu_from_yaml(contents: &str) -> Result<Option<bool>, String> {
    if contents.trim().is_empty() {
        return Ok(None);
    }
    let root: yaml_serde::Value =
        yaml_serde::from_str(contents).map_err(|error| format!("invalid YAML: {error}"))?;
    let Some(vpu) = root.get("vpu") else {
        return Ok(None);
    };
    match vpu.get("gpu") {
        None | Some(yaml_serde::Value::Null) => Ok(None),
        Some(yaml_serde::Value::Bool(value)) => Ok(Some(*value)),
        Some(yaml_serde::Value::String(text)) => match text.as_str() {
            "gpu" | "wgsl" | "on" => Ok(Some(true)),
            "cpu" | "off" => Ok(Some(false)),
            _ => Err(format!("`vpu.gpu` must be true or false (got `{text}`)")),
        },
        Some(_) => Err("`vpu.gpu` must be true or false".into()),
    }
}

/// Color and depth targets, validated to lie inside VRAM without overlapping.
#[derive(Clone, Copy, Debug)]
pub struct Target {
    pub color_base: u32,
    pub z_base: u32,
    pub width: u32,
    pub height: u32,
    pub color_stride: u32,
    pub z_stride: u32,
}

impl Target {
    fn default_for(hi_res: bool) -> Self {
        let (width, height) = if hi_res {
            (VPU_HD_WIDTH as u32, VPU_HD_HEIGHT as u32)
        } else {
            (VPU_WIDTH as u32, VPU_HEIGHT as u32)
        };
        Self {
            color_base: VPU_DEFAULT_COLOR_BASE,
            z_base: VPU_DEFAULT_Z_BASE,
            width,
            height,
            color_stride: width * 4,
            z_stride: width * 4,
        }
    }

    fn size(&self) -> (usize, usize) {
        (self.width as usize, self.height as usize)
    }

    pub(crate) fn color_offset(&self, x: usize, y: usize) -> usize {
        self.color_base as usize + y * self.color_stride as usize + x * 4
    }

    fn z_offset(&self, x: usize, y: usize) -> usize {
        self.z_base as usize + y * self.z_stride as usize + x * 4
    }

    fn write_pixel(&self, vram: &mut [u8], x: usize, y: usize, rgba: [u8; 4], color888: bool) {
        let index = self.color_offset(x, y);
        let rgb = if color888 { [rgba[0], rgba[1], rgba[2]] } else { rgb555_dither(rgba[..3].try_into().unwrap(), x, y) };
        vram[index..index + 3].copy_from_slice(&rgb);
        vram[index + 3] = rgba[3];
    }

    pub(crate) fn depth_bits(&self, vram: &[u8], x: usize, y: usize) -> u32 {
        let index = self.z_offset(x, y);
        u32::from_be_bytes(vram[index..index + 4].try_into().unwrap())
    }

    pub(crate) fn set_depth_bits(&self, vram: &mut [u8], x: usize, y: usize, bits: u32) {
        let index = self.z_offset(x, y);
        vram[index..index + 4].copy_from_slice(&bits.to_be_bytes());
    }

    /// `vram_sync::before_write` for both planes.
    fn before_write(&self, vram: &mut [u8]) {
        let len = |stride: u32| ((self.height - 1) * stride + self.width * 4) as usize;
        vram_sync::before_write(vram, self.color_base as usize, len(self.color_stride));
        vram_sync::before_write(vram, self.z_base as usize, len(self.z_stride));
    }

    /// Fills every row of the color target with transparent black and every row
    /// of the Z target with the far depth. Stride padding is not touched.
    fn initialize(&self, vram: &mut [u8]) {
        self.before_write(vram);
        let (width, height) = self.size();
        for y in 0..height {
            let color = self.color_offset(0, y);
            vram[color..color + width * 4].fill(0);
            for x in 0..width {
                self.set_depth_bits(vram, x, y, FAR_DEPTH.to_bits());
            }
        }
    }
}

/// Built-in fragment programs of the v1 draw commands (spec §11.10).
struct BuiltinPrograms {
    /// `MOV o0, v1`
    color: Program,
    /// `TEX o0, v2, s0`
    texture: Program,
    /// `TEX r0, v2, s0; MUL o0, r0, v1`
    modulate: Program,
}

fn builtins() -> &'static BuiltinPrograms {
    static PROGRAMS: OnceLock<BuiltinPrograms> = OnceLock::new();
    PROGRAMS.get_or_init(|| {
        let o0 = (Bank::Output, 0, 0xf);
        let v = |i| shader::src(Bank::Input, i);
        let fs = |code: &[[u32; 4]]| {
            shader::decode(1, &code.iter().flatten().copied().collect::<Vec<_>>()).expect("built-in FS")
        };
        BuiltinPrograms {
            color: fs(&[shader::encode(Op::Mov, o0, false, 0, &[v(1)])]),
            texture: fs(&[shader::encode(Op::Tex, o0, false, 0, &[v(2)])]),
            modulate: fs(&[
                shader::encode(Op::Tex, (Bank::Temp, 0, 0xf), false, 0, &[v(2)]),
                shader::encode(Op::Mul, o0, false, 0, &[shader::src(Bank::Temp, 0), v(1)]),
            ]),
        }
    })
}

fn zero_constants() -> &'static [[f32; 4]; CONSTANTS] {
    static ZERO: [[f32; 4]; CONSTANTS] = [[0.0; 4]; CONSTANTS];
    &ZERO
}

impl Vpu {
    /// `vram` is the VDP's VRAM, which must hold the default targets (8 MiB or more).
    pub fn new(vram: Rc<RefCell<Vec<u8>>>) -> Self {
        #[cfg(target_arch = "wasm32")]
        wgsl::engine::reset();
        let target = Target::default_for(false);
        target.initialize(&mut vram.borrow_mut());
        Self {
            vram,
            matrices: [identity_matrix(); 3],
            shading_mode: 0,
            lighting_enabled: false,
            lights: [Light::DISABLED; 8],
            textures: HashMap::new(),
            models: HashMap::new(),
            rop: RopState::RESET,
            shaders: HashMap::new(),
            vs_id: NO_ID,
            fs_id: NO_ID,
            constants: [Box::new([[0.0; 4]; CONSTANTS]), Box::new([[0.0; 4]; CONSTANTS])],
            layout: None,
            samplers: [(NO_ID, SamplerMode::NEAREST_CLAMP); SAMPLERS],
            log: None,
            fifo: Vec::new(),
            command: Vec::new(),
            expected: None,
            status: 0,
            write_latch: 0,
            write_mask: 0,
            output_gp: 7,
            hi_res: false,
            target,
            display_base: VPU_DEFAULT_COLOR_BASE,
            display_latch: VPU_DEFAULT_COLOR_BASE,
            timer: None,
            work_cycles: 0,
            gpu: gpu_requested(),
            gpu_drew: false,
        }
    }

    /// Selects the approximate WGSL path for v2 draws. It falls back to the
    /// reference pipeline whenever no GPU device or no compiled program works.
    pub fn set_gpu(&mut self, enabled: bool) {
        self.gpu = enabled;
    }

    pub fn gpu_enabled(&self) -> bool {
        self.gpu
    }

    /// Charge every command the cycles the RTL needs, on the bus clock.
    pub fn enable_timing(&mut self, clock: std::rc::Rc<std::cell::Cell<u64>>) {
        self.timer = Some(CommandTimer::new(clock));
    }

    /// Estimated cycles of the last triangle command (spec_gpu_timing.md), also without `enable_timing`.
    pub fn last_draw_cycles(&self) -> u64 {
        self.work_cycles
    }

    pub(crate) fn timing_enabled(&self) -> bool {
        self.timer.is_some()
    }

    /// STATUS as the guest reads it: BUSY also covers a command that is still running.
    pub(crate) fn status_now(&self) -> u32 {
        self.status | u32::from(self.timer.as_ref().is_some_and(|t| t.is_busy()))
    }

    /// FIFO words visible to the guest: the partial command plus the commands that have not started.
    pub(crate) fn fifo_depth(&self) -> u32 {
        self.fifo.len() as u32 + self.timer.as_ref().map_or(0, |t| t.queued_words())
    }

    /// Forget the command in flight (FIFO reset).
    pub(crate) fn reset_timing(&mut self) {
        if let Some(timer) = &self.timer {
            timer.reset();
        }
    }

    /// SOFT_RESET also restores the drawing state (spec §8, §11.11). Uploaded
    /// textures, models and shader programs stay.
    pub(crate) fn reset_state(&mut self) {
        self.matrices = [identity_matrix(); 3];
        self.shading_mode = 0;
        self.lighting_enabled = false;
        self.lights = [Light::DISABLED; 8];
        self.rop = RopState::RESET;
        self.vs_id = NO_ID;
        self.fs_id = NO_ID;
        self.constants = [Box::new([[0.0; 4]; CONSTANTS]), Box::new([[0.0; 4]; CONSTANTS])];
        self.layout = None;
        self.samplers = [(NO_ID, SamplerMode::NEAREST_CLAMP); SAMPLERS];
    }

    pub fn width(&self) -> usize {
        if self.hi_res { VPU_HD_WIDTH } else { VPU_WIDTH }
    }

    pub fn height(&self) -> usize {
        if self.hi_res { VPU_HD_HEIGHT } else { VPU_HEIGHT }
    }

    pub fn resolution(&self) -> (usize, usize) {
        (self.width(), self.height())
    }

    pub fn high_resolution(&self) -> bool {
        self.hi_res
    }

    /// A resolution change cannot remap the existing targets, so it restores the
    /// default targets for the new resolution and initializes them.
    pub(crate) fn set_high_resolution(&mut self, hi_res: bool) {
        if self.hi_res == hi_res {
            return;
        }
        self.hi_res = hi_res;
        self.reset_target();
    }

    /// SOFT_RESET: back to 320x240 with the default targets initialized. The
    /// rest of VRAM is left alone (spec_VPU §8).
    pub(crate) fn reset_display(&mut self) {
        self.hi_res = false;
        self.reset_target();
    }

    fn reset_target(&mut self) {
        self.target = Target::default_for(self.hi_res);
        self.display_base = VPU_DEFAULT_COLOR_BASE;
        self.display_latch = VPU_DEFAULT_COLOR_BASE;
        // SOFT_RESET and a RESOLUTION change return to RGB555 (spec §2.1).
        self.rop.color888 = false;
        self.target.initialize(&mut self.vram.borrow_mut());
    }

    /// VRAM offset and length of the surface that `pixel` reads.
    pub(crate) fn display_range(&self) -> (usize, usize) {
        (self.display_base as usize, self.width() * self.height() * 4)
    }

    /// Nothing on the scanned-out surface is visible.
    pub(crate) fn display_is_transparent(&self) -> bool {
        let (base, bytes) = self.display_range();
        let vram = self.vram.borrow();
        vram[base..base + bytes].chunks_exact(4).all(|pixel| pixel[3] == 0)
    }

    pub(crate) fn display_base(&self) -> u32 {
        self.display_base
    }

    /// One byte lane of a DISPLAY_BASE store (0 = most significant). The low
    /// lane commits the word; an unaligned or out-of-VRAM surface raises
    /// TARGET_ERROR and keeps the previous base.
    pub(crate) fn write_display_base(&mut self, lane: u32, value: u8) {
        let shift = (3 - lane) * 8;
        self.display_latch = (self.display_latch & !(0xff << shift)) | (u32::from(value) << shift);
        if lane != 3 {
            return;
        }
        let base = self.display_latch;
        let bytes = (self.width() * self.height() * 4) as u64;
        if base % 4 == 0 && u64::from(base) + bytes <= self.vram.borrow().len() as u64 {
            self.display_base = base;
        } else {
            self.status |= TARGET_ERROR;
            self.display_latch = self.display_base;
        }
    }

    /// The RGBA pixel the VDP composites: the `RESOLUTION`-sized surface at
    /// DISPLAY_BASE with a stride of width * 4.
    pub fn pixel(&self, x: usize, y: usize) -> (u8, u8, u8, u8) {
        if x >= self.width() || y >= self.height() {
            return (0, 0, 0, 0);
        }
        let i = self.display_base as usize + (y * self.width() + x) * 4;
        let vram = self.vram.borrow();
        (vram[i], vram[i + 1], vram[i + 2], vram[i + 3])
    }

    pub(crate) fn push(&mut self, word: u32) {
        if self.fifo_depth() as usize >= FIFO_CAPACITY {
            self.status |= 1 << 5;
            return;
        }
        self.fifo.push(word);
        self.status |= 1;
        self.pump();
    }

    fn pump(&mut self) {
        while !self.fifo.is_empty() {
            let word = self.fifo.remove(0);
            if self.expected.is_none() {
                let opcode = (word >> 24) as u8;
                let count = (word & 0x00ff_ffff) as usize;
                if opcode == 0 {
                    self.status |= 1 << 2;
                    continue;
                }
                if count > MAX_COMMAND_WORDS {
                    self.status |= COMMAND_ERROR;
                    continue;
                }
                self.command.clear();
                self.command.push(opcode as u32);
                self.expected = Some(count);
                if count == 0 {
                    self.execute();
                }
            } else {
                self.command.push(word);
                let left = self.expected.unwrap() - 1;
                self.expected = Some(left);
                if left == 0 {
                    self.execute();
                }
            }
        }
        self.status &= !1;
    }

    fn execute(&mut self) {
        let vram = Rc::clone(&self.vram);
        let mem: &mut [u8] = &mut vram.borrow_mut();
        let opcode = self.command[0] as u8;
        let p = std::mem::take(&mut self.command).split_off(1);
        self.work_cycles = 0;
        // Sticky error bits are cleared while logging so this command's own
        // errors are visible, then restored.
        let earlier_errors = self.log.as_ref().map(|_| {
            let errors = self.status & debug::STATUS_ERROR_BITS;
            self.status &= !debug::STATUS_ERROR_BITS;
            errors
        });
        // The v1 draws run on the CPU, over the targets and maybe a texture.
        if matches!(opcode, 0x12 | 0x14 | 0x16 | 0x18 | 0x19 | 0x1b) {
            self.gpu_drew = false;
            let len = mem.len();
            vram_sync::before_read(mem, 0, len);
            self.target.before_write(mem);
        }
        let ok = match opcode {
            0x01 if p.len() == 2 => self.set_state(p[0], p[1]),
            0x02 if p.len() == 17 && p[0] <= 2 => {
                let matrix: [f32; 16] = std::array::from_fn(|i| f32::from_bits(p[1 + i]));
                let finite = matrix.iter().all(|v| v.is_finite());
                if finite {
                    self.matrices[p[0] as usize] = matrix;
                }
                finite
            }
            // SET_TARGET: color base, Z base, width, height, color stride, Z stride.
            0x03 if p.len() == 6 => {
                self.set_target(&p, mem.len());
                true
            }
            0x04 if p.len() == 3 => {
                self.clear(mem, &p);
                p[0] & !3 == 0
            }
            0x12 if p.len() == 11 => {
                self.draw_flat_triangle(mem, &p);
                true
            }
            0x14 if p.len() == 12 => self.draw_tl_triangle(mem, &p, false),
            0x15 if p.len() == 17 && p[0] < 8 && p[1] <= 1 => self.set_light(&p),
            0x16 if p.len() == 21 => self.draw_tl_triangle(mem, &p, true),
            0x17 if p.len() >= 3 => self.upload_texture(&p),
            0x18 if p.len() == 20 => self.draw_textured_triangle(mem, &p, false),
            0x19 if p.len() == 29 => self.draw_textured_triangle(mem, &p, true),
            0x1a if p.len() >= 2 => self.upload_model(&p),
            0x1b if p.len() == 2 => self.draw_model(mem, &p),
            0x20 if p.len() >= 3 => self.upload_shader(&p),
            0x21 if p.len() == 2 => self.set_shader(p[0], p[1]),
            0x22 if p.len() >= 3 => self.set_constants(&p),
            0x23 if p.len() >= 2 => self.set_attr_layout(&p),
            0x24 if p.len() == 3 => self.set_sampler(&p, mem.len()),
            0x25 if p.len() == 5 => self.draw_v2(mem, &p),
            0x26 if p.len() == 6 => self.set_texture(&p, mem.len()),
            0x27 if p.len() == 4 => self.set_blend(&p),
            // NOP: consume the payload and do nothing.
            0x7f => true,
            _ => false,
        };
        if !ok {
            self.status |= COMMAND_ERROR;
        }
        if let Some(earlier_errors) = earlier_errors {
            let failed = self.status & debug::STATUS_ERROR_BITS != 0;
            self.status |= earlier_errors;
            if let Some(log) = &mut self.log {
                let mut words = vec![u32::from(opcode) << 24 | p.len() as u32];
                words.extend_from_slice(&p);
                log.push(opcode, &words, !failed);
            }
        }
        if let Some(timer) = &self.timer {
            let clear_pixels = if opcode == 0x04 && p.len() == 3 {
                let (w, h) = self.target.size();
                (w * h) as u64 * u64::from(p[0] & 3).count_ones() as u64
            } else {
                0
            };
            let words = p.len() + 1;
            let cycles = if self.work_cycles != 0 {
                self.work_cycles
            } else {
                vpu_command_cycles(opcode, words, clear_pixels)
            };
            timer.schedule(words as u32, cycles);
        }
        self.expected = None;
        self.command.clear();
    }

    /// SET_STATE (spec §6.3). An unknown ID or value is a command error.
    fn set_state(&mut self, id: u32, value: u32) -> bool {
        let flag = value <= 1;
        match id {
            0 if flag => self.shading_mode = value,
            1 if flag => self.lighting_enabled = value != 0,
            2 if flag => self.rop.cull_back = value != 0,
            3 if flag => self.rop.depth_test = value != 0,
            4 if value <= 6 => self.rop.depth_func = value,
            5 if flag => self.rop.depth_write = value != 0,
            6 if value <= 0xf => self.rop.write_mask = value as u8,
            7 if flag => self.rop.color888 = value != 0,
            _ => return false,
        }
        true
    }

    fn set_light(&mut self, p: &[u32]) -> bool {
        let v: Vec<f32> = p[2..].iter().map(|bits| f32::from_bits(*bits)).collect();
        if !v.iter().all(|value| value.is_finite()) {
            return false;
        }
        self.lights[p[0] as usize] = Light {
            enabled: p[1] != 0,
            ambient: [v[0], v[1], v[2]],
            diffuse: [v[3], v[4], v[5]],
            specular: [v[6], v[7], v[8]],
            emission: [v[9], v[10], v[11]],
            position: [v[12], v[13], v[14]],
        };
        true
    }

    fn clear(&mut self, mem: &mut [u8], p: &[u32]) {
        #[cfg(target_arch = "wasm32")]
        if self.gpu && self.gpu_drew {
            let color = (p[0] & 1 != 0).then(|| {
                let [r, g, b, a] = p[1].to_be_bytes();
                std::array::from_fn(|i| {
                    let rgb = [r, g, b];
                    let [r, g, b] = if self.rop.color888 { rgb } else { rgb555_dither(rgb, i % 4, i / 4) };
                    [r, g, b, a]
                })
            });
            let depth = (p[0] & 2 != 0).then_some(FAR_DEPTH);
            if wgsl::engine::clear_target(mem, &self.target, color, depth) {
                return;
            }
        }
        self.target.before_write(mem);
        let (width, height) = self.target.size();
        if p[0] & 1 != 0 {
            let rgba = p[1].to_be_bytes();
            for y in 0..height {
                for x in 0..width {
                    self.target.write_pixel(mem, x, y, rgba, self.rop.color888);
                }
            }
        }
        if p[0] & 2 != 0 {
            for y in 0..height {
                for x in 0..width {
                    self.target.set_depth_bits(mem, x, y, FAR_DEPTH.to_bits());
                }
            }
        }
    }

    /// DRAW_FLAT_TRIANGLE: integer screen vertices and an integer depth compared
    /// as a signed word (spec §6.4), rasterized by the v2 coverage rules.
    fn draw_flat_triangle(&mut self, mem: &mut [u8], p: &[u32]) {
        let xy = [0, 1, 2].map(|i| (i64::from(p[i * 3] as i32) * 16, i64::from(p[i * 3 + 1] as i32) * 16));
        let z = [0, 1, 2].map(|i| i128::from(p[i * 3 + 2] as i32));
        let rgb = p[9].to_be_bytes();
        let shade = p[10].min(255);
        let color = [1, 2, 3].map(|c| u32::from(rgb[c]) * shade / 255);
        let target = self.target;
        let Some(cov) = Coverage::new(xy, false, target.width, target.height) else {
            self.work_cycles += vpu_raster_cycles(PixelShader::Flat, 0, 0);
            return;
        };
        let z = cov.order.map(|k| z[k]);
        let mut covered = 0u64;
        for y in cov.y0..=cov.y1 {
            for x in cov.x0..=cov.x1 {
                let e = cov.edges(x, y);
                if !cov.covers(&e) {
                    continue;
                }
                covered += 1;
                let sum = i128::from(e[0]) * z[0] + i128::from(e[1]) * z[1] + i128::from(e[2]) * z[2];
                let d = (sum / i128::from(cov.area)) as i32;
                let (x, y) = (x as usize, y as usize);
                if d < target.depth_bits(mem, x, y) as i32 {
                    target.set_depth_bits(mem, x, y, d as u32);
                    pipeline::write_color(mem, &target, &self.rop, x, y, [color[0], color[1], color[2], 255]);
                }
            }
        }
        self.work_cycles += vpu_raster_cycles(PixelShader::Flat, cov.bbox_pixels(), covered);
    }

    fn upload_texture(&mut self, p: &[u32]) -> bool {
        let (id, width, height) = (p[0], p[1] as usize, p[2] as usize);
        let pixels = width.saturating_mul(height);
        if width == 0 || height == 0 || width > 1024 || height > 1024 || p.len() != 3 + (pixels + 1) / 2 {
            return false;
        }
        let mut rgba = Vec::with_capacity(pixels * 4);
        for word in &p[3..] {
            for texel in [(*word >> 16) as u16, *word as u16] {
                if rgba.len() / 4 == pixels {
                    break;
                }
                for nibble in [(texel >> 12) as u8, (texel >> 8) as u8 & 15, (texel >> 4) as u8 & 15, texel as u8 & 15] {
                    rgba.push(nibble * 17);
                }
            }
        }
        self.textures.insert(id, Texture::internal(width as u32, height as u32, Arc::from(rgba)));
        true
    }

    fn upload_model(&mut self, p: &[u32]) -> bool {
        let Some(expected_words) = (p[1] as usize).checked_mul(28).and_then(|words| words.checked_add(2)) else {
            return false;
        };
        if p[1] == 0 || p.len() != expected_words {
            return false;
        }
        self.models.insert(p[0], Arc::from(p[2..].to_vec()));
        true
    }

    /// SET_TARGET: an invalid setting raises TARGET_ERROR and keeps the previous
    /// targets (spec_VPU §5).
    fn set_target(&mut self, p: &[u32], vram_size: usize) {
        let (color_base, z_base, width, height, color_stride, z_stride) = (p[0], p[1], p[2], p[3], p[4], p[5]);
        let row = u64::from(width) * 4;
        if width == 0
            || height == 0
            || u64::from(color_stride) < row
            || color_stride % 4 != 0
            || u64::from(z_stride) < row
            || z_stride % 4 != 0
            || color_base % 4 != 0
            || z_base % 4 != 0
        {
            self.status |= TARGET_ERROR;
            return;
        }
        let end = |base: u32, stride: u32| u64::from(base) + u64::from(height - 1) * u64::from(stride) + row;
        let color_end = end(color_base, color_stride);
        let z_end = end(z_base, z_stride);
        if color_end > vram_size as u64
            || z_end > vram_size as u64
            || (u64::from(color_base) < z_end && u64::from(z_base) < color_end)
        {
            self.status |= TARGET_ERROR;
            return;
        }
        self.target = Target { color_base, z_base, width, height, color_stride, z_stride };
    }

    fn draw_model(&mut self, mem: &mut [u8], p: &[u32]) -> bool {
        if p[1] > 2 {
            return false;
        }
        let Some(model) = self.models.get(&p[0]).cloned() else {
            return false;
        };
        let mut ok = true;
        for record in model.chunks_exact(28) {
            let mut triangle = [0; 29];
            triangle[0] = record[0];
            triangle[1] = p[1];
            triangle[2..].copy_from_slice(&record[1..]);
            ok &= self.draw_textured_triangle(mem, &triangle, true);
        }
        ok
    }

    // ---- v1 built-in vertex stage -------------------------------------------

    /// Model, view and clip position of a model-space point.
    fn transform(&self, position: [f32; 3]) -> ([f32; 3], [f32; 4]) {
        let p = [position[0], position[1], position[2], 1.0];
        let model = transform_matrix(&self.matrices[0], p);
        let view = transform_matrix(&self.matrices[1], model);
        ([view[0], view[1], view[2]], transform_matrix(&self.matrices[2], view))
    }

    fn normal_matrix(&self) -> Option<[[f32; 3]; 3]> {
        inverse_transpose_3x3(&multiply_matrix(&self.matrices[1], &self.matrices[0]))
    }

    /// Rasterizes a v1 triangle with a built-in FS and charges the RTL model.
    fn draw_v1(
        &mut self,
        mem: &mut [u8],
        vertices: [V1Vertex; 3],
        fs: &Program,
        texture: Option<Texture>,
        lit: Option<bool>,
        shader: PixelShader,
    ) {
        let mut samplers: [Option<(Texture, SamplerMode)>; SAMPLERS] = Default::default();
        samplers[0] = texture.map(|t| (t, SamplerMode::NEAREST_CLAMP));
        let state = DrawState {
            target: self.target,
            rop: self.rop,
            fs,
            fs_constants: zero_constants(),
            samplers,
        };
        let polygon = pipeline::clip(vertices.map(|v| v.clip()));
        let stats = if polygon.len() < 3 {
            RasterStats::default()
        } else {
            pipeline::draw_triangle(mem, &state, vertices.map(|v| v.clip()))
        };
        let lights = self.lights.iter().filter(|light| light.enabled).count() as u32;
        self.work_cycles += vpu_geometry_cycles(lit, lights, polygon.len());
        if stats.triangles > 0 {
            self.work_cycles += vpu_raster_cycles(shader, stats.bbox, stats.covered)
                + (stats.triangles - 1) * vpu_raster_cycles(shader, 0, 0);
        }
    }

    /// DRAW_TL_TRIANGLE (0x14) and DRAW_TL_LIT_TRIANGLE (0x16).
    fn draw_tl_triangle(&mut self, mem: &mut [u8], p: &[u32], has_normal: bool) -> bool {
        let stride = if has_normal { 7 } else { 4 };
        let normal_matrix = if has_normal {
            match self.normal_matrix() {
                Some(m) => m,
                None => return false,
            }
        } else {
            [[0.0; 3]; 3]
        };
        let mut vertices = [V1Vertex::ZERO; 3];
        for (i, vertex) in vertices.iter_mut().enumerate() {
            let o = i * stride;
            let position = [0, 1, 2].map(|k| f32::from_bits(p[o + k]));
            if !position.iter().all(|v| v.is_finite()) {
                return false;
            }
            (vertex.view_position, vertex.position) = self.transform(position);
            if has_normal {
                let normal = [3, 4, 5].map(|k| f32::from_bits(p[o + k]));
                if !normal.iter().all(|v| v.is_finite()) {
                    return false;
                }
                vertex.normal = normalize(apply_normal_matrix(&normal_matrix, normal));
            }
            vertex.color = unpack_rgba(p[o + if has_normal { 6 } else { 3 }]);
        }
        if vertices.iter().any(|v| !v.position.iter().all(|x| x.is_finite())) {
            return false;
        }
        if has_normal && self.lighting_enabled {
            if self.shading_mode == 0 {
                let sum = std::array::from_fn(|a| fmath::add(fmath::add(vertices[0].normal[a], vertices[1].normal[a]), vertices[2].normal[a]));
                let color = shade_vertex(vertices[0].color, vertices[0].view_position, normalize(sum), &self.lights);
                for vertex in &mut vertices {
                    vertex.color = color;
                }
            } else {
                for vertex in &mut vertices {
                    vertex.color = shade_vertex(vertex.color, vertex.view_position, vertex.normal, &self.lights);
                }
            }
        }
        let flat = self.shading_mode == 0;
        if flat {
            let color = vertices[0].color;
            for vertex in &mut vertices {
                vertex.color = color;
            }
        }
        let lit = (has_normal && self.lighting_enabled).then_some(!flat);
        let shader = if flat { PixelShader::Flat } else { PixelShader::Gouraud };
        self.draw_v1(mem, vertices, &builtins().color, None, lit, shader);
        true
    }

    /// DRAW_TEXTURED_TRIANGLE (0x18) and DRAW_TEXTURED_LIT_TRIANGLE (0x19).
    fn draw_textured_triangle(&mut self, mem: &mut [u8], p: &[u32], has_normal: bool) -> bool {
        let mode = p[1];
        if mode > 2 {
            return false;
        }
        let Some(texture) = self.textures.get(&p[0]).cloned() else {
            return false;
        };
        let normal_matrix = if has_normal {
            match self.normal_matrix() {
                Some(m) => m,
                None => return false,
            }
        } else {
            [[0.0; 3]; 3]
        };
        let stride = if has_normal { 9 } else { 6 };
        let mut vertices = [V1Vertex::ZERO; 3];
        for (i, vertex) in vertices.iter_mut().enumerate() {
            let o = 2 + i * stride;
            let position = [0, 1, 2].map(|k| f32::from_bits(p[o + k]));
            let uv_at = if has_normal { 6 } else { 3 };
            let uv = [f32::from_bits(p[o + uv_at]), f32::from_bits(p[o + uv_at + 1])];
            if !position.iter().chain(uv.iter()).all(|v| v.is_finite()) {
                return false;
            }
            if has_normal {
                let normal = [3, 4, 5].map(|k| f32::from_bits(p[o + k]));
                if !normal.iter().all(|v| v.is_finite()) {
                    return false;
                }
                vertex.normal = normalize(apply_normal_matrix(&normal_matrix, normal));
            }
            (vertex.view_position, vertex.position) = self.transform(position);
            if !vertex.position.iter().all(|v| v.is_finite()) {
                return false;
            }
            vertex.uv = uv;
            vertex.color = unpack_rgba(p[o + stride - 1]);
        }
        let e1: [f32; 3] = std::array::from_fn(|a| fmath::sub(vertices[1].view_position[a], vertices[0].view_position[a]));
        let e2: [f32; 3] = std::array::from_fn(|a| fmath::sub(vertices[2].view_position[a], vertices[0].view_position[a]));
        let face_normal = normalize(cross(e1, e2));
        if self.lighting_enabled && mode == 1 {
            vertices[0].color = shade_vertex(vertices[0].color, vertices[0].view_position, face_normal, &self.lights);
        } else if self.lighting_enabled && mode == 2 {
            for vertex in &mut vertices {
                let normal = if has_normal { vertex.normal } else { face_normal };
                vertex.color = shade_vertex(vertex.color, vertex.view_position, normal, &self.lights);
            }
        }
        if mode == 1 {
            let color = vertices[0].color;
            for vertex in &mut vertices {
                vertex.color = color;
            }
        }
        let lit = match (self.lighting_enabled, mode) {
            (true, 1) => Some(false),
            (true, 2) => Some(true),
            _ => None,
        };
        let programs = builtins();
        let fs = if mode == 0 { &programs.texture } else { &programs.modulate };
        let shader = if mode == 2 { PixelShader::TexturedGouraud } else { PixelShader::Textured };
        self.draw_v1(mem, vertices, fs, Some(texture), lit, shader);
        true
    }

    // ---- v2 commands ----------------------------------------------------------

    /// SHADER_UPLOAD: id, stage word, instruction count, 4 words per instruction.
    fn upload_shader(&mut self, p: &[u32]) -> bool {
        let count = p[2] as usize;
        if p.len() != 3 + count * 4 {
            return false;
        }
        match shader::decode(p[1], &p[3..]) {
            Ok(program) => {
                self.shaders.insert(p[0], Arc::new(program));
                true
            }
            Err(_) => false,
        }
    }

    fn program(&self, id: u32, stage: Stage) -> Option<Arc<Program>> {
        self.shaders.get(&id).filter(|p| p.stage == stage).cloned()
    }

    fn set_shader(&mut self, vs: u32, fs: u32) -> bool {
        let ok = |id: u32, stage| id == NO_ID || self.program(id, stage).is_some();
        if !ok(vs, Stage::Vertex) || !ok(fs, Stage::Fragment) {
            return false;
        }
        self.vs_id = vs;
        self.fs_id = fs;
        true
    }

    /// SET_CONST: stage, first, count, then count vec4s of binary32.
    fn set_constants(&mut self, p: &[u32]) -> bool {
        let (stage, first, count) = (p[0], p[1] as usize, p[2] as usize);
        if stage > 1 || first + count > CONSTANTS || p.len() != 3 + count * 4 {
            return false;
        }
        let bank = &mut self.constants[stage as usize];
        for k in 0..count {
            bank[first + k] = std::array::from_fn(|c| f32::from_bits(p[3 + k * 4 + c]));
        }
        true
    }

    /// SET_ATTR_LAYOUT: stride, n, then (slot, format, offset) per attribute.
    fn set_attr_layout(&mut self, p: &[u32]) -> bool {
        let (stride, n) = (p[0] as usize, p[1] as usize);
        if p.len() != 2 + n * 3 || n > ATTRIBUTES || stride == 0 || stride > 256 || stride % 4 != 0 {
            return false;
        }
        let mut attributes = Vec::with_capacity(n);
        let mut slots = 0u32;
        for a in p[2..].chunks_exact(3) {
            let (slot, format, offset) = (a[0] as usize, a[1], a[2] as usize);
            let kind = format & 0xf;
            let components = (format >> 4 & 0xf) as usize;
            let size = match kind {
                0 => 4,
                1 => 1,
                2 | 3 => 2,
                _ => return false,
            };
            if format & !0xff != 0
                || slot >= ATTRIBUTES
                || slots & (1 << slot) != 0
                || !(1..=4).contains(&components)
                || offset % size != 0
                || offset + components * size > stride
            {
                return false;
            }
            slots |= 1 << slot;
            attributes.push(Attribute { slot, kind, components, offset });
        }
        self.layout = Some(AttrLayout { stride, attributes });
        true
    }

    /// SET_SAMPLER: unit, texture ID (0xFFFFFFFF unbinds), mode.
    fn set_sampler(&mut self, p: &[u32], _vram: usize) -> bool {
        let Some(mode) = SamplerMode::decode(p[2]) else {
            return false;
        };
        if p[0] as usize >= SAMPLERS {
            return false;
        }
        self.samplers[p[0] as usize] = (p[1], mode);
        true
    }

    /// SET_TEXTURE: id, VRAM offset, format, width, height, levels.
    fn set_texture(&mut self, p: &[u32], vram: usize) -> bool {
        match Texture::in_vram(p[1], p[2], p[3], p[4], p[5], vram) {
            Some(texture) if p[0] != NO_ID => {
                self.textures.insert(p[0], texture);
                true
            }
            _ => false,
        }
    }

    /// SET_BLEND: enable, RGB equation, alpha equation, constant RGBA8.
    fn set_blend(&mut self, p: &[u32]) -> bool {
        match (p[0] <= 1, BlendEquation::decode(p[1]), BlendEquation::decode(p[2])) {
            (true, Some(rgb), Some(alpha)) => {
                self.rop.blend = Blend { enabled: p[0] != 0, rgb, alpha, constant: p[3].to_be_bytes().map(u32::from) };
                true
            }
            _ => false,
        }
    }

    /// DRAW_V2: vertex base, vertex count, index base (0xFFFFFFFF = none),
    /// index count, topology. Everything is checked before anything is drawn.
    fn draw_v2(&mut self, mem: &mut [u8], p: &[u32]) -> bool {
        let (vbase, vcount, ibase, icount, topology) = (p[0], p[1], p[2], p[3], p[4]);
        let (Some(vs), Some(fs)) = (self.program(self.vs_id, Stage::Vertex), self.program(self.fs_id, Stage::Fragment)) else {
            return false;
        };
        let Some(layout) = self.layout.clone() else {
            return false;
        };
        if topology & !0x103 != 0 || topology & 3 == 3 || vcount == 0 || vcount > MAX_DRAW_VERTICES || vbase % 4 != 0 {
            return false;
        }
        if u64::from(vbase) + u64::from(vcount) * layout.stride as u64 > mem.len() as u64 {
            return false;
        }
        vram_sync::before_read(mem, vbase as usize, vcount as usize * layout.stride);
        let indexed = ibase != NO_ID;
        let index_size = if topology & 0x100 != 0 { 4u64 } else { 2 };
        let indices: Vec<u32> = if indexed {
            if icount > MAX_DRAW_INDICES
                || u64::from(ibase) % index_size != 0
                || u64::from(ibase) + u64::from(icount) * index_size > mem.len() as u64
            {
                return false;
            }
            vram_sync::before_read(mem, ibase as usize, icount as usize * index_size as usize);
            let read = |k: usize| {
                let at = ibase as usize + k * index_size as usize;
                if index_size == 4 {
                    u32::from_be_bytes(mem[at..at + 4].try_into().unwrap())
                } else {
                    u32::from(u16::from_be_bytes(mem[at..at + 2].try_into().unwrap()))
                }
            };
            let indices: Vec<u32> = (0..icount as usize).map(read).collect();
            if indices.iter().any(|&i| i >= vcount) {
                return false;
            }
            indices
        } else {
            if icount != 0 {
                return false;
            }
            (0..vcount).collect()
        };
        let n = indices.len();
        let valid = match topology & 3 {
            0 => n >= 3 && n % 3 == 0,
            _ => n >= 3,
        };
        if !valid {
            return false;
        }
        let mut samplers: [Option<(Texture, SamplerMode)>; SAMPLERS] = Default::default();
        for unit in 0..SAMPLERS {
            if fs.samplers_used & (1 << unit) == 0 {
                continue;
            }
            let (id, mode) = self.samplers[unit];
            match self.textures.get(&id) {
                Some(t) => samplers[unit] = Some((t.clone(), mode)),
                None => return false,
            }
        }
        // Approximate GPU path: VS, rasterizer and FS as compute shaders. It
        // returns `None` (before touching VRAM) when it cannot run, and the
        // reference pipeline below then draws the command as usual.
        // Formats 2/3 are reference-only: the approximate GPU upload is 8-bit.
        let gpu_textures = samplers.iter().flatten().all(|(t, _)| !t.format.is_float());
        if self.gpu && gpu_textures {
            let state = DrawState {
                target: self.target,
                rop: self.rop,
                fs: &fs,
                fs_constants: &self.constants[1],
                samplers: samplers.clone(),
            };
            let mut attributes = vec![[0.0f32, 0.0, 0.0, 1.0]; vcount as usize * ATTRIBUTES];
            for (v, vertex) in attributes.chunks_exact_mut(ATTRIBUTES).enumerate() {
                let at = vbase as usize + v * layout.stride;
                for a in &layout.attributes {
                    vertex[a.slot] = fetch_attribute(mem, at + a.offset, a.kind, a.components);
                }
            }
            if let Some(stats) = wgsl::draw_target(mem, &state, &vs, &self.constants[0], &attributes, &indices, topology) {
                self.gpu_drew = true;
                // The GPU does not count executed instructions: charge the worst case.
                self.work_cycles += vpu_v2_draw_cycles(
                    u64::from(vcount),
                    u64::from(vcount) * vs.cost,
                    stats.covered * fs.cost,
                    stats.triangles,
                    stats.bbox,
                    stats.covered,
                );
                return true;
            }
        }

        let len = mem.len();
        vram_sync::before_read(mem, 0, len);
        self.target.before_write(mem);
        // Vertex stage: every vertex of the range, four at a time.
        let mut clip = Vec::with_capacity(vcount as usize);
        let mut vs_executed = 0u64;
        for first in (0..vcount as usize).step_by(LANES) {
            let mut machine = Machine::new(&vs, &self.constants[0]);
            for slot in 0..ATTRIBUTES {
                for lane in 0..LANES {
                    machine.inputs[slot][3][lane] = 1.0;
                }
            }
            let lanes = (vcount as usize - first).min(LANES);
            for lane in 0..lanes {
                let at = vbase as usize + (first + lane) * layout.stride;
                for a in &layout.attributes {
                    let v = fetch_attribute(mem, at + a.offset, a.kind, a.components);
                    for c in 0..4 {
                        machine.inputs[a.slot][c][lane] = v[c];
                    }
                }
            }
            machine.run(None);
            vs_executed += machine.executed[..lanes].iter().sum::<u64>();
            for lane in 0..lanes {
                let o = |k: usize| -> [f32; 4] { std::array::from_fn(|c| machine.outputs[k][c][lane]) };
                clip.push(ClipVertex { position: o(0), varyings: std::array::from_fn(|k| o(k + 1)) });
            }
        }
        let state = DrawState { target: self.target, rop: self.rop, fs: &fs, fs_constants: &self.constants[1], samplers };
        let mut stats = RasterStats::default();
        let triangles = match topology & 3 {
            0 => n / 3,
            _ => n - 2,
        };
        for k in 0..triangles {
            let [a, b, c] = match topology & 3 {
                0 => [3 * k, 3 * k + 1, 3 * k + 2],
                1 if k % 2 == 1 => [k + 1, k, k + 2],
                1 => [k, k + 1, k + 2],
                _ => [0, k + 1, k + 2],
            };
            let tri = [a, b, c].map(|i| clip[indices[i] as usize]);
            let s = pipeline::draw_triangle(mem, &state, tri);
            stats.triangles += s.triangles;
            stats.bbox += s.bbox;
            stats.covered += s.covered;
            stats.fs_executed += s.fs_executed;
        }
        // VSIv1 is straight-line code, so early-Z rejected pixels are charged too.
        let fs_executed = if fs.isa >= 2 { stats.fs_executed } else { stats.covered * fs.cost };
        self.work_cycles += vpu_v2_draw_cycles(
            u64::from(vcount),
            vs_executed,
            fs_executed,
            stats.triangles,
            stats.bbox,
            stats.covered,
        );
        true
    }
}

/// One attribute from VRAM (big-endian), missing components from (0, 0, 0, 1).
fn fetch_attribute(mem: &[u8], at: usize, kind: u32, components: usize) -> [f32; 4] {
    let mut v = [0.0, 0.0, 0.0, 1.0];
    for c in 0..components {
        v[c] = match kind {
            0 => fmath::ftz(f32::from_bits(u32::from_be_bytes(mem[at + c * 4..at + c * 4 + 4].try_into().unwrap()))),
            1 => f32::from(mem[at + c]) / 255.0,
            2 => (f32::from(i16::from_be_bytes([mem[at + c * 2], mem[at + c * 2 + 1]])) / 32767.0).max(-1.0),
            _ => f32::from(u16::from_be_bytes([mem[at + c * 2], mem[at + c * 2 + 1]])),
        };
    }
    v
}

fn unpack_rgba(word: u32) -> [f32; 4] {
    word.to_be_bytes().map(|c| f32::from(c) / 255.0)
}

/// Quantizes RGB888 to RGB555 with a screen-anchored 4x4 Bayer pattern, then
/// expands the 5-bit channels back to 8-bit values for the VDP compositor.
pub(crate) fn rgb555_dither(rgb: [u8; 3], x: usize, y: usize) -> [u8; 3] {
    const BAYER_4X4: [[u8; 4]; 4] = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]];
    let threshold = BAYER_4X4[y & 3][x & 3] as u32;
    rgb.map(|channel| {
        let scaled = channel as u32 * 31;
        let mut level = scaled / 255;
        let remainder = scaled % 255;
        // Compare the fractional 5-bit level with the center of this Bayer
        // cell's quantization interval. Clamp white so it cannot wrap.
        if remainder * 32 > (threshold * 2 + 1) * 255 {
            level += 1;
        }
        (((level.min(31) * 255) + 15) / 31) as u8
    })
}

// ---- v1 vertex math (spec §11.10: binary32 with the v2 rounding rules) --------

fn identity_matrix() -> [f32; 16] {
    [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0]
}

fn transform_matrix(m: &[f32; 16], v: [f32; 4]) -> [f32; 4] {
    std::array::from_fn(|row| fmath::dot4([m[row * 4], m[row * 4 + 1], m[row * 4 + 2], m[row * 4 + 3]], v))
}

fn multiply_matrix(a: &[f32; 16], b: &[f32; 16]) -> [f32; 16] {
    std::array::from_fn(|index| {
        let (row, col) = (index / 4, index % 4);
        fmath::dot4(
            [a[row * 4], a[row * 4 + 1], a[row * 4 + 2], a[row * 4 + 3]],
            [b[col], b[4 + col], b[8 + col], b[12 + col]],
        )
    })
}

fn cross(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    use fmath::{mul, sub};
    [
        sub(mul(a[1], b[2]), mul(a[2], b[1])),
        sub(mul(a[2], b[0]), mul(a[0], b[2])),
        sub(mul(a[0], b[1]), mul(a[1], b[0])),
    ]
}

/// Inverse transpose of the upper 3x3 (columns of the inverse are the cross
/// products of the rows, scaled by RCP(det)).
fn inverse_transpose_3x3(m: &[f32; 16]) -> Option<[[f32; 3]; 3]> {
    let r0 = [m[0], m[1], m[2]];
    let r1 = [m[4], m[5], m[6]];
    let r2 = [m[8], m[9], m[10]];
    let c0 = cross(r1, r2);
    let c1 = cross(r2, r0);
    let c2 = cross(r0, r1);
    let det = fmath::dot3(r0, c0);
    if !det.is_finite() || det.abs() <= f32::EPSILON {
        return None;
    }
    let inv = fmath::rcp(det);
    // (M^-1)^T row i = c_i / det
    Some([c0, c1, c2].map(|c| c.map(|v| fmath::mul(v, inv))))
}

fn apply_normal_matrix(m: &[[f32; 3]; 3], n: [f32; 3]) -> [f32; 3] {
    std::array::from_fn(|row| fmath::dot3(m[row], n))
}

fn normalize(v: [f32; 3]) -> [f32; 3] {
    let len2 = fmath::dot3(v, v);
    if len2.is_finite() && len2 > f32::EPSILON * f32::EPSILON {
        let r = fmath::rsq(len2);
        v.map(|c| fmath::mul(c, r))
    } else {
        [0.0, 0.0, 1.0]
    }
}

fn shade_vertex(albedo: [f32; 4], position: [f32; 3], normal: [f32; 3], lights: &[Light; 8]) -> [f32; 4] {
    use fmath::{add, mul, sub};
    let view = normalize(position.map(|c| -c));
    let mut rgb = [0.0; 3];
    for light in lights.iter().filter(|light| light.enabled) {
        let to_light = normalize(std::array::from_fn(|i| sub(light.position[i], position[i])));
        let ndotl = fmath::max(fmath::dot3(normal, to_light), 0.0);
        let half = normalize(std::array::from_fn(|i| add(to_light[i], view[i])));
        let ndoth = fmath::max(fmath::dot3(normal, half), 0.0);
        let specular = if ndotl > 0.0 {
            let p2 = mul(ndoth, ndoth);
            let p4 = mul(p2, p2);
            let p8 = mul(p4, p4);
            mul(p8, p8)
        } else {
            0.0
        };
        for c in 0..3 {
            let ambient = mul(albedo[c], light.ambient[c]);
            let diffuse = mul(mul(albedo[c], light.diffuse[c]), ndotl);
            let term = add(add(add(ambient, diffuse), mul(light.specular[c], specular)), light.emission[c]);
            rgb[c] = add(rgb[c], term);
        }
    }
    [rgb[0], rgb[1], rgb[2], albedo[3]]
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::devices::vpu::shader::{Cond, encode, encode_control, src, src_swizzle};

    /// GPU tests share one process-wide device; serialize them so the draw
    /// counter delta proves this test's own draw used the GPU.
    static GPU_TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    fn new_vpu() -> Vpu {
        Vpu::new(Rc::new(RefCell::new(vec![0; 8 * 1024 * 1024])))
    }

    fn send(vpu: &mut Vpu, opcode: u8, payload: &[u32]) {
        vpu.push(((opcode as u32) << 24) | payload.len() as u32);
        for word in payload {
            vpu.push(*word);
        }
    }

    fn command_error(vpu: &mut Vpu) -> bool {
        let e = vpu.status & COMMAND_ERROR != 0;
        vpu.status &= !COMMAND_ERROR;
        e
    }

    #[test]
    fn set_target_draws_color_and_depth_into_vram() {
        let mut vpu = new_vpu();
        // 16x8 target with padded rows.
        send(&mut vpu, 0x03, &[0x60_0000, 0x61_0000, 16, 8, 80, 96]);
        assert_eq!(vpu.status & TARGET_ERROR, 0);
        send(&mut vpu, 0x04, &[3, 0xff00_00ff, 0]);
        {
            let vram = vpu.vram.borrow();
            let last = 0x60_0000 + 7 * 80 + 15 * 4;
            assert_eq!(&vram[last..last + 4], &[255, 0, 0, 255]);
            assert_eq!(&vram[last + 4..last + 8], &[0; 4]); // stride padding
            let z = 0x61_0000 + 7 * 96 + 15 * 4;
            assert_eq!(&vram[z..z + 4], &1.0f32.to_be_bytes());
        }
        // A flat triangle writes its depth word at the Z address.
        send(&mut vpu, 0x12, &[0, 0, 100, 8, 0, 100, 0, 8, 100, 0x0000_ff00, 255]);
        let z = 0x61_0000 + 96 + 4;
        assert_eq!(&vpu.vram.borrow()[z..z + 4], &100u32.to_be_bytes());
        let color = 0x60_0000 + 80 + 4;
        assert_eq!(&vpu.vram.borrow()[color..color + 4], &[0, 255, 0, 255]);
    }

    fn set_display(vpu: &mut Vpu, base: u32) {
        for (lane, byte) in base.to_be_bytes().into_iter().enumerate() {
            vpu.write_display_base(lane as u32, byte);
        }
    }

    #[test]
    fn display_base_flips_independently_of_the_draw_target() {
        let mut vpu = new_vpu();
        let back = [0x70_0000, 0x66_0000, 320, 240, 1280, 1280];
        send(&mut vpu, 0x04, &[1, 0xff00_00ff, 0]);
        send(&mut vpu, 0x03, &back);
        send(&mut vpu, 0x04, &[1, 0x00ff_00ff, 0]);
        assert_eq!(vpu.pixel(0, 0), (255, 0, 0, 255)); // front is unchanged

        set_display(&mut vpu, 0x70_0000);
        assert_eq!(vpu.pixel(0, 0), (0, 255, 0, 255));

        for bad in [0x70_0002, 0x7f_0000] {
            vpu.status = 0;
            set_display(&mut vpu, bad);
            assert_ne!(vpu.status & TARGET_ERROR, 0);
            assert_eq!(vpu.display_base(), 0x70_0000);
        }

        vpu.reset_display();
        assert_eq!(vpu.display_base(), VPU_DEFAULT_COLOR_BASE);
    }

    #[test]
    fn invalid_set_target_keeps_the_previous_target() {
        let mut vpu = new_vpu();
        for bad in [
            [0x30_0000, 0x30_1000, 320, 240, 1280, 1280], // color and Z overlap
            [0x30_0000, 0x7F_0000, 320, 240, 1280, 1280], // Z ends past VRAM
            [0x30_0000, 0x40_0000, 320, 240, 1276, 1280], // stride below a row
            [0x30_0002, 0x40_0000, 320, 240, 1280, 1280], // unaligned
        ] {
            vpu.status = 0;
            send(&mut vpu, 0x03, &bad);
            assert_ne!(vpu.status & TARGET_ERROR, 0, "{bad:x?}");
            assert_eq!(vpu.target.color_base, VPU_DEFAULT_COLOR_BASE);
        }
    }

    #[test]
    fn reset_restores_and_initializes_only_the_default_target() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x04, &[1, 0xff00_00ff, 0]);
        send(&mut vpu, 0x03, &[0x60_0000, 0x66_0000, 320, 240, 1280, 1280]);
        send(&mut vpu, 0x04, &[1, 0xff00_00ff, 0]);
        vpu.reset_display();
        assert_eq!(vpu.target.color_base, VPU_DEFAULT_COLOR_BASE);
        assert_eq!(vpu.pixel(0, 0), (0, 0, 0, 0));
        assert_eq!(&vpu.vram.borrow()[0x60_0000..0x60_0004], &[255, 0, 0, 255]);
    }

    #[test]
    fn rgb888_output_state_clear_and_blend() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x01, &[7, 1]);
        send(&mut vpu, 0x04, &[1, 0x1234_5678, 0]);
        assert_eq!(vpu.pixel(1, 1), (0x12, 0x34, 0x56, 0x78));
        // ADD of a flat 1,2,3 over the stored 8-bit destination.
        send(&mut vpu, 0x27, &[1, 0x0011, 0x0011, 0]); // ONE/ONE ADD for both
        send(&mut vpu, 0x12, &[0, 0, 0, 10, 0, 0, 0, 10, 0, 0x0102_03, 255]);
        assert_eq!(vpu.pixel(1, 1), (0x13, 0x36, 0x59, 255));
        // Invalid values and a reset return to RGB555.
        send(&mut vpu, 0x01, &[7, 2]);
        assert!(command_error(&mut vpu));
        vpu.reset_display();
        send(&mut vpu, 0x04, &[1, 0x1234_5678, 0]);
        let [r, g, b] = rgb555_dither([0x12, 0x34, 0x56], 1, 1);
        assert_eq!(vpu.pixel(1, 1), (r, g, b, 0x78));
    }

    #[test]
    fn rgba16f_texture_registration_and_tex8() {
        let mut vpu = new_vpu();
        // 1x1 RGBA16F texel (0.5, 0.25, 1.0, 0.0)
        let texel: [u16; 4] = [0x3800, 0x3400, 0x3c00, 0x0000];
        for (c, h) in texel.iter().enumerate() {
            vpu.vram.borrow_mut()[0x72_0000 + c * 2..0x72_0000 + c * 2 + 2].copy_from_slice(&h.to_be_bytes());
        }
        send(&mut vpu, 0x26, &[9, 0x72_0000, 2, 1, 1, 1]);
        assert!(!command_error(&mut vpu));
        send(&mut vpu, 0x24, &[0, 9, 0x05]);
        upload(&mut vpu, 1, 0, &[
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 2, 0xf), false, 0, &[src(Bank::Input, 2)]),
        ]);
        // TEX8 r0, v2, s0; UP8 o0, r0
        upload(&mut vpu, 2, 1, &[
            encode(Op::Tex8, (Bank::Temp, 0, 0xf), false, 0, &[src(Bank::Input, 2)]),
            encode(Op::Up8, O0, false, 0, &[src(Bank::Temp, 0)]),
        ]);
        send(&mut vpu, 0x21, &[1, 2]);
        send(&mut vpu, 0x23, &[32, 2, 0, 0x40, 0, 2, 0x40, 16]);
        put_vertices(&vpu, 0x70_0000, &[
            [-1.0, 1.0, 0.5, 1.0, 0.0, 0.0, 0.0, 0.0],
            [3.0, 1.0, 0.5, 1.0, 0.0, 0.0, 0.0, 0.0],
            [-1.0, -3.0, 0.5, 1.0, 0.0, 0.0, 0.0, 0.0],
        ]);
        send(&mut vpu, 0x01, &[7, 1]); // RGB888 so the expected bytes are exact
        send(&mut vpu, 0x25, &[0x70_0000, 3, NO_ID, 0, 0]);
        assert!(!command_error(&mut vpu));
        assert_eq!(vpu.pixel(10, 10), (128, 64, 255, 0));
    }

    #[test]
    fn nop_is_consumed_without_a_command_error() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x7f, &[1, 2, 3]);
        assert!(!command_error(&mut vpu));
    }

    #[test]
    fn high_resolution_clear_flat_and_transformed_triangles_use_640x480() {
        let mut vpu = new_vpu();
        vpu.set_high_resolution(true);
        assert_eq!(vpu.resolution(), (640, 480));
        send(&mut vpu, 0x04, &[3, 0xff00_00ff, 0]);
        assert_eq!(vpu.pixel(639, 479), (255, 0, 0, 255));

        let mut vpu = new_vpu();
        vpu.set_high_resolution(true);
        send(&mut vpu, 0x12, &[400, 300, 100, 600, 300, 100, 400, 500, 100, 0x0000_ff00, 255]);
        assert_eq!(vpu.pixel(450, 350), (0, 255, 0, 255));

        let mut vpu = new_vpu();
        vpu.set_high_resolution(true);
        let mut payload = Vec::new();
        for [x, y] in [[-0.5f32, -0.5f32], [0.5, -0.5], [-0.5, 0.5]] {
            payload.extend([x.to_bits(), y.to_bits(), 0.5f32.to_bits(), 0xffff_ffff]);
        }
        send(&mut vpu, 0x14, &payload);
        assert_eq!(vpu.pixel(300, 300), (255, 255, 255, 255));

        vpu.set_high_resolution(false);
        assert_eq!(vpu.resolution(), (320, 240));
        assert_eq!(vpu.pixel(300, 300), (0, 0, 0, 0));
    }

    #[test]
    fn upload_unpacks_rgba4444_and_expands_nibbles() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[7, 2, 1, 0x1234_abcd]);
        let t = &vpu.textures[&7];
        assert_eq!((t.width, t.height), (2, 1));
        assert_eq!(
            t.storage,
            crate::devices::vpu::texture::Storage::Internal(Arc::from(vec![0x11, 0x22, 0x33, 0x44, 0xaa, 0xbb, 0xcc, 0xdd]))
        );
        assert!(!command_error(&mut vpu));
    }

    #[test]
    fn invalid_upload_preserves_previous_texture_and_sets_error() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[1, 1, 1, 0x1234_0000]);
        let old = vpu.textures[&1].clone();
        send(&mut vpu, 0x17, &[1, 1025, 1, 0]);
        assert_eq!(vpu.textures[&1], old);
        assert!(command_error(&mut vpu));
    }

    /// v1 textured triangle on screen pixels (20,20)-(100,20)-(20,100).
    fn textured_payload(texture: u32, mode: u32, colors: [u32; 3], uv: [f32; 2]) -> Vec<u32> {
        let mut payload = vec![texture, mode];
        for (i, [x, y]) in [[20.0f32, 20.0f32], [100.0, 20.0], [20.0, 100.0]].into_iter().enumerate() {
            payload.extend([
                (x / 160.0 - 1.0).to_bits(),
                (1.0 - y / 120.0).to_bits(),
                0.5f32.to_bits(),
                uv[0].to_bits(),
                uv[1].to_bits(),
                colors[i],
            ]);
        }
        payload
    }

    #[test]
    fn textured_triangle_samples_rgba_and_unknown_id_errors() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[4, 1, 1, 0xc63f_0000]); // 204, 102, 51, 255
        send(&mut vpu, 0x18, &textured_payload(4, 0, [0xffff_ffff; 3], [0.5, 0.5]));
        assert!(!command_error(&mut vpu));
        let [r, g, b] = rgb555_dither([204, 102, 51], 30, 30);
        assert_eq!(vpu.pixel(30, 30), (r, g, b, 255));
        send(&mut vpu, 0x18, &textured_payload(99, 0, [0xffff_ffff; 3], [0.5, 0.5]));
        assert!(command_error(&mut vpu));
    }

    #[test]
    fn gouraud_modulates_rgba_and_clamps_uv_to_edge() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[4, 1, 1, 0xc63f_0000]);
        send(&mut vpu, 0x01, &[0, 1]);
        send(&mut vpu, 0x18, &textured_payload(4, 2, [0x8080_8080; 3], [2.0, -1.0]));
        // Texel 204,102,51,255 times 128/255.
        let m = |t: u32| pipeline::unorm8((t as f32 / 255.0) * (128.0 / 255.0));
        let [r, g, b] = rgb555_dither([m(204) as u8, m(102) as u8, m(51) as u8], 30, 30);
        assert_eq!(vpu.pixel(30, 30), (r, g, b, m(255) as u8));
    }

    #[test]
    fn flat_uses_vertex_zero_color_for_entire_triangle() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[4, 1, 1, 0xffff_0000]);
        send(&mut vpu, 0x18, &textured_payload(4, 1, [0xff00_00ff, 0x00ff_00ff, 0x0000_ffff], [0.5, 0.5]));
        assert_eq!(vpu.pixel(30, 30), (255, 0, 0, 255));
        assert_eq!(vpu.pixel(80, 30), (255, 0, 0, 255));
    }

    #[test]
    fn textured_flat_triangle_uses_enabled_vpu_light() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x17, &[3, 1, 1, 0xffff_0000]);
        vpu.lighting_enabled = true;
        vpu.lights[0] = Light {
            enabled: true,
            ambient: [0.0; 3],
            diffuse: [0.25; 3],
            specular: [0.0; 3],
            emission: [0.0; 3],
            position: [0.0, 0.0, 2.0],
        };
        let mut payload = vec![3, 1];
        for [x, y] in [[-0.8f32, -0.8f32], [0.8, -0.8], [-0.8, 0.8]] {
            payload.extend([x.to_bits(), y.to_bits(), 0.5f32.to_bits(), 0.5f32.to_bits(), 0.5f32.to_bits(), 0xffff_ffff]);
        }
        send(&mut vpu, 0x18, &payload);
        let lit = vpu.pixel(80, 100);
        assert!(lit.0 > 40 && lit.0 < 100, "expected diffuse illumination, got {lit:?}");
        assert_eq!(lit.0, lit.1);
        assert_eq!(lit.1, lit.2);
    }

    #[test]
    fn set_state_controls_depth_cull_and_write_mask() {
        let mut vpu = new_vpu();
        let tri = |z: f32, rgba: u32, ccw: bool| {
            let pts = if ccw { [[-0.5f32, -0.5f32], [0.5, -0.5], [-0.5, 0.5]] } else { [[-0.5f32, -0.5f32], [-0.5, 0.5], [0.5, -0.5]] };
            let mut p = Vec::new();
            for [x, y] in pts {
                p.extend([x.to_bits(), y.to_bits(), z.to_bits(), rgba]);
            }
            p
        };
        send(&mut vpu, 0x14, &tri(0.5, 0xff00_00ff, true));
        send(&mut vpu, 0x14, &tri(0.7, 0x00ff_00ff, true)); // behind: LESS fails
        assert_eq!(vpu.pixel(120, 150), (255, 0, 0, 255));
        send(&mut vpu, 0x01, &[4, 6]); // ALWAYS
        send(&mut vpu, 0x01, &[6, 0b1010]); // G and A only
        send(&mut vpu, 0x14, &tri(0.7, 0x00ff_0080, true));
        assert_eq!(vpu.pixel(120, 150), (255, 255, 0, 128));
        send(&mut vpu, 0x01, &[6, 0xf]);
        send(&mut vpu, 0x01, &[2, 1]); // cull back faces (clockwise in NDC)
        send(&mut vpu, 0x14, &tri(0.1, 0x0000_ffff, false));
        assert_eq!(vpu.pixel(120, 150), (255, 255, 0, 128));
        send(&mut vpu, 0x14, &tri(0.1, 0x0000_ffff, true));
        assert_eq!(vpu.pixel(120, 150), (0, 0, 255, 255));
        assert!(!command_error(&mut vpu));
        send(&mut vpu, 0x01, &[4, 7]);
        assert!(command_error(&mut vpu));
    }

    // ---- v2 ------------------------------------------------------------------

    fn upload(vpu: &mut Vpu, id: u32, stage: u32, code: &[[u32; 4]]) {
        let mut p = vec![id, stage, code.len() as u32];
        p.extend(code.iter().flatten());
        send(vpu, 0x20, &p);
    }

    const O0: (Bank, u8, u8) = (Bank::Output, 0, 0xf);

    /// VS: o0 = v0 (clip position), o1 = v1. FS: o0 = v1.
    fn passthrough(vpu: &mut Vpu) {
        upload(vpu, 1, 0, &[
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 1, 0xf), false, 0, &[src(Bank::Input, 1)]),
        ]);
        upload(vpu, 2, 1, &[encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 1)])]);
        send(vpu, 0x21, &[1, 2]);
        // stride 32: position F32x4 at 0, colour F32x4 at 16
        send(vpu, 0x23, &[32, 2, 0, 0x40, 0, 1, 0x40, 16]);
        assert!(!command_error(vpu));
    }

    fn put_vertices(vpu: &Vpu, base: usize, vertices: &[[f32; 8]]) {
        let mut vram = vpu.vram.borrow_mut();
        for (i, v) in vertices.iter().enumerate() {
            for (k, f) in v.iter().enumerate() {
                let at = base + i * 32 + k * 4;
                vram[at..at + 4].copy_from_slice(&f.to_be_bytes());
            }
        }
    }

    #[test]
    fn draw_v2_runs_the_programs() {
        let mut vpu = new_vpu();
        passthrough(&mut vpu);
        put_vertices(&vpu, 0x70_0000, &[
            [-1.0, 1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [1.0, 1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [-1.0, -1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [1.0, -1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
        ]);
        send(&mut vpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 1]); // strip: full screen
        assert!(!command_error(&mut vpu));
        for (x, y) in [(0, 0), (319, 0), (0, 239), (319, 239), (160, 120)] {
            assert_eq!(vpu.pixel(x, y), (255, 0, 0, 255), "({x},{y})");
        }
        assert_eq!(f32::from_bits(vpu.target.depth_bits(&vpu.vram.borrow(), 5, 5)), 0.5);
    }

    #[test]
    fn draw_v2_rejects_bad_draws_without_drawing() {
        let mut vpu = new_vpu();
        send(&mut vpu, 0x25, &[0x70_0000, 3, NO_ID, 0, 0]);
        assert!(command_error(&mut vpu)); // no programs
        passthrough(&mut vpu);
        // index out of range
        vpu.vram.borrow_mut()[0x71_0000..0x71_0006].copy_from_slice(&[0, 0, 0, 1, 0, 3]);
        send(&mut vpu, 0x25, &[0x70_0000, 3, 0x71_0000, 3, 0]);
        assert!(command_error(&mut vpu));
        send(&mut vpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 0]); // 4 is not a list
        assert!(command_error(&mut vpu));
        send(&mut vpu, 0x25, &[0x7f_fff0, 3, NO_ID, 0, 0]); // past VRAM
        assert!(command_error(&mut vpu));
        send(&mut vpu, 0x21, &[2, 1]); // stages swapped
        assert!(command_error(&mut vpu));
        assert_eq!(vpu.pixel(160, 120), (0, 0, 0, 0));
    }

    #[test]
    fn indexed_fan_with_perspective_correct_varyings() {
        let mut vpu = new_vpu();
        passthrough(&mut vpu);
        // A quad whose right edge is 3x farther: colour red at w=1, blue at w=3.
        put_vertices(&vpu, 0x70_0000, &[
            [-1.0, -1.0, 0.0, 1.0, 1.0, 0.0, 0.0, 1.0],
            [3.0, -3.0, 0.0, 3.0, 0.0, 0.0, 1.0, 1.0],
            [3.0, 3.0, 0.0, 3.0, 0.0, 0.0, 1.0, 1.0],
            [-1.0, 1.0, 0.0, 1.0, 1.0, 0.0, 0.0, 1.0],
        ]);
        let idx: [u8; 8] = [0, 0, 0, 1, 0, 2, 0, 3];
        vpu.vram.borrow_mut()[0x71_0000..0x71_0008].copy_from_slice(&idx);
        send(&mut vpu, 0x25, &[0x70_0000, 4, 0x71_0000, 4, 2]);
        assert!(!command_error(&mut vpu));
        // Screen-space middle (x=160) is at 1/w = (1 + 1/3)/2 = 2/3, so the
        // perspective-correct red weight is (1/2) / (2/3) = 0.75.
        let (r, _, b, _) = vpu.pixel(160, 120);
        assert!((180..=200).contains(&r) && (55..=75).contains(&b), "{r} {b}");
    }

    #[test]
    fn blending_and_texture_sampler_in_v2() {
        let mut vpu = new_vpu();
        // 1x1 RGBA8888 texture in VRAM.
        vpu.vram.borrow_mut()[0x72_0000..0x72_0004].copy_from_slice(&[0, 0, 255, 128]);
        send(&mut vpu, 0x26, &[9, 0x72_0000, 1, 1, 1, 1]);
        send(&mut vpu, 0x24, &[2, 9, 0]);
        upload(&mut vpu, 1, 0, &[
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 1, 0xf), false, 0, &[src(Bank::Input, 1)]),
        ]);
        upload(&mut vpu, 3, 1, &[encode(Op::Tex, O0, false, 2, &[src(Bank::Input, 1)])]);
        send(&mut vpu, 0x21, &[1, 3]);
        send(&mut vpu, 0x23, &[32, 2, 0, 0x40, 0, 1, 0x40, 16]);
        assert!(!command_error(&mut vpu));
        put_vertices(&vpu, 0x70_0000, &[
            [-1.0, 1.0, 0.5, 1.0, 0.5, 0.5, 0.0, 1.0],
            [3.0, 1.0, 0.5, 1.0, 0.5, 0.5, 0.0, 1.0],
            [-1.0, -3.0, 0.5, 1.0, 0.5, 0.5, 0.0, 1.0],
        ]);
        send(&mut vpu, 0x04, &[1, 0xff00_00ff, 0]);
        send(&mut vpu, 0x27, &[1, 0x076, 0x001, 0]); // src alpha / 1 - src alpha; alpha = ONE*src + ZERO
        send(&mut vpu, 0x25, &[0x70_0000, 3, NO_ID, 0, 0]);
        assert!(!command_error(&mut vpu));
        let (r, g, b, a) = vpu.pixel(10, 10);
        let [er, _, eb] = rgb555_dither([127, 0, 128], 10, 10);
        assert_eq!((r, g, b, a), (er, 0, eb, 128));
        // An unbound sampler makes the draw an error.
        send(&mut vpu, 0x24, &[2, NO_ID, 0]);
        send(&mut vpu, 0x25, &[0x70_0000, 3, NO_ID, 0, 0]);
        assert!(command_error(&mut vpu));
    }

    #[test]
    fn fs_depth_output_and_kill() {
        let mut vpu = new_vpu();
        upload(&mut vpu, 1, 0, &[
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 1, 0xf), false, 0, &[src(Bank::Input, 1)]),
        ]);
        // o0 = v1; o1.x = 0.25; KIL when v0.x - 100 < 0 (left part of the screen)
        let mut consts = vec![1, 0, 2];
        for v in [[0.25f32, 0.0, 0.0, 0.0], [-100.0, 0.0, 0.0, 0.0]] {
            consts.extend(v.map(f32::to_bits));
        }
        send(&mut vpu, 0x22, &consts);
        upload(&mut vpu, 2, 1, &[
            encode(Op::Add, (Bank::Temp, 0, 0xf), false, 0, &[src_swizzle(Bank::Input, 0, [0, 0, 0, 0]), src_swizzle(Bank::Const, 1, [0, 0, 0, 0])]),
            encode(Op::Kil, (Bank::Input, 0, 0), false, 0, &[src(Bank::Temp, 0)]),
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 1)]),
            encode(Op::Mov, (Bank::Output, 1, 1), false, 0, &[src(Bank::Const, 0)]),
        ]);
        send(&mut vpu, 0x21, &[1, 2]);
        send(&mut vpu, 0x23, &[32, 2, 0, 0x40, 0, 1, 0x40, 16]);
        put_vertices(&vpu, 0x70_0000, &[
            [-1.0, 1.0, 0.9, 1.0, 0.0, 1.0, 0.0, 1.0],
            [3.0, 1.0, 0.9, 1.0, 0.0, 1.0, 0.0, 1.0],
            [-1.0, -3.0, 0.9, 1.0, 0.0, 1.0, 0.0, 1.0],
        ]);
        send(&mut vpu, 0x25, &[0x70_0000, 3, NO_ID, 0, 0]);
        assert!(!command_error(&mut vpu));
        assert_eq!(vpu.pixel(50, 10), (0, 0, 0, 0));
        assert_eq!(vpu.pixel(150, 10), (0, 255, 0, 255));
        assert_eq!(f32::from_bits(vpu.target.depth_bits(&vpu.vram.borrow(), 150, 10)), 0.25);
    }

    #[test]
    fn vpu_gpu_config_option() {
        assert_eq!(gpu_from_yaml("").unwrap(), None);
        assert_eq!(gpu_from_yaml("vpu:\n  gpu: true\n").unwrap(), Some(true));
        assert_eq!(gpu_from_yaml("vpu:\n  gpu: false\n").unwrap(), Some(false));
        assert_eq!(gpu_from_yaml("vpu:\n  gpu: wgsl\n").unwrap(), Some(true));
        assert_eq!(gpu_from_yaml("vpu:\n  gpu: cpu\n").unwrap(), Some(false));
        assert!(gpu_from_yaml("vpu:\n  gpu: 1\n").is_err());
        assert!(gpu_from_yaml("vpu: [\n").is_err());
    }

    #[test]
    fn soft_reset_state_and_limits() {
        let mut vpu = new_vpu();
        passthrough(&mut vpu);
        send(&mut vpu, 0x01, &[6, 1]);
        vpu.reset_state();
        assert_eq!(vpu.rop.write_mask, 0xf);
        assert_eq!((vpu.vs_id, vpu.fs_id), (NO_ID, NO_ID));
        assert!(vpu.shaders.contains_key(&1));
        assert_eq!(VPU_LIMITS, 0x2010_2004);
    }

    /// The approximate GPU path must render the same scene as the reference
    /// pipeline (a few ULP of colour difference are allowed). Skipped when no
    /// GPU adapter is available; a skip is not a pass.
    #[test]
    fn gpu_path_draws_the_v2_scene() {
        if !wgsl::available() {
            eprintln!("skipping GPU path test: no adapter");
            return;
        }
        let _gpu = GPU_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let vertices = [
            [-1.0, 1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [1.0, 1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [-1.0, -1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
            [1.0, -1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 1.0],
        ];
        let mut cpu = new_vpu();
        passthrough(&mut cpu);
        put_vertices(&cpu, 0x70_0000, &vertices);
        send(&mut cpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 1]);
        assert!(!command_error(&mut cpu));

        let mut gpu = new_vpu();
        gpu.set_gpu(true);
        passthrough(&mut gpu);
        put_vertices(&gpu, 0x70_0000, &vertices);
        let before = wgsl::draws();
        send(&mut gpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 1]);
        assert!(!command_error(&mut gpu));
        assert!(wgsl::draws() > before, "GPU path was not used");

        for y in [0, 119, 239] {
            for x in [0, 159, 319] {
                let (r, g, b, a) = cpu.pixel(x, y);
                let (gr, gg, gb, ga) = gpu.pixel(x, y);
                assert_eq!(a, ga, "({x},{y})");
                for (want, got) in [(r, gr), (g, gg), (b, gb)] {
                    assert!((i32::from(want) - i32::from(got)).abs() <= 1, "({x},{y}) {want} vs {got}");
                }
            }
        }
        let depth = |v: &Vpu| f32::from_bits(v.target.depth_bits(&v.vram.borrow(), 5, 5));
        assert!((depth(&cpu) - depth(&gpu)).abs() < 1.0e-6);
    }

    /// VSIv2 on the GPU path: a per-pixel loop count and a branch.
    #[test]
    fn gpu_path_runs_vsi2_control_flow() {
        if !wgsl::available() {
            eprintln!("skipping GPU path test: no adapter");
            return;
        }
        let _gpu = GPU_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let vertices = [[-1.0f32, 1.0], [1.0, 1.0], [-1.0, -1.0], [1.0, -1.0]]
            .map(|[x, y]| [x, y, 0.5, 1.0, 0.0, 0.0, 0.0, 1.0]);
        let r = |i| (Bank::Temp, i, 0xf);
        let (v0, c0, c1) = (src(Bank::Input, 0), src(Bank::Const, 0), src(Bank::Const, 1));
        let y = src_swizzle(Bank::Input, 0, [1; 4]);
        let fs = [
            encode(Op::Mul, r(2), false, 0, &[v0, c0]),
            encode(Op::Mov, r(0), false, 0, &[src_swizzle(Bank::Const, 1, [0; 4])]),
            encode_control(Op::Loop, Cond::Always, 8, &[src(Bank::Temp, 2)]),
            encode_control(Op::If, Cond::Lt, 0, &[y, src_swizzle(Bank::Const, 0, [1; 4])]),
            encode(Op::Add, r(0), false, 0, &[src(Bank::Temp, 0), c1]),
            encode_control(Op::Else, Cond::Always, 0, &[]),
            encode(Op::Add, (Bank::Temp, 0, 2), false, 0, &[src(Bank::Temp, 0), c1]),
            encode_control(Op::Endif, Cond::Always, 0, &[]),
            encode_control(Op::Endloop, Cond::Always, 0, &[]),
            encode(Op::Mov, O0, false, 0, &[src(Bank::Temp, 0)]),
        ];
        let draw = |gpu: bool| {
            let mut vpu = new_vpu();
            vpu.set_gpu(gpu);
            passthrough(&mut vpu);
            upload(&mut vpu, 3, 0x101, &fs);
            let mut consts = vec![1, 0, 2];
            for v in [[1.0f32 / 40.0, 120.0, 0.0, 0.0], [0.125; 4]] {
                consts.extend(v.map(f32::to_bits));
            }
            send(&mut vpu, 0x22, &consts);
            send(&mut vpu, 0x21, &[1, 3]);
            put_vertices(&vpu, 0x70_0000, &vertices);
            send(&mut vpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 1]);
            assert!(!command_error(&mut vpu));
            vpu
        };
        let cpu = draw(false);
        let before = wgsl::draws();
        let gpu = draw(true);
        assert!(wgsl::draws() > before, "GPU path was not used");
        assert_ne!(cpu.pixel(20, 10), cpu.pixel(300, 10));
        for y in [0, 119, 120, 239] {
            for x in [0, 39, 40, 159, 319] {
                let (a, b) = (cpu.pixel(x, y), gpu.pixel(x, y));
                for (want, got) in [(a.0, b.0), (a.1, b.1), (a.2, b.2), (a.3, b.3)] {
                    assert!((i32::from(want) - i32::from(got)).abs() <= 1, "({x},{y}) {a:?} vs {b:?}");
                }
            }
        }
    }

    fn textured_scene(vpu: &mut Vpu, vertices: &[[f32; 8]]) {
        upload(vpu, 1, 0, &[
            encode(Op::Mov, O0, false, 0, &[src(Bank::Input, 0)]),
            encode(Op::Mov, (Bank::Output, 2, 0xf), false, 0, &[src(Bank::Input, 2)]),
        ]);
        upload(vpu, 2, 1, &[encode(Op::Tex, O0, false, 0, &[src(Bank::Input, 2)])]);
        send(vpu, 0x21, &[1, 2]);
        send(vpu, 0x23, &[32, 2, 0, 0x40, 0, 2, 0x40, 16]);
        send(vpu, 0x03, &[0x60_0000, 0x61_0000, 16, 16, 64, 64]);
        send(vpu, 0x26, &[5, 0x70_8000, 1, 2, 2, 1]);
        send(vpu, 0x24, &[0, 5, 0x05]); // CLAMP, nearest
        put_vertices(vpu, 0x70_0000, vertices);
        {
            let texels: [[u8; 4]; 4] = [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255], [255, 255, 0, 255]];
            let mut vram = vpu.vram.borrow_mut();
            for (i, texel) in texels.iter().enumerate() {
                vram[0x70_8000 + i * 4..0x70_8000 + i * 4 + 4].copy_from_slice(texel);
            }
        }
        send(vpu, 0x25, &[0x70_0000, 4, NO_ID, 0, 1]);
        assert!(!command_error(vpu));
    }

    #[test]
    fn gpu_path_samples_textures() {
        if !wgsl::available() {
            eprintln!("skipping GPU path test: no adapter");
            return;
        }
        let _gpu = GPU_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let vertices = [
            [-1.0, 1.0, 0.5, 1.0, 0.0, 0.0, 0.0, 0.0],
            [1.0, 1.0, 0.5, 1.0, 1.0, 0.0, 0.0, 0.0],
            [-1.0, -1.0, 0.5, 1.0, 0.0, 1.0, 0.0, 0.0],
            [1.0, -1.0, 0.5, 1.0, 1.0, 1.0, 0.0, 0.0],
        ];
        let mut cpu = new_vpu();
        textured_scene(&mut cpu, &vertices);
        let mut gpu = new_vpu();
        gpu.set_gpu(true);
        let before = wgsl::draws();
        textured_scene(&mut gpu, &vertices);
        assert!(wgsl::draws() > before, "GPU path was not used");
        let read = |v: &Vpu, x: usize, y: usize| {
            let i = v.target.color_offset(x, y);
            let vram = v.vram.borrow();
            (vram[i], vram[i + 1], vram[i + 2], vram[i + 3])
        };
        for y in 0..16 {
            for x in 0..16 {
                let (r, g, b, a) = read(&cpu, x, y);
                let (gr, gg, gb, ga) = read(&gpu, x, y);
                assert_eq!(a, ga, "({x},{y})");
                for (want, got) in [(r, gr), (g, gg), (b, gb)] {
                    assert!((i32::from(want) - i32::from(got)).abs() <= 1, "({x},{y}) {want} vs {got}");
                }
            }
        }
    }
}
