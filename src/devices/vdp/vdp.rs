// VDP: Video Display Processor
// This module implements the VDP, which is responsible for rendering graphics in the CPT32 emulator.
// It includes VRAM for storing pixel data and registers for controlling display settings.
// VRAM: 0x10000000 - 0x103FFFFF
// Memory-mapped I/O at 0x80030000 - 0x8003FFFF

// Registers for VDP (from base address):
// 0x0000: /ENABLE:RW (Display enable) (0 = enable, 1 = disable)
// 0x0001: VDP_MODE:RW (Display mode) (0 = Graphics, 1 = PCG)
// 0x0002: STATUS:R- (Status register) (0 = OK, 1 = Error)
// 0x0003: BORDER_COLOR:RW (Overscan border color index, 0-63)
// 0x0004: BITMAP_COLOR_MODE:RW (0 = 256-color palette, 1 = RGB555, 2 = RGB888, 3 = 640x480 palette)
// 0xF000-FFFF: Mode-specific registers (Graphics or PCG mode)

use std::cell::RefCell;
use std::io;
use std::path::Path;
use std::rc::Rc;
use std::sync::OnceLock;

use crate::bus::{Bus, Device};
use crate::devices::sgc::sgc::{Sgc, SGC_MMIO_BASE, SGC_MMIO_SIZE};
use crate::devices::vdp::compositor::{compose_gp, source_over, Rgba};
use crate::devices::vdp::gp::{
    Gp0, CLUT_ENTRY_SIZE, CLUT_START_ADDR, GP_HD_HEIGHT, GP_HD_WIDTH, GP_HEIGHT, GP_WIDTH,
};
use crate::devices::vdp::pcg::{PcgRenderer, PcgView};
use crate::devices::vdp::reg::VdpRegs;
use crate::devices::vdp::reg::{BitmapColorMode, DisplayMode};
use crate::devices::vpu::vram_sync;
use crate::devices::vpu::vpu::{Vpu, VPU_MMIO_BASE, VPU_MMIO_SIZE};

pub const VDP_VRAM_BASE: u32 = 0x10000000;
pub const DEFAULT_VDP_VRAM_SIZE: u32 = 0x00800000; // 8 MiB
/// The default SGC and VPU surfaces live in 4..8 MiB.
pub const MIN_VDP_VRAM_SIZE: u32 = 0x00800000;
pub const MAX_VDP_VRAM_SIZE: u32 = 0x08000000; // 128 MiB, ends before PCMRAM
pub const VDP_REG_BASE: u32 = 0x80000000;
pub const VDP_REG_SIZE: u32 = 0x00010000;

pub const VDP_ACTIVE_WIDTH: usize = GP_WIDTH;
pub const VDP_ACTIVE_HEIGHT: usize = GP_HEIGHT;
pub const VDP_HD_WIDTH: usize = 640;
pub const VDP_HD_HEIGHT: usize = 480;
pub const VDP_BORDER_SIZE: usize = 8;
pub const VDP_FRAMEBUFFER_WIDTH: usize = VDP_ACTIVE_WIDTH;
pub const VDP_FRAMEBUFFER_HEIGHT: usize = VDP_ACTIVE_HEIGHT;
pub const VDP_VIRTUAL_CLOCK: u32 =
    (VDP_FRAMEBUFFER_WIDTH as u32) * (VDP_FRAMEBUFFER_HEIGHT as u32) * crate::sys::FRAME_RATE;
pub const VDP_CLOCK_DIVIDER: u32 = 4; // VDP runs at 1/4 of master clock
pub const PIXEL_CLOCK_DIVIDER: u32 = 8; // Pixel clock is 1/8 of master clock
pub const VDP_CLOCK: u32 = crate::sys::MASTER_CLOCK / VDP_CLOCK_DIVIDER; // 12MHz
pub const PIXEL_CLOCK: u32 = crate::sys::MASTER_CLOCK / PIXEL_CLOCK_DIVIDER; // 6MHz

pub struct VdpState {
    tick_count: u64,
    pcg_cursor_blink_tick: u64,
}

pub struct Vdp {
    vram: Rc<RefCell<Vec<u8>>>,
    gp0: Gp0,
    pcg: PcgRenderer,
    regs: VdpRegs,
    state: VdpState,
    vpu: Rc<RefCell<Vpu>>,
    sgc: Sgc,
}

/// Snapshot of the sources currently assigned to each graphics plane.
pub struct CompositorDebugInfo {
    pub display_mode: DisplayMode,
    pub enabled: bool,
    pub width: usize,
    pub height: usize,
    pub gp_components: [Vec<String>; 8],
}

/// (output GP, pixel) of each source of one output pixel. Sources on the same
/// GP are blended in index order; absent sources are transparent.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PixelSources(pub [(u8, Rgba); 4]);

impl PixelSources {
    pub const BASE: usize = 0;
    pub const OVERLAY: usize = 1;
    pub const SGC: usize = 2;
    pub const VPU: usize = 3;
    pub const NAMES: [&str; 4] = ["Base (bitmap / PCG)", "PCG overlay", "SGC", "VPU"];

    /// The eight planes, blending the sources selected by `sources`.
    pub fn planes(&self, sources: [bool; 4]) -> [Rgba; 8] {
        let mut planes = [[0, 0, 0, 0]; 8];
        for (&(gp, pixel), enabled) in self.0.iter().zip(sources) {
            if enabled {
                let plane = &mut planes[usize::from(gp & 7)];
                *plane = source_over(pixel, *plane);
            }
        }
        planes
    }

    /// The output color with `gp_mask` selecting planes (bit n = GPn).
    pub fn compose(&self, sources: [bool; 4], gp_mask: u8) -> Rgba {
        let mut planes = self.planes(sources);
        for (gp, plane) in planes.iter_mut().enumerate() {
            if gp_mask & (1 << gp) == 0 {
                *plane = [0; 4];
            }
        }
        compose_gp(planes, [0, 0, 0, 255])
    }
}

pub enum VdpFramebuffer<'a> {
    Graphics {
        vram: &'a RefCell<Vec<u8>>,
        renderer: &'a Gp0,
        border_color: u8,
        bitmap_color_mode: BitmapColorMode,
        vpu: &'a RefCell<Vpu>,
        sgc_pixels: Vec<Rgba>,
        sgc_gp: u8,
        base_gp: u8,
        width: usize,
        height: usize,
        sgc_width: usize,
        sgc_height: usize,
        vpu_width: usize,
        vpu_height: usize,
        pcg: &'a PcgRenderer,
        pcg_overlay_enable: bool,
        pcg_view: PcgView,
        pcg_scroll_x: u16,
        pcg_scroll_y: u16,
        pcg_output_gp: u8,
        composed_pixels: OnceLock<Vec<[u8; 3]>>,
    },
    Pcg {
        vram: &'a RefCell<Vec<u8>>,
        renderer: &'a PcgRenderer,
        view: PcgView,
        scroll_x: u16,
        scroll_y: u16,
        border_color: u8,
        vpu: &'a RefCell<Vpu>,
        sgc_pixels: Vec<Rgba>,
        sgc_gp: u8,
        base_gp: u8,
        composed_pixels: OnceLock<Vec<[u8; 3]>>,
    },
    Blank,
}

impl<'a> VdpFramebuffer<'a> {
    pub fn dimensions(&self) -> (usize, usize) {
        match self {
            VdpFramebuffer::Graphics { width, height, .. } => (*width, *height),
            VdpFramebuffer::Pcg { view, .. } => (view.screen_mode.width(), view.screen_mode.height()),
            VdpFramebuffer::Blank => (VDP_FRAMEBUFFER_WIDTH, VDP_FRAMEBUFFER_HEIGHT),
        }
    }

    pub fn border_pixel(&self) -> (u8, u8, u8) {
        match self {
            VdpFramebuffer::Graphics {
                vram, border_color, ..
            } => Self::read_border_pixel(vram, *border_color),
            VdpFramebuffer::Pcg {
                vram, border_color, ..
            } => Self::read_border_pixel(vram, *border_color),
            VdpFramebuffer::Blank => (0, 0, 0),
        }
    }

    pub fn get_pixel(&self, x: usize, y: usize) -> (u8, u8, u8) {
        let (width, height) = self.dimensions();
        if x >= width || y >= height {
            return (0, 0, 0);
        }
        let [r, g, b] = self.pixels().map_or([0; 3], |pixels| pixels[y * width + x]);
        (r, g, b)
    }

    /// The composed frame, row by row. `None` with the display disabled
    /// (black).
    pub fn pixels(&self) -> Option<&[[u8; 3]]> {
        let (width, height) = self.dimensions();
        let (composed_pixels, vpu) = match self {
            VdpFramebuffer::Graphics {
                composed_pixels,
                vpu,
                ..
            }
            | VdpFramebuffer::Pcg {
                composed_pixels,
                vpu,
                ..
            } => (composed_pixels, *vpu),
            VdpFramebuffer::Blank => return None,
        };
        Some(composed_pixels.get_or_init(|| {
            let vpu = vpu.borrow();
            if let Some(pixels) = self.text_only(&vpu) {
                return pixels;
            }
            let mut pixels = Vec::with_capacity(width * height);
            for py in 0..height {
                for px in 0..width {
                    let (r, g, b) = self.sample_pixel(px, py, &vpu);
                    pixels.push([r, g, b]);
                }
            }
            pixels
        }))
    }

    /// The whole frame when only the text plane is visible, the usual state
    /// of a console. `None` when something may cover it.
    fn text_only(&self, vpu: &Vpu) -> Option<Vec<[u8; 3]>> {
        let VdpFramebuffer::Pcg {
            renderer,
            view,
            scroll_x,
            scroll_y,
            sgc_pixels,
            ..
        } = self
        else {
            return None;
        };
        let transparent = |pixels: &[Rgba]| pixels.iter().all(|pixel| pixel[3] == 0);
        if !transparent(sgc_pixels) || !vpu.display_is_transparent() {
            return None;
        }
        let (width, height) = self.dimensions();
        let mut pixels = Vec::with_capacity(width * height);
        for y in 0..height {
            let start = pixels.len();
            let row = Self::scroll_coordinate(y, *scroll_y, height);
            renderer.append_row(row, view, &mut pixels);
            pixels[start..].rotate_left(usize::from(*scroll_x) % width);
        }
        Some(pixels)
    }

    fn scroll_coordinate(coordinate: usize, offset: u16, extent: usize) -> usize {
        (coordinate + offset as usize) % extent
    }

    /// Maps a destination coordinate to a source plane. The only supported
    /// asymmetric graphics mode is 320x240 into 640x480, so the doubling case
    /// stays a shift; the general form is a nearest-neighbor fallback.
    fn map_coordinate(coordinate: usize, source: usize, target: usize) -> usize {
        if source == target {
            coordinate
        } else if source * 2 == target {
            coordinate / 2
        } else {
            coordinate * source / target
        }
    }

    fn sample_pixel(&self, x: usize, y: usize, vpu: &Vpu) -> (u8, u8, u8) {
        let sources = self.sample_sources(x, y, vpu);
        let [(_, base), rest @ ..] = &sources.0;
        if base[3] == 255 && rest.iter().all(|(_, pixel)| pixel[3] == 0) {
            return (base[0], base[1], base[2]);
        }
        let planes = sources.planes([true; 4]);
        let composed = compose_gp(planes, [0, 0, 0, 255]);
        (composed[0], composed[1], composed[2])
    }

    /// What each source contributes to one output pixel, for the debug GUI.
    /// `None` outside the frame or with the display disabled.
    pub fn pixel_sources(&self, x: usize, y: usize) -> Option<PixelSources> {
        let vpu = match self {
            VdpFramebuffer::Graphics { vpu, .. } | VdpFramebuffer::Pcg { vpu, .. } => *vpu,
            VdpFramebuffer::Blank => return None,
        };
        let (width, height) = self.dimensions();
        (x < width && y < height).then(|| self.sample_sources(x, y, &vpu.borrow()))
    }

    fn sample_sources(&self, x: usize, y: usize, vpu: &Vpu) -> PixelSources {
        let base = match self {
            VdpFramebuffer::Graphics {
                renderer,
                bitmap_color_mode,
                width,
                height,
                ..
            } => {
                let (bitmap_width, bitmap_height) =
                    if *bitmap_color_mode == BitmapColorMode::Palette256Hd {
                        (GP_HD_WIDTH, GP_HD_HEIGHT)
                    } else {
                        (GP_WIDTH, GP_HEIGHT)
                    };
                renderer.get_pixel(
                    Self::map_coordinate(x, bitmap_width, *width),
                    Self::map_coordinate(y, bitmap_height, *height),
                    *bitmap_color_mode,
                )
            }
            VdpFramebuffer::Pcg {
                renderer,
                view,
                scroll_x,
                scroll_y,
                ..
            } => renderer.get_pixel(
                Self::scroll_coordinate(x, *scroll_x, view.screen_mode.width()),
                Self::scroll_coordinate(y, *scroll_y, view.screen_mode.height()),
                view,
            ),
            VdpFramebuffer::Blank => return PixelSources::default(),
        };
        let (sgc_pixels, sgc_gp, base_gp) = match self {
            VdpFramebuffer::Graphics {
                sgc_pixels,
                sgc_gp,
                base_gp,
                ..
            }
            | VdpFramebuffer::Pcg {
                sgc_pixels,
                sgc_gp,
                base_gp,
                ..
            } => (sgc_pixels, *sgc_gp, *base_gp),
            VdpFramebuffer::Blank => return PixelSources::default(),
        };
        let mut sources = PixelSources::default();
        sources.0[PixelSources::BASE] = (base_gp, [base.0, base.1, base.2, 255]);
        if let VdpFramebuffer::Graphics {
            pcg,
            pcg_overlay_enable: true,
            pcg_view,
            pcg_scroll_x,
            pcg_scroll_y,
            pcg_output_gp,
            width,
            height,
            ..
        } = self
        {
            let pcg_x = Self::scroll_coordinate(
                Self::map_coordinate(x, pcg_view.screen_mode.width(), *width),
                *pcg_scroll_x,
                pcg_view.screen_mode.width(),
            );
            let pcg_y = Self::scroll_coordinate(
                Self::map_coordinate(y, pcg_view.screen_mode.height(), *height),
                *pcg_scroll_y,
                pcg_view.screen_mode.height(),
            );
            let rgb = pcg.get_pixel(
                pcg_x,
                pcg_y,
                pcg_view,
            );
            sources.0[PixelSources::OVERLAY] = (*pcg_output_gp, [rgb.0, rgb.1, rgb.2, 255]);
        }
        let sprite = match self {
            VdpFramebuffer::Graphics {
                width,
                height,
                sgc_width,
                sgc_height,
                ..
            } => {
                let sx = Self::map_coordinate(x, *sgc_width, *width);
                let sy = Self::map_coordinate(y, *sgc_height, *height);
                sgc_pixels
                    .get(sy * *sgc_width + sx)
                    .copied()
                    .unwrap_or([0, 0, 0, 0])
            }
            _ => {
                if x < VDP_ACTIVE_WIDTH && y < VDP_ACTIVE_HEIGHT {
                    sgc_pixels
                        .get(y * VDP_ACTIVE_WIDTH + x)
                        .copied()
                        .unwrap_or([0, 0, 0, 0])
                } else {
                    [0, 0, 0, 0]
                }
            }
        };
        sources.0[PixelSources::SGC] = (sgc_gp, sprite);
        let (vx, vy) = match self {
            VdpFramebuffer::Graphics {
                width,
                height,
                vpu_width,
                vpu_height,
                ..
            } => (
                Self::map_coordinate(x, *vpu_width, *width),
                Self::map_coordinate(y, *vpu_height, *height),
            ),
            _ => (x, y),
        };
        let (r, g, b, a) = vpu.pixel(vx, vy);
        let vpu_pixel = [r, g, b, a];
        sources.0[PixelSources::VPU] = (vpu.output_gp, vpu_pixel);
        sources
    }

    fn read_border_pixel(vram: &RefCell<Vec<u8>>, border_color: u8) -> (u8, u8, u8) {
        let vram = vram.borrow();
        let clut_index = CLUT_START_ADDR + ((border_color as usize) & 0x3F) * CLUT_ENTRY_SIZE;
        (vram[clut_index], vram[clut_index + 1], vram[clut_index + 2])
    }
}

impl Vdp {
    pub fn new() -> Self {
        Self::with_vram_size(DEFAULT_VDP_VRAM_SIZE)
    }

    pub fn with_vram_size(vram_size: u32) -> Self {
        assert!((MIN_VDP_VRAM_SIZE..=MAX_VDP_VRAM_SIZE).contains(&vram_size));
        let vram = Rc::new(RefCell::new(vec![0; vram_size as usize]));
        let vpu = Rc::new(RefCell::new(Vpu::new(Rc::clone(&vram))));
        let sgc = Sgc::new(Rc::clone(&vram));
        let gp0 = Gp0::new(Rc::clone(&vram));
        let pcg = PcgRenderer::new(Rc::clone(&vram));
        let vdp = Self {
            vram,
            gp0,
            pcg,
            regs: VdpRegs::new(),
            state: VdpState {
                tick_count: 0,
                pcg_cursor_blink_tick: 0,
            },
            vpu,
            sgc,
        };
        vdp.gp0.init_clut();
        vdp.pcg.init_clut();
        vdp
    }

    pub fn framebuffer(&self) -> VdpFramebuffer<'_> {
        if !self.regs.display_enable {
            return VdpFramebuffer::Blank;
        }

        let (display_base, display_bytes) = self.vpu.borrow().display_range();
        vram_sync::before_read_cell(&self.vram, display_base, display_bytes);
        let sgc_pixels = if self.sgc.enabled() {
            self.sgc.render_frame()
        } else {
            Vec::new()
        };
        let (sgc_width, sgc_height) = self.sgc.resolution();
        let (vpu_width, vpu_height) = self.vpu.borrow().resolution();
        let hd_bitmap = self.regs.display_mode == DisplayMode::Graphics
            && self.regs.bitmap_color_mode == BitmapColorMode::Palette256Hd;
        let (width, height) =
            if hd_bitmap || sgc_width > VDP_ACTIVE_WIDTH || vpu_width > VDP_ACTIVE_WIDTH {
                (VDP_HD_WIDTH, VDP_HD_HEIGHT)
            } else {
                (VDP_FRAMEBUFFER_WIDTH, VDP_FRAMEBUFFER_HEIGHT)
            };
        let pcg_view = PcgView {
            screen_mode: self.regs.pcg_screen_mode,
            font_bank: self.regs.pcg_font_bank,
            swap_fg_bg: self.regs.pcg_swap_fg_bg,
            cursor_pos_x: self.regs.pcg_cursor_pos_x,
            cursor_pos_y: self.regs.pcg_cursor_pos_y,
            cursor_enable: self.regs.pcg_cursor_enable,
            cursor_lines: self.regs.pcg_cursor_lines,
            cursor_blink_period: self.regs.pcg_cursor_blink_period,
            cursor_blink_tick: self.state.pcg_cursor_blink_tick,
            wide_font_base: self.regs.pcg_wide_font_base,
        };
        match self.regs.display_mode {
            DisplayMode::Graphics => VdpFramebuffer::Graphics {
                vram: self.vram.as_ref(),
                renderer: &self.gp0,
                border_color: self.regs.border_color,
                bitmap_color_mode: self.regs.bitmap_color_mode,
                vpu: self.vpu.as_ref(),
                sgc_pixels,
                sgc_gp: self.sgc.output_gp(),
                base_gp: 0,
                width,
                height,
                sgc_width,
                sgc_height,
                vpu_width,
                vpu_height,
                pcg: &self.pcg,
                pcg_overlay_enable: self.regs.pcg_overlay_enable,
                pcg_view,
                pcg_scroll_x: self.regs.pcg_scroll_x,
                pcg_scroll_y: self.regs.pcg_scroll_y,
                pcg_output_gp: self.regs.pcg_output_gp,
                composed_pixels: OnceLock::new(),
            },
            DisplayMode::PCG => VdpFramebuffer::Pcg {
                vram: self.vram.as_ref(),
                renderer: &self.pcg,
                view: pcg_view,
                scroll_x: self.regs.pcg_scroll_x,
                scroll_y: self.regs.pcg_scroll_y,
                border_color: self.regs.border_color,
                vpu: self.vpu.as_ref(),
                sgc_pixels,
                sgc_gp: self.sgc.output_gp(),
                base_gp: self.regs.pcg_output_gp,
                composed_pixels: OnceLock::new(),
            },
        }
    }

    /// Describes which renderers contribute to each GP in the current VDP setup.
    pub fn compositor_debug_info(&self) -> CompositorDebugInfo {
        let (width, height) = match self.regs.display_mode {
            DisplayMode::Graphics => {
                if self.regs.bitmap_color_mode == BitmapColorMode::Palette256Hd
                    || self.sgc.high_resolution()
                    || self.vpu.borrow().high_resolution()
                {
                    (VDP_HD_WIDTH, VDP_HD_HEIGHT)
                } else {
                    (VDP_FRAMEBUFFER_WIDTH, VDP_FRAMEBUFFER_HEIGHT)
                }
            }
            DisplayMode::PCG => (
                self.regs.pcg_screen_mode.width(),
                self.regs.pcg_screen_mode.height(),
            ),
        };
        let mut gp_components: [Vec<String>; 8] = std::array::from_fn(|_| Vec::new());

        match self.regs.display_mode {
            DisplayMode::Graphics => gp_components[0].push(format!(
                "GP0 image: Graphics Plane (GP0), {}x{} {:?} image",
                GP_WIDTH, GP_HEIGHT, self.regs.bitmap_color_mode
            )),
            DisplayMode::PCG => gp_components[self.regs.pcg_output_gp as usize].push(format!(
                "Base image: PCG text, {}x{} ({} columns x {} rows)",
                width,
                height,
                self.regs.pcg_screen_mode.columns(),
                self.regs.pcg_screen_mode.rows()
            )),
        }

        if self.regs.display_mode == DisplayMode::Graphics && self.regs.pcg_overlay_enable {
            gp_components[self.regs.pcg_output_gp as usize].push(format!(
                "PCG overlay: {}x{} text plane ({} columns x {} rows)",
                self.regs.pcg_screen_mode.width(),
                self.regs.pcg_screen_mode.height(),
                self.regs.pcg_screen_mode.columns(),
                self.regs.pcg_screen_mode.rows()
            ));
        }
        if self.sgc.enabled() {
            let (sgc_width, sgc_height) = self.sgc.resolution();
            gp_components[self.sgc.output_gp() as usize].push(format!(
                "Screen Graphics Controller (SGC): {sgc_width}x{sgc_height} RGBA sprite and command plane"
            ));
        }
        let vpu = self.vpu.borrow();
        let (vpu_width, vpu_height) = vpu.resolution();
        gp_components[vpu.output_gp as usize].push(format!(
            "VPU: {vpu_width}x{vpu_height} RGBA pixel plane (alpha blended)"
        ));

        CompositorDebugInfo {
            display_mode: self.regs.display_mode,
            enabled: self.regs.display_enable,
            width,
            height,
            gp_components,
        }
    }

    pub fn load_pcg_font_from_file<P: AsRef<Path>>(&self, path: P) -> io::Result<()> {
        self.pcg.load_font_file(path)
    }

    /// Upload an in-memory PCG font (one or two 8x8 banks).
    pub fn load_pcg_font_bytes(&self, font_data: &[u8]) -> io::Result<()> {
        self.pcg.load_font_bytes(font_data)
    }

    pub fn load_pcg_font_8x16_from_file<P: AsRef<Path>>(&self, path: P) -> io::Result<()> {
        self.pcg.load_font_8x16_file(path)
    }

    /// Upload an in-memory 8x16 PCG font.
    pub fn load_pcg_font_8x16_bytes(&self, font_data: &[u8]) -> io::Result<()> {
        self.pcg.load_font_8x16_bytes(font_data)
    }

    /// The devices and VRAM behind the debug GUI windows.
    pub fn sgc(&self) -> &Sgc {
        &self.sgc
    }

    pub fn vpu(&self) -> &Rc<RefCell<Vpu>> {
        &self.vpu
    }

    /// Enables the approximate WGSL path for v2 draws (`vpu.gpu` in config.yaml).
    pub fn set_vpu_gpu(&self, enabled: bool) {
        self.vpu.borrow_mut().set_gpu(enabled);
    }

    pub fn set_display_mode(&mut self, mode: DisplayMode) {
        self.regs.display_mode = mode;
    }

    pub fn tick(&mut self) {
        self.sgc.tick();
        self.state.tick_count += 1;
        self.state.pcg_cursor_blink_tick += 1;
    }

    fn reset_state(&mut self) {
        self.regs = VdpRegs::new();
        self.state.tick_count = 0;
        self.state.pcg_cursor_blink_tick = 0;
    }

    fn read_common_register(&self, reg_addr: u32) -> u8 {
        match reg_addr {
            0x00 => self.regs.display_enable as u8,
            0x01 => self.regs.display_mode as u8,
            0x02 => self.regs.status,
            0x03 => self.regs.border_color,
            0x04 => self.regs.bitmap_color_mode as u8,
            _ => 0,
        }
    }

    fn read_sgc_register(&self, reg_addr: u32) -> u8 {
        self.sgc.read_register(reg_addr)
    }
    fn write_sgc_register(&mut self, reg_addr: u32, value: u8) {
        self.sgc.write_register(reg_addr, value);
    }

    fn read_pcg_register(&self, reg_addr: u32) -> u8 {
        match reg_addr {
            0xF000 => (self.regs.display_enable as u8) ^ 1,
            0xF001 => self.regs.pcg_font_bank,
            0xF002 => self.regs.pcg_swap_fg_bg as u8,
            0xF003 => self.regs.pcg_screen_mode as u8,
            0xF004 => self.regs.status,
            0xF005 => self.regs.pcg_cursor_pos_x,
            0xF006 => self.regs.pcg_cursor_pos_y,
            0xF007 => self.regs.pcg_cursor_enable as u8,
            0xF008 => self.regs.pcg_cursor_lines,
            0xF009 => self.regs.pcg_cursor_blink_period,
            0xF00A => self.regs.pcg_output_gp,
            0xF00B => self.regs.pcg_overlay_enable as u8,
            0xF00C => self.regs.pcg_scroll_x as u8,
            0xF00D => (self.regs.pcg_scroll_x >> 8) as u8,
            0xF00E => self.regs.pcg_scroll_y as u8,
            0xF00F => (self.regs.pcg_scroll_y >> 8) as u8,
            0xF010..=0xF013 => (self.regs.pcg_wide_font_base >> ((reg_addr - 0xF010) * 8)) as u8,
            0xFFFF => 0,
            _ => 0,
        }
    }

    fn write_common_register(&mut self, reg_addr: u32, value: u8) {
        match reg_addr {
            0x00 => self.regs.display_enable = (value & 1) != 0,
            0x01 => self.regs.set_display_mode(value),
            0x02 => self.regs.status = value & 1,
            0x03 => self.regs.border_color = value & 0x3F,
            0x04 => self.regs.set_bitmap_color_mode(value),
            _ => {}
        }
    }

    fn write_pcg_register(&mut self, reg_addr: u32, value: u8) {
        if reg_addr == 0xFFFF {
            if value & 1 != 0 {
                self.reset_state();
            }
            return;
        }

        match reg_addr {
            0xF000 => self.regs.display_enable = (value & 1) == 0,
            0xF001 => self.regs.pcg_font_bank = value & 1,
            0xF002 => self.regs.pcg_swap_fg_bg = (value & 1) != 0,
            0xF003 => self.regs.set_pcg_screen_mode(value),
            0xF004 => self.regs.status = value & 1,
            0xF005 => self.regs.pcg_cursor_pos_x = value,
            0xF006 => self.regs.pcg_cursor_pos_y = value,
            0xF007 => self.regs.pcg_cursor_enable = (value & 1) != 0,
            0xF008 => self.regs.pcg_cursor_lines = value,
            0xF009 => self.regs.pcg_cursor_blink_period = value,
            0xF00A => {
                if value < 8 {
                    self.regs.pcg_output_gp = value;
                } else {
                    self.regs.status |= 1;
                }
            }
            0xF00B => self.regs.pcg_overlay_enable = value & 1 != 0,
            0xF00C => {
                self.regs.pcg_scroll_x = (self.regs.pcg_scroll_x & 0xFF00) | value as u16;
            }
            0xF00D => {
                self.regs.pcg_scroll_x = (self.regs.pcg_scroll_x & 0x00FF) | ((value as u16) << 8);
            }
            0xF00E => {
                self.regs.pcg_scroll_y = (self.regs.pcg_scroll_y & 0xFF00) | value as u16;
            }
            0xF00F => {
                self.regs.pcg_scroll_y = (self.regs.pcg_scroll_y & 0x00FF) | ((value as u16) << 8);
            }
            0xF010..=0xF013 => {
                let shift = (reg_addr - 0xF010) * 8;
                self.regs.pcg_wide_font_base =
                    (self.regs.pcg_wide_font_base & !(0xFF << shift)) | ((value as u32) << shift);
            }
            0xFFFF => {
                if value & 1 != 0 {
                    self.reset_state();
                }
            }
            _ => {}
        }
    }
}

#[derive(Clone, Copy)]
enum VdpPort {
    Vram,
    Regs,
    Sgc,
}

struct VdpDevice {
    vdp: Rc<RefCell<Vdp>>,
    port: VdpPort,
    mapped_size: u32,
}

impl VdpDevice {
    fn new(vdp: Rc<RefCell<Vdp>>, port: VdpPort) -> Self {
        let mapped_size = match port {
            VdpPort::Vram => vdp.borrow().vram.borrow().len() as u32,
            VdpPort::Regs => VDP_REG_SIZE,
            VdpPort::Sgc => SGC_MMIO_SIZE,
        };
        Self {
            vdp,
            port,
            mapped_size,
        }
    }
}

impl Device for VdpDevice {
    /// VRAM, VDP and SGC state advance with host frames (`Vdp::tick`), not the
    /// bus clock, and raise no IRQ source. With `gpu_timing` the SGC register
    /// window reads the bus clock (BUSY, FIFO space).
    fn is_timing_insensitive(&self) -> bool {
        !(matches!(self.port, VdpPort::Sgc) && self.vdp.borrow().sgc.timing_enabled())
    }

    fn debug_read(&mut self, addr: u32) -> Option<u8> {
        match self.port {
            VdpPort::Vram => {
                let vdp = self.vdp.borrow();
                vram_sync::before_read_cell(&vdp.vram, addr as usize, 1);
                vdp.vram.borrow().get(addr as usize).copied()
            }
            VdpPort::Regs => {
                let vdp = self.vdp.borrow();
                Some(if addr < 0x0100 {
                    vdp.read_common_register(addr)
                } else if addr >= 0xF000 {
                    vdp.read_pcg_register(addr)
                } else {
                    0
                })
            }
            // SGC register reads have command-interface semantics; leave them unsupported.
            VdpPort::Sgc => None,
        }
    }

    fn read(&mut self, addr: u32) -> u8 {
        match self.port {
            VdpPort::Vram => {
                let vdp = self.vdp.borrow();
                vram_sync::before_read_cell(&vdp.vram, addr as usize, 1);
                vdp.vram.borrow()[addr as usize]
            }
            VdpPort::Sgc => self.vdp.borrow().read_sgc_register(addr),
            VdpPort::Regs => {
                let vdp = self.vdp.borrow();
                if addr < 0x0100 {
                    vdp.read_common_register(addr)
                } else if addr >= 0xF000 {
                    vdp.read_pcg_register(addr)
                } else {
                    0
                }
            }
        }
    }

    fn read_be(&mut self, addr: u32, width: u8) -> u32 {
        if !matches!(self.port, VdpPort::Vram) {
            return (0..u32::from(width)).fold(0, |value, beat| {
                (value << 8) | u32::from(self.read(addr + beat))
            });
        }
        let vdp = self.vdp.borrow();
        let start = addr as usize;
        vram_sync::before_read_cell(&vdp.vram, start, usize::from(width));
        let vram = vdp.vram.borrow();
        vram[start..start + usize::from(width)]
            .iter()
            .fold(0, |value, &byte| (value << 8) | u32::from(byte))
    }

    fn write_be(&mut self, addr: u32, width: u8, value: u32) {
        if !matches!(self.port, VdpPort::Vram) {
            for beat in 0..u32::from(width) {
                self.write(
                    addr + beat,
                    (value >> ((u32::from(width) - 1 - beat) * 8)) as u8,
                );
            }
            return;
        }
        let vdp = self.vdp.borrow_mut();
        let mut vram = vdp.vram.borrow_mut();
        let start = addr as usize;
        vram_sync::before_write(&mut vram, start, usize::from(width));
        let bytes = value.to_be_bytes();
        vram[start..start + usize::from(width)].copy_from_slice(&bytes[4 - usize::from(width)..]);
    }

    fn write(&mut self, addr: u32, value: u8) {
        match self.port {
            VdpPort::Vram => {
                let vdp = self.vdp.borrow_mut();
                let mut vram = vdp.vram.borrow_mut();
                vram_sync::before_write(&mut vram, addr as usize, 1);
                vram[addr as usize] = value;
            }
            VdpPort::Sgc => self.vdp.borrow_mut().write_sgc_register(addr, value),
            VdpPort::Regs => {
                let mut vdp = self.vdp.borrow_mut();
                if addr < 0x0100 {
                    vdp.write_common_register(addr, value);
                } else if addr >= 0xF000 {
                    vdp.write_pcg_register(addr, value);
                }
            }
        }
    }

    fn size(&self) -> u32 {
        self.mapped_size
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::devices::vdp::pcg::PcgScreenMode;

    /// Drawing the text plane by rows gives what sampling each pixel gives.
    #[test]
    fn text_rows_match_pixel_sampling() {
        let mut vdp = Vdp::new();
        {
            let mut state = 1u32;
            for byte in &mut vdp.vram.borrow_mut()[..0x40000] {
                state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                *byte = (state >> 24) as u8;
            }
        }
        vdp.regs.display_enable = true;
        vdp.regs.display_mode = DisplayMode::PCG;
        vdp.regs.pcg_cursor_enable = true;
        vdp.regs.pcg_cursor_pos_x = 3;
        vdp.regs.pcg_cursor_pos_y = 2;
        vdp.regs.pcg_scroll_x = 325;
        vdp.regs.pcg_scroll_y = 499;
        vdp.regs.pcg_wide_font_base = 0x3000;
        for mode in [
            PcgScreenMode::Columns40,
            PcgScreenMode::Columns80,
            PcgScreenMode::Unifont16x16,
            PcgScreenMode::Font8x16,
        ] {
            for swap in [false, true] {
                vdp.regs.pcg_screen_mode = mode;
                vdp.regs.pcg_swap_fg_bg = swap;
                let vpu = vdp.vpu.borrow();
                let frame = vdp.framebuffer();
                let rows = frame.text_only(&vpu).expect("only the text plane is visible");
                let (width, height) = frame.dimensions();
                assert_eq!(rows.len(), width * height);
                for (at, &[r, g, b]) in rows.iter().enumerate() {
                    let sampled = frame.sample_pixel(at % width, at / width, &vpu);
                    assert_eq!((r, g, b), sampled, "{mode:?} at {at}");
                }
            }
        }
    }


    #[test]
    fn framebuffer_dimensions_match_active_area() {
        let vdp = Vdp::new();
        let fb = vdp.framebuffer();

        assert_eq!(
            fb.dimensions(),
            (VDP_FRAMEBUFFER_WIDTH, VDP_FRAMEBUFFER_HEIGHT)
        );
        assert_eq!(fb.get_pixel(0, 0), (0, 0, 0));
    }
    #[test]
    fn maximum_vram_ends_before_pcmram_and_exposes_final_vram_byte() {
        let mut bus = Bus::new();
        let _sgu = crate::devices::sgu::sgu::connect_sgu(&mut bus);
        let vdp = connect_vdp_with_vram_size(&mut bus, MAX_VDP_VRAM_SIZE);
        bus.write_u8(0x17FFFFFF, 0x3C);
        assert_eq!(bus.read_u8(0x17FFFFFF), 0x3C);
        assert_eq!(vdp.borrow().vram.borrow()[0x07FFFFFF], 0x3C);
        bus.write_u8(0x18000000, 0x5A);
        assert_eq!(bus.read_u8(0x18000000), 0x5A);
        let mapped_vram: u32 = bus
            .memory_map()
            .filter(|region| region.name == "VRAM")
            .map(|region| region.size)
            .sum();
        assert_eq!(mapped_vram, MAX_VDP_VRAM_SIZE);
    }

    #[test]
    fn border_color_register_changes_overscan_color() {
        let mut vdp = Vdp::new();
        vdp.write_common_register(0x03, 0x0F);

        let fb = vdp.framebuffer();

        assert_eq!(fb.border_pixel(), (0x00, 0xFF, 0xFF));
        assert_eq!(fb.get_pixel(0, 0), (0, 0, 0));
    }

    fn set_unifont_cell(vdp: &Vdp, index: usize, code_unit: u16) {
        let mut vram = vdp.vram.borrow_mut();
        let text = crate::devices::vdp::pcg::PCG_TEXT_ADDR + index * 2;
        let [high, low] = code_unit.to_be_bytes();
        vram[text] = high;
        vram[text + 1] = low;
        vram[crate::devices::vdp::pcg::PCG_FG_ATTR_ADDR + index] = 1;
        vram[crate::devices::vdp::pcg::PCG_BG_ATTR_ADDR + index] = 2;
    }

    fn mode2_vdp() -> Vdp {
        let mut vdp = Vdp::new();
        vdp.write_common_register(0x01, DisplayMode::PCG as u8);
        vdp.write_pcg_register(0xF003, 2);
        vdp.write_pcg_register(0xF001, 1);
        set_unifont_cell(&vdp, 0, 0x3042);
        let mut vram = vdp.vram.borrow_mut();
        let clut = crate::devices::vdp::pcg::PCG_CLUT_START_ADDR;
        vram[clut + 3..clut + 6].copy_from_slice(&[255, 0, 0]);
        vram[clut + 6..clut + 9].copy_from_slice(&[0, 0, 200]);
        drop(vram);
        vdp
    }

    #[test]
    fn hd_palette_bitmap_is_640_by_480_and_one_to_one() {
        let mut vdp = Vdp::new();
        vdp.write_common_register(0x04, 3);
        assert_eq!(vdp.regs.bitmap_color_mode, BitmapColorMode::Palette256Hd);
        {
            let mut vram = vdp.vram.borrow_mut();
            let clut = CLUT_START_ADDR;
            vram[clut + 3 * 5..clut + 3 * 5 + 3].copy_from_slice(&[1, 2, 3]);
            vram[clut + 3 * 6..clut + 3 * 6 + 3].copy_from_slice(&[4, 5, 6]);
            let base = crate::devices::vdp::gp::PALETTE_HD_BITMAP_START_ADDR;
            vram[base + 639] = 5; // (639, 0)
            vram[base + 479 * 640 + 639] = 6; // last pixel
            vram[base + 1] = 5; // (1, 0)
        }
        let fb = vdp.framebuffer();
        assert_eq!(fb.dimensions(), (640, 480));
        assert_eq!(fb.get_pixel(1, 0), (1, 2, 3));
        assert_eq!(
            fb.get_pixel(0, 0),
            (
                fb.get_pixel(0, 1).0,
                fb.get_pixel(0, 1).1,
                fb.get_pixel(0, 1).2
            )
        );
        assert_eq!(fb.get_pixel(639, 0), (1, 2, 3));
        assert_eq!(fb.get_pixel(639, 479), (4, 5, 6));
        drop(fb);
        vdp.write_common_register(0x04, 4); // invalid: keeps mode 3, sets error
        assert_eq!(vdp.regs.bitmap_color_mode, BitmapColorMode::Palette256Hd);
        vdp.write_common_register(0x04, 0);
        assert_eq!(vdp.framebuffer().dimensions(), (320, 240));
    }

    #[test]
    fn pcg_mode2_framebuffer_is_320_by_240() {
        let vdp = mode2_vdp();
        let fb = vdp.framebuffer();
        assert_eq!(fb.dimensions(), (320, 240));
        assert_eq!(fb.get_pixel(320, 239), (0, 0, 0));
        assert!(vdp.compositor_debug_info().gp_components[0]
            .iter()
            .any(|entry| entry.contains("20 columns x 15 rows")));
    }

    #[test]
    fn pcg_mode2_utf16be_selects_unifont_glyph_and_colors() {
        let vdp = mode2_vdp();
        let fb = vdp.framebuffer();
        assert_eq!(fb.get_pixel(6, 1), (255, 0, 0)); // Jiskan16 あ, row 1 = 0x0200
        assert_eq!(fb.get_pixel(0, 1), (0, 0, 200));
        assert_eq!(fb.get_pixel(9, 7), (255, 0, 0)); // row 7 = 0x3444
        assert_eq!(fb.get_pixel(15, 7), (0, 0, 200));
    }

    #[test]
    fn pcg_mode2_cursor_maps_eight_mask_bits_to_sixteen_rows_at_last_cell() {
        let mut vdp = mode2_vdp();
        set_unifont_cell(&vdp, 299, 0x3042);
        vdp.write_pcg_register(0xF005, 19);
        vdp.write_pcg_register(0xF006, 14);
        vdp.write_pcg_register(0xF007, 1);
        vdp.write_pcg_register(0xF008, 0x7F);
        let fb = vdp.framebuffer();
        assert_eq!(fb.get_pixel(304, 224), (255, 0, 0));
        assert_eq!(fb.get_pixel(304, 225), (255, 0, 0));
        assert_eq!(fb.get_pixel(304, 226), (0, 0, 200));

        let mut vdp = mode2_vdp();
        set_unifont_cell(&vdp, 299, 0x3042);
        vdp.write_pcg_register(0xF005, 19);
        vdp.write_pcg_register(0xF006, 14);
        vdp.write_pcg_register(0xF007, 1);
        vdp.write_pcg_register(0xF008, 0xFE);
        let fb = vdp.framebuffer();
        assert_eq!(fb.get_pixel(319, 239), (255, 0, 0));
    }

    #[test]
    fn pcg_mode2_invalid_mode_retains_mode_and_sets_error_status() {
        let mut vdp = mode2_vdp();
        vdp.write_pcg_register(0xF003, 0x82);
        assert_eq!(vdp.regs.pcg_screen_mode, PcgScreenMode::Unifont16x16);
        assert_eq!(vdp.read_pcg_register(0xF004), 1);
        assert_eq!(vdp.framebuffer().dimensions(), (320, 240));
    }

    #[test]
    fn pcg_mode3_renders_640_by_480_from_dedicated_4k_font_region() {
        let mut vdp = Vdp::new();
        vdp.write_common_register(0x01, DisplayMode::PCG as u8);
        vdp.write_pcg_register(0xF003, 3);
        vdp.write_pcg_register(0xF001, 1); // Ignored by the 8x16 mode.
        {
            let mut vram = vdp.vram.borrow_mut();
            let clut = crate::devices::vdp::pcg::PCG_CLUT_START_ADDR;
            vram[clut + 3..clut + 6].copy_from_slice(&[255, 0, 0]);
            vram[clut + 6..clut + 9].copy_from_slice(&[0, 0, 200]);
            vram[0] = 1;
            vram[crate::devices::vdp::pcg::PCG_FG_ATTR_ADDR] = 1;
            vram[crate::devices::vdp::pcg::PCG_BG_ATTR_ADDR] = 2;
            // The 8x16 mode has its own font region, separate from both 8x8 banks.
            vram[crate::devices::vdp::pcg::PCG_FONT_BANK0_ADDR + 16] = 0x40;
            vram[crate::devices::vdp::pcg::PCG_FONT_BANK1_ADDR + 16] = 0x20;
            vram[crate::devices::vdp::pcg::PCG_FONT_8X16_ADDR + 16] = 0x80;
            vram[crate::devices::vdp::pcg::PCG_FONT_8X16_ADDR + 31] = 0x01;
        }
        let fb = vdp.framebuffer();
        assert_eq!(fb.dimensions(), (640, 480));
        assert_eq!(fb.get_pixel(0, 0), (255, 0, 0));
        assert_eq!(fb.get_pixel(7, 15), (255, 0, 0));
        assert_eq!(fb.get_pixel(1, 0), (0, 0, 200));
        assert_eq!(fb.get_pixel(2, 0), (0, 0, 200));
        assert_eq!(fb.get_pixel(8, 479), (0, 0, 0));

        let mut vdp = Vdp::new();
        vdp.write_common_register(0x01, DisplayMode::PCG as u8);
        vdp.write_pcg_register(0xF003, 3);
        vdp.write_pcg_register(0xF005, 0);
        vdp.write_pcg_register(0xF006, 29);
        vdp.write_pcg_register(0xF007, 1);
        vdp.write_pcg_register(0xF008, 0xFE);
        vdp.vram.borrow_mut()[crate::devices::vdp::pcg::PCG_FG_ATTR_ADDR + 29 * 80] = 63;
        let fb = vdp.framebuffer();
        assert_eq!(fb.get_pixel(0, 476), (0, 0, 0));
        assert_eq!(fb.get_pixel(0, 478), (255, 255, 255));
    }

    #[test]
    fn pcg_mode2_keeps_legacy_mode_dimensions_and_font_banks() {
        let mut vdp = Vdp::new();
        vdp.write_common_register(0x01, DisplayMode::PCG as u8);
        {
            let mut vram = vdp.vram.borrow_mut();
            let clut = crate::devices::vdp::pcg::PCG_CLUT_START_ADDR;
            vram[clut + 3..clut + 6].copy_from_slice(&[255, 0, 0]);
            vram[clut + 6..clut + 9].copy_from_slice(&[0, 0, 200]);
            vram[0] = 1;
            vram[1] = 2;
            vram[crate::devices::vdp::pcg::PCG_FG_ATTR_ADDR] = 1;
            vram[crate::devices::vdp::pcg::PCG_BG_ATTR_ADDR] = 2;
            vram[crate::devices::vdp::pcg::PCG_FG_ATTR_ADDR + 1] = 1;
            vram[crate::devices::vdp::pcg::PCG_BG_ATTR_ADDR + 1] = 2;
            vram[crate::devices::vdp::pcg::PCG_FONT_BANK0_ADDR + 8] = 0x80;
            vram[crate::devices::vdp::pcg::PCG_FONT_BANK1_ADDR + 8] = 0x40;
            vram[crate::devices::vdp::pcg::PCG_FONT_BANK1_ADDR + 16] = 0x80;
        }
        vdp.write_pcg_register(0xF003, 0);
        assert_eq!(vdp.framebuffer().dimensions(), (320, 240));
        assert_eq!(vdp.framebuffer().get_pixel(0, 0), (255, 0, 0));
        vdp.write_pcg_register(0xF001, 1);
        assert_eq!(vdp.framebuffer().get_pixel(1, 0), (255, 0, 0));
        vdp.write_pcg_register(0xF003, 1);
        assert_eq!(vdp.framebuffer().dimensions(), (640, 240));
        assert_eq!(vdp.framebuffer().get_pixel(8, 0), (255, 0, 0));
        assert_eq!(vdp.framebuffer().get_pixel(9, 0), (0, 0, 200));
    }

    #[test]
    fn high_resolution_providers_switch_graphics_framebuffer_to_640x480() {
        let mut vdp = Vdp::new();
        {
            let mut vram = vdp.vram.borrow_mut();
            let clut = CLUT_START_ADDR + CLUT_ENTRY_SIZE;
            vram[clut..clut + 3].copy_from_slice(&[10, 20, 30]);
            vram[1] = 1;
        }
        vdp.vpu.borrow_mut().set_high_resolution(true);
        let fb = vdp.framebuffer();
        assert_eq!(fb.dimensions(), (640, 480));
        // The 320x240 GP0 bitmap repeats each pixel while the VPU is native.
        assert_eq!(fb.get_pixel(2, 0), (10, 20, 30));
        assert_eq!(fb.get_pixel(3, 0), (10, 20, 30));
        assert_eq!(fb.get_pixel(4, 0), (0, 0, 0));
        assert_eq!(fb.get_pixel(600, 450), (0, 0, 0));

        vdp.write_sgc_register(0x1f, 1);
        vdp.write_sgc_register(0x07, 1);
        for word in [0x0100_0001u32, 0x1100_0000, 600, 450, 602, 452] {
            for (lane, byte) in word.to_be_bytes().into_iter().enumerate() {
                vdp.write_sgc_register(0x20 + lane as u32, byte);
            }
        }
        vdp.tick();
        let fb = vdp.framebuffer();
        assert_eq!(fb.dimensions(), (640, 480));
        assert_eq!(fb.get_pixel(600, 450), (10, 20, 30));
    }

    #[test]
    fn vpu_and_sgc_resolution_registers_are_guest_visible() {
        let mut bus = Bus::new();
        let vdp = connect_vdp(&mut bus);
        bus.write_u8(VPU_MMIO_BASE + 0x1b, 1);
        assert_eq!(bus.read_u8(VPU_MMIO_BASE + 0x1b), 1);
        assert_eq!(vdp.borrow().framebuffer().dimensions(), (640, 480));
        bus.write_u8(VPU_MMIO_BASE + 0x1b, 2);
        assert_ne!(bus.read_u8(VPU_MMIO_BASE + 7) & 0x08, 0);
        assert_eq!(bus.read_u8(VPU_MMIO_BASE + 0x1b), 1);

        bus.write_u8(SGC_MMIO_BASE + 0x1f, 1);
        assert_eq!(bus.read_u8(SGC_MMIO_BASE + 0x1f), 1);
        bus.write_u8(SGC_MMIO_BASE + 0x1f, 2);
        assert_ne!(bus.read_u8(SGC_MMIO_BASE + 0x0b) & 0x02, 0);
        assert_eq!(bus.read_u8(SGC_MMIO_BASE + 0x1f), 1);

        // Soft reset restores the standard 320x240 mode.
        bus.write_u8(VPU_MMIO_BASE + 0x0b, 4);
        bus.write_u8(SGC_MMIO_BASE + 0x07, 2);
        assert_eq!(bus.read_u8(VPU_MMIO_BASE + 0x1b), 0);
        assert_eq!(bus.read_u8(SGC_MMIO_BASE + 0x1f), 0);
        assert_eq!(vdp.borrow().framebuffer().dimensions(), (320, 240));
    }

    #[test]
    fn vpu_display_base_is_a_guest_visible_word_register() {
        let mut bus = Bus::new();
        let vdp = connect_vdp(&mut bus);
        bus.write_u32_be(VPU_MMIO_BASE + 0x1c, 0x0070_0000);
        assert_eq!(bus.read_u32_be(VPU_MMIO_BASE + 0x1c), 0x0070_0000);
        bus.write_u32_be(VDP_VRAM_BASE + 0x70_0000, 0x0102_03ff);
        assert_eq!(vdp.borrow().framebuffer().get_pixel(0, 0), (1, 2, 3));
    }

    #[test]
    fn vpu_fifo_word_from_a_32bit_store_executes() {
        let mut bus = Bus::new();
        let vdp = connect_vdp(&mut bus);
        for word in [0x0400_0003u32, 1, 0xFF00_0000, 0] {
            bus.write_u32_be(VPU_MMIO_BASE + 0x2C, word);
        }
        let (r, g, b, _) = vdp.borrow().vpu.borrow().pixel(1, 1);
        assert_eq!((r, g, b), (255, 0, 0));
        assert_eq!(vdp.borrow().vpu.borrow().status & (1 << 3), 0);
    }

    #[test]
    fn sgc_fifo_rect_is_composited_on_its_selected_graphics_plane() {
        let mut vdp = Vdp::new();
        vdp.vram.borrow_mut()[CLUT_START_ADDR + 3..CLUT_START_ADDR + 6]
            .copy_from_slice(&[240, 20, 10]);
        vdp.write_sgc_register(0x07, 1);
        for word in [0x0100_0001u32, 0x1100_0000, 2, 3, 4, 5] {
            for (lane, byte) in word.to_be_bytes().into_iter().enumerate() {
                vdp.write_sgc_register(0x20 + lane as u32, byte);
            }
        }

        vdp.tick();
        let framebuffer = vdp.framebuffer();
        assert_eq!(framebuffer.get_pixel(2, 3), (240, 20, 10));
        assert_eq!(framebuffer.get_pixel(3, 4), (240, 20, 10));
        assert_eq!(framebuffer.get_pixel(4, 4), (0, 0, 0));
    }

    fn gpu_bus(timing: bool) -> Bus {
        let mut bus = Bus::new();
        connect_vdp_with_timing(&mut bus, DEFAULT_VDP_VRAM_SIZE, timing);
        bus.write_u8(SGC_MMIO_BASE + 0x07, 1);
        bus
    }

    fn sgc_push(bus: &mut Bus, words: &[u32]) {
        for word in words {
            for (lane, byte) in word.to_be_bytes().into_iter().enumerate() {
                bus.write_u8(SGC_MMIO_BASE + 0x20 + lane as u32, byte);
            }
        }
    }

    fn sgc_busy(bus: &mut Bus) -> bool {
        bus.read_u8(SGC_MMIO_BASE + 0x0b) & 1 != 0
    }

    fn sgc_fifo_depth(bus: &mut Bus) -> u32 {
        bus.read_u32_be(SGC_MMIO_BASE + 0x24) >> 16
    }

    const SET_COLOR: u32 = 0x0100_0001;
    const RECT_100X50: [u32; 5] = [0x1100_0000, 0, 0, 100, 50];

    #[test]
    fn sgc_without_gpu_timing_finishes_a_command_in_zero_time() {
        let mut bus = gpu_bus(false);
        sgc_push(&mut bus, &[SET_COLOR]);
        sgc_push(&mut bus, &RECT_100X50);
        assert!(!sgc_busy(&mut bus));
        assert_eq!(sgc_fifo_depth(&mut bus), 0);
    }

    #[test]
    fn sgc_is_busy_for_the_rtl_cycle_count_of_a_rectangle() {
        let mut bus = gpu_bus(true);
        sgc_push(&mut bus, &[SET_COLOR]);
        sgc_push(&mut bus, &RECT_100X50);
        // SET_COLOR 2 cycles, then 17 + 100 * 50 for the rectangle.
        let total = 2 + 17 + 100 * 50;
        assert!(sgc_busy(&mut bus));
        bus.advance_system_cycles(total - 1);
        assert!(sgc_busy(&mut bus));
        bus.advance_system_cycles(1);
        assert!(!sgc_busy(&mut bus));
        // The pixels were drawn at once; timing only hides when the engine is free.
        assert_eq!(
            bus.read_u8(
                VDP_VRAM_BASE + crate::devices::sgc::sgc::SGC_DEFAULT_SURFACE_BASE + 3
            ),
            255
        );
    }

    #[test]
    fn sgc_fifo_counts_commands_that_have_not_started() {
        let mut bus = gpu_bus(true);
        sgc_push(&mut bus, &[SET_COLOR]);
        for _ in 0..3 {
            sgc_push(&mut bus, &RECT_100X50);
        }
        // SET_COLOR runs at once; the three rectangles wait behind it.
        assert_eq!(sgc_fifo_depth(&mut bus), 15);
        bus.advance_system_cycles(2);
        assert_eq!(sgc_fifo_depth(&mut bus), 10);
        bus.advance_system_cycles(17 + 5000);
        assert_eq!(sgc_fifo_depth(&mut bus), 5);
        bus.advance_system_cycles(2 * (17 + 5000));
        assert_eq!(sgc_fifo_depth(&mut bus), 0);
        assert!(!sgc_busy(&mut bus));
    }

    #[test]
    fn sgc_fifo_overflows_when_the_engine_cannot_keep_up() {
        let mut bus = gpu_bus(true);
        sgc_push(&mut bus, &[SET_COLOR]);
        for _ in 0..60 {
            sgc_push(&mut bus, &RECT_100X50);
        }
        assert_eq!(bus.read_u8(SGC_MMIO_BASE + 0x0b) & 0x08, 0x08);
        assert!(sgc_fifo_depth(&mut bus) <= 256);
        // FIFO_CLEAR drops the queue and the command in flight.
        bus.write_u8(SGC_MMIO_BASE + 0x2b, 1);
        assert_eq!(sgc_fifo_depth(&mut bus), 0);
        assert!(!sgc_busy(&mut bus));
    }

    fn vpu_push(bus: &mut Bus, words: &[u32]) {
        for word in words {
            bus.write_u32_be(VPU_MMIO_BASE + 0x2c, *word);
        }
    }

    fn vpu_busy(bus: &mut Bus) -> bool {
        bus.read_u8(VPU_MMIO_BASE + 7) & 1 != 0
    }

    #[test]
    fn vpu_flat_triangle_is_busy_for_setup_scan_and_shading() {
        let mut bus = gpu_bus(true);
        let triangle = [
            0x1200_000b, 0, 0, 0, 10, 0, 0, 0, 10, 0, 0x00ff_0000, 255,
        ];
        vpu_push(&mut bus, &triangle);
        // Pixel centres: a 10 x 10 bounding box, 45 covered pixels (the
        // hypotenuse is neither a top nor a left edge).
        let total = crate::devices::gpu_timing::vpu_raster_cycles(
            crate::devices::gpu_timing::PixelShader::Flat,
            100,
            45,
        );
        assert!(vpu_busy(&mut bus));
        bus.advance_system_cycles(total - 1);
        assert!(vpu_busy(&mut bus));
        bus.advance_system_cycles(1);
        assert!(!vpu_busy(&mut bus));
    }

    #[test]
    fn vpu_commands_queue_behind_the_running_one() {
        let mut bus = gpu_bus(true);
        let nop = [0x7f00_0000u32];
        let triangle = [
            0x1200_000b, 0, 0, 0, 10, 0, 0, 0, 10, 0, 0x00ff_0000, 255,
        ];
        vpu_push(&mut bus, &triangle);
        vpu_push(&mut bus, &triangle);
        assert_eq!(bus.read_u32_be(VPU_MMIO_BASE + 0x0c), 12);
        vpu_push(&mut bus, &nop);
        assert_eq!(bus.read_u32_be(VPU_MMIO_BASE + 0x0c), 13);
        bus.advance_system_cycles(1_000_000);
        assert_eq!(bus.read_u32_be(VPU_MMIO_BASE + 0x0c), 0);
        assert!(!vpu_busy(&mut bus));
    }

    #[test]
    fn vpu_without_gpu_timing_is_never_busy() {
        let mut bus = gpu_bus(false);
        vpu_push(
            &mut bus,
            &[0x1200_000b, 0, 0, 0, 10, 0, 0, 0, 10, 0, 0x00ff_0000, 255],
        );
        assert!(!vpu_busy(&mut bus));
    }
}

pub fn connect_vdp(bus: &mut Bus) -> Rc<RefCell<Vdp>> {
    connect_vdp_with_vram_size(bus, DEFAULT_VDP_VRAM_SIZE)
}

pub fn connect_vdp_with_vram_size(bus: &mut Bus, vram_size: u32) -> Rc<RefCell<Vdp>> {
    connect_vdp_with_timing(bus, vram_size, false)
}

/// `connect_vdp_with_vram_size`; with `gpu_timing` the SGC and VPU charge the
/// cycle counts measured on the RTL (see `devices::gpu_timing`).
pub fn connect_vdp_with_timing(
    bus: &mut Bus,
    vram_size: u32,
    gpu_timing: bool,
) -> Rc<RefCell<Vdp>> {
    let vdp = Rc::new(RefCell::new(Vdp::with_vram_size(vram_size)));
    if gpu_timing {
        let mut vdp = vdp.borrow_mut();
        vdp.sgc.enable_timing(bus.cycle_clock());
        vdp.vpu.borrow_mut().enable_timing(bus.cycle_clock());
    }
    let vpu = Rc::clone(&vdp.borrow().vpu);
    bus.add_device(
        VDP_VRAM_BASE,
        "VRAM",
        Box::new(VdpDevice::new(Rc::clone(&vdp), VdpPort::Vram)),
    );
    bus.add_device(
        VDP_REG_BASE,
        "VDP MMIO",
        Box::new(VdpDevice::new(Rc::clone(&vdp), VdpPort::Regs)),
    );
    bus.add_device(
        SGC_MMIO_BASE,
        "SGC MMIO",
        Box::new(VdpDevice::new(Rc::clone(&vdp), VdpPort::Sgc)),
    );
    bus.add_device(
        VPU_MMIO_BASE,
        "VPU MMIO",
        Box::new(VpuRegisterDevice::new(vpu)),
    );
    vdp
}

struct VpuRegisterDevice(Rc<RefCell<Vpu>>);
impl VpuRegisterDevice {
    fn new(vpu: Rc<RefCell<Vpu>>) -> Self {
        Self(vpu)
    }
}
impl Device for VpuRegisterDevice {
    /// VPU commands run synchronously on write; no IRQ or DMA coupling. With
    /// `gpu_timing` BUSY and the FIFO depth read the bus clock.
    fn is_timing_insensitive(&self) -> bool {
        !self.0.borrow().timing_enabled()
    }

    fn debug_read(&mut self, addr: u32) -> Option<u8> {
        let reg = addr & !3;
        let shift = (3 - (addr & 3)) * 8;
        let v = self.0.borrow();
        Some(match reg {
            0 => (0x5650_5531u32 >> shift) as u8,
            4 => (v.status_now() >> shift) as u8,
            0x0c => (v.fifo_depth() >> shift) as u8,
            0x10 => (4096u32 >> shift) as u8,
            0x14 => ((v.output_gp as u32) >> shift) as u8,
            0x18 => ((v.high_resolution() as u32) >> shift) as u8,
            0x1c => (v.display_base() >> shift) as u8,
            0x20 => (crate::devices::vpu::vpu::VPU_CAPS >> shift) as u8,
            0x24 => (crate::devices::vpu::vpu::VPU_LIMITS >> shift) as u8,
            _ => 0,
        })
    }

    fn read(&mut self, addr: u32) -> u8 {
        let reg = addr & !3;
        let shift = (3 - (addr & 3)) * 8;
        let v = self.0.borrow();
        match reg {
            0 => (0x5650_5531u32 >> shift) as u8,
            4 => (v.status_now() >> shift) as u8,
            0x0c => (v.fifo_depth() >> shift) as u8,
            0x10 => (4096u32 >> shift) as u8,
            0x14 => (v.output_gp as u32 >> shift) as u8,
            0x18 => (v.high_resolution() as u32 >> shift) as u8,
            0x1c => (v.display_base() >> shift) as u8,
            0x20 => (crate::devices::vpu::vpu::VPU_CAPS >> shift) as u8,
            0x24 => (crate::devices::vpu::vpu::VPU_LIMITS >> shift) as u8,
            _ => 0,
        }
    }
    fn write(&mut self, addr: u32, value: u8) {
        let reg = addr & !3;
        let shift = (3 - (addr & 3)) * 8;
        let mut v = self.0.borrow_mut();
        match reg {
            4 => v.status &= !((value as u32) << shift),
            8 if shift == 0 && value & 2 != 0 => {
                v.reset_timing();
                v.fifo.clear();
                v.command.clear();
                v.expected = None;
                v.status = 0;
                v.write_latch = 0;
                v.write_mask = 0;
            }
            8 if shift == 0 && value & 4 != 0 => {
                v.reset_timing();
                v.fifo.clear();
                v.command.clear();
                v.expected = None;
                v.status = 0;
                v.write_latch = 0;
                v.write_mask = 0;
                v.reset_display();
                v.reset_state();
            }
            0x14 if shift == 0 => {
                if value < 8 {
                    v.output_gp = value;
                } else {
                    v.status |= 1 << 3;
                }
            }
            0x18 if shift == 0 => match value {
                0 | 1 => v.set_high_resolution(value != 0),
                _ => v.status |= 1 << 3,
            },
            0x1c => v.write_display_base(addr & 3, value),
            0x2c if shift == 0 => {
                /* The last byte of a 32-bit store; the first three set bits 0..2. */
                if v.write_mask == 0x07 {
                    let word = v.write_latch | value as u32;
                    v.write_latch = 0;
                    v.write_mask = 0;
                    v.push(word);
                } else {
                    v.status |= 1 << 3;
                }
            }
            0x2c => {
                let byte = (3 - shift / 8) as u8;
                v.write_latch = (v.write_latch & !(0xff << shift)) | ((value as u32) << shift);
                v.write_mask |= 1 << byte;
            }
            _ => {}
        }
    }
    fn size(&self) -> u32 {
        VPU_MMIO_SIZE
    }
}
