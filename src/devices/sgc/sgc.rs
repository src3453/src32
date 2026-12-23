//! Screen graphics controller: sprite rasterizer and FIFO-driven 2D renderer.

use std::cell::{Cell, RefCell};
use std::collections::VecDeque;
use std::rc::Rc;

use crate::devices::gpu_timing::{ClipBox, CommandTimer, sgc_command_cycles};

use crate::devices::vpu::vram_sync;
use crate::devices::vdp::chr_rom::{lookup_row, UNIFONT_BMP_ROM};

pub const SGC_MMIO_BASE: u32 = 0x8001_0000;
pub const SGC_MMIO_SIZE: u32 = 0x1_0000;
pub const SGC_MAX_SPRITES: usize = 256;
const ENTRY_SIZE: usize = 16;
/// The SAT must lie in the first 4 MiB of VRAM (spec_SGC §8).
const SAT_LIMIT: usize = 0x40_0000;
/// Reset-time command surface as a VRAM byte offset (spec_SGC §6).
pub const SGC_DEFAULT_SURFACE_BASE: u32 = 0x65_8000;
const CLUT_START: usize = 0x12_c00;
const FRAME_WIDTH: i32 = 320;
const FRAME_HEIGHT: i32 = 240;
const HD_FRAME_WIDTH: i32 = 640;
const HD_FRAME_HEIGHT: i32 = 480;
#[cfg(test)]
const FRAME_PIXELS: usize = (FRAME_WIDTH * FRAME_HEIGHT) as usize;
const HD_FRAME_PIXELS: usize = (HD_FRAME_WIDTH * HD_FRAME_HEIGHT) as usize;
const FIFO_CAPACITY: usize = 256;

const STATUS_BUSY: u32 = 1 << 0;
const STATUS_INVALID_CONFIG: u32 = 1 << 1;
const STATUS_INVALID_SPRITE: u32 = 1 << 2;
const STATUS_FIFO_FULL: u32 = 1 << 3;
const STATUS_FIFO_ERROR: u32 = 1 << 4;

const OP_SET_COLOR: u8 = 0x01;
const OP_LINE: u8 = 0x10;
const OP_RECT: u8 = 0x11;
const OP_TRIANGLE: u8 = 0x12;
const OP_GLYPH: u8 = 0x13;
const OP_SCREEN_FILL: u8 = 0x14;
const OP_ELLIPSE: u8 = 0x15;
const OP_FILL_ELLIPSE: u8 = 0x16;
const OP_BLIT: u8 = 0x17;
const OP_NOP: u8 = 0xff;

mod debug;
pub use debug::{SgcSnapshot, SgcSprite, opcode_name};

pub struct Sgc {
    vram: Rc<RefCell<Vec<u8>>>,
    /// Executed commands for the debug GUI; `None` unless capture is on.
    log: RefCell<Option<crate::devices::debug::CommandLog>>,
    /// A command is executing, so an error belongs to the last log entry.
    executing: Cell<bool>,
    enabled: bool,
    sat_base: u32,
    sprite_count: u32,
    output_gp: u8,
    status: Cell<u32>,
    fifo: RefCell<VecDeque<u32>>,
    fifo_write_latch: u32,
    fifo_write_mask: u8,
    color_index: Cell<u8>,
    hi_res: bool,
    /// VRAM byte offset of the RGBA8888 surface the FIFO draws into (SURFACE_BASE).
    surface_base: u32,
    /// VRAM byte offset of the surface composited to the screen (DISPLAY_BASE).
    display_base: u32,
    /// SURFACE_FORMAT: false = RGBA8888, true = INDEX8 (0 transparent).
    index8: bool,
    /// SURFACE_WIDTH / SURFACE_HEIGHT / SURFACE_STRIDE (0 = default) and the clip rectangle.
    surface_width: u32,
    surface_height: u32,
    surface_stride: u32,
    clip_min: u32,
    clip_max: u32,
    /// RTL cycle accounting (`gpu_timing: rtl`); `None` runs commands in zero time.
    timer: Option<CommandTimer>,
}

impl Sgc {
    pub fn new(vram: Rc<RefCell<Vec<u8>>>) -> Self {
        Self {
            vram,
            enabled: false,
            sat_base: 0,
            sprite_count: 0,
            output_gp: 1,
            status: Cell::new(0),
            fifo: RefCell::new(VecDeque::with_capacity(FIFO_CAPACITY)),
            log: RefCell::new(None),
            executing: Cell::new(false),
            fifo_write_latch: 0,
            fifo_write_mask: 0,
            color_index: Cell::new(0),
            hi_res: false,
            surface_base: SGC_DEFAULT_SURFACE_BASE,
            display_base: SGC_DEFAULT_SURFACE_BASE,
            index8: false,
            surface_width: 0,
            surface_height: 0,
            surface_stride: 0,
            clip_min: 0,
            clip_max: u32::MAX,
            timer: None,
        }
    }

    /// Charge every command the cycles the RTL needs, on the bus clock.
    pub fn enable_timing(&mut self, clock: Rc<Cell<u64>>) {
        self.timer = Some(CommandTimer::new(clock));
    }

    pub(crate) fn timing_enabled(&self) -> bool {
        self.timer.is_some()
    }

    /// FIFO words visible to the guest: the partial command plus the commands that have not started.
    fn fifo_depth(&self) -> u32 {
        self.fifo.borrow().len() as u32 + self.timer.as_ref().map_or(0, |t| t.queued_words())
    }

    /// Native plane size selected by the RESOLUTION register.
    pub fn resolution(&self) -> (usize, usize) {
        if self.hi_res {
            (HD_FRAME_WIDTH as usize, HD_FRAME_HEIGHT as usize)
        } else {
            (FRAME_WIDTH as usize, FRAME_HEIGHT as usize)
        }
    }

    pub fn high_resolution(&self) -> bool {
        self.hi_res
    }

    fn frame_width(&self) -> i32 {
        if self.hi_res {
            HD_FRAME_WIDTH
        } else {
            FRAME_WIDTH
        }
    }

    fn frame_height(&self) -> i32 {
        if self.hi_res {
            HD_FRAME_HEIGHT
        } else {
            FRAME_HEIGHT
        }
    }

    /// Existing pixels cannot be mapped between coordinate systems, so a mode
    /// change clears both the draw and the display surface.
    fn set_high_resolution(&mut self, hi_res: bool) {
        if self.hi_res == hi_res {
            return;
        }
        self.hi_res = hi_res;
        self.clear_surface();
    }

    /// Byte range of the surface at `base`, or `None` if it is not 4-byte
    /// aligned or does not fit in VRAM.
    fn surface_range(&self, base: u32, vram_len: usize) -> Option<std::ops::Range<usize>> {
        let start = base as usize;
        let bytes = (self.frame_width() * self.frame_height()) as usize * self.bytes_per_pixel();
        let end = start.checked_add(bytes)?;
        (start % 4 == 0 && end <= vram_len).then_some(start..end)
    }

    /// (width, height, stride) of the command surface in pixels.
    fn draw_geometry(&self) -> (i32, i32, i32) {
        let width = if self.surface_width != 0 {
            self.surface_width as i32
        } else {
            self.frame_width()
        };
        let height = if self.surface_height != 0 {
            self.surface_height as i32
        } else {
            self.frame_height()
        };
        let stride = if self.surface_stride != 0 {
            self.surface_stride as i32
        } else {
            width
        };
        (width, height, stride)
    }

    /// Whether the command surface geometry is consistent (stride covers the width).
    fn draw_geometry_valid(&self) -> bool {
        let (width, _, stride) = self.draw_geometry();
        stride >= width
    }

    /// The effective clip: CLIP_MIN..CLIP_MAX intersected with the surface.
    fn clip(&self) -> Clip {
        let (width, height, stride) = self.draw_geometry();
        Clip {
            stride,
            x0: ((self.clip_min & 0xffff) as i32).min(width),
            y0: ((self.clip_min >> 16) as i32).min(height),
            x1: ((self.clip_max & 0xffff) as i32).min(width),
            y1: ((self.clip_max >> 16) as i32).min(height),
        }
    }

    /// Byte range of the command surface, or `None` if the geometry is
    /// invalid, unaligned, or outside VRAM.
    fn draw_range(&self, vram_len: usize) -> Option<std::ops::Range<usize>> {
        if !self.draw_geometry_valid() {
            return None;
        }
        let (_, height, stride) = self.draw_geometry();
        let start = self.surface_base as usize;
        let end = start.checked_add((stride * height) as usize * self.bytes_per_pixel())?;
        (start % 4 == 0 && end <= vram_len).then_some(start..end)
    }

    fn bytes_per_pixel(&self) -> usize {
        if self.index8 {
            1
        } else {
            4
        }
    }

    fn set_index8(&mut self, index8: bool) {
        if self.index8 == index8 {
            return;
        }
        self.index8 = index8;
        self.clear_surface();
    }

    fn clear_surface(&self) {
        let mut vram = self.vram.borrow_mut();
        if let Some(range) = self.draw_range(vram.len()) {
            vram_sync::before_write(&mut vram, range.start, range.len());
            vram[range].fill(0);
        }
        if let Some(range) = self.surface_range(self.display_base, vram.len()) {
            vram_sync::before_write(&mut vram, range.start, range.len());
            vram[range].fill(0);
        }
    }

    pub fn output_gp(&self) -> u8 {
        self.output_gp
    }

    pub fn enabled(&self) -> bool {
        self.enabled
    }

    pub fn tick(&self) {
        if self.enabled {
            self.execute_fifo();
        }
    }

    /// Rasterizes enabled sprites over the persistent FIFO command plane.
    pub fn render_frame(&self) -> Vec<[u8; 4]> {
        if !self.enabled {
            return Vec::new();
        }
        let frame_width = self.frame_width();
        let frame_height = self.frame_height();
        let count = self.sprite_count as usize;
        let sat_start = self.sat_base as usize;
        let sat_end = sat_start.checked_add(count.saturating_mul(ENTRY_SIZE));
        let valid_sat = sat_start & 15 == 0
            && count <= SGC_MAX_SPRITES
            && sat_end.is_some_and(|end| end <= SAT_LIMIT);
        if !valid_sat {
            self.set_error(STATUS_INVALID_CONFIG);
        }
        let display_bytes = (frame_width * frame_height) as usize * self.bytes_per_pixel();
        vram_sync::before_read_cell(&self.vram, self.display_base as usize, display_bytes);
        let vram = self.vram.borrow();
        let mut output = vec![[0, 0, 0, 0]; (frame_width * frame_height) as usize];
        if valid_sat && count != 0 {
            let mut order: Vec<(u8, usize)> = (0..count)
                .map(|i| (vram[sat_start + i * ENTRY_SIZE + 11], i))
                .collect();
            order.sort_unstable();
            for (_, index) in order {
                let entry =
                    &vram[sat_start + index * ENTRY_SIZE..sat_start + (index + 1) * ENTRY_SIZE];
                let flags = entry[14];
                if flags & 1 == 0 {
                    continue;
                }
                let width = entry[4] as usize;
                let height = entry[5] as usize;
                let sx = entry[12] as usize;
                let sy = entry[13] as usize;
                if width == 0
                    || width > 64
                    || height == 0
                    || height > 64
                    || !(1..=4).contains(&sx)
                    || !(1..=4).contains(&sy)
                    || flags & !7 != 0
                    || entry[15] != 0
                {
                    self.set_error(STATUS_INVALID_SPRITE);
                    continue;
                }
                let pattern = u32::from_be_bytes([entry[6], entry[7], entry[8], entry[9]]) as usize;
                let pixel_count = width * height;
                let byte_count = pixel_count.div_ceil(2);
                let Some(pattern_end) = pattern.checked_add(byte_count) else {
                    self.set_error(STATUS_INVALID_SPRITE);
                    continue;
                };
                if pattern_end > vram.len() {
                    self.set_error(STATUS_INVALID_SPRITE);
                    continue;
                }

                let x0 = i16::from_be_bytes([entry[0], entry[1]]) as i32;
                let y0 = i16::from_be_bytes([entry[2], entry[3]]) as i32;
                let palette = entry[10] & 0x3f;
                for dy in 0..height * sy {
                    let y = y0 + dy as i32;
                    if !(0..frame_height).contains(&y) {
                        continue;
                    }
                    let source_y = dy / sy;
                    let source_y = if flags & 4 != 0 {
                        height - 1 - source_y
                    } else {
                        source_y
                    };
                    for dx in 0..width * sx {
                        let x = x0 + dx as i32;
                        if !(0..frame_width).contains(&x) {
                            continue;
                        }
                        let source_x = dx / sx;
                        let source_x = if flags & 2 != 0 {
                            width - 1 - source_x
                        } else {
                            source_x
                        };
                        let texel_index = source_y * width + source_x;
                        let packed = vram[pattern + texel_index / 2];
                        let color_index = if texel_index & 1 == 0 {
                            packed >> 4
                        } else {
                            packed & 0x0f
                        };
                        if color_index == 0 {
                            continue;
                        }
                        let clut =
                            CLUT_START + ((palette as usize + color_index as usize) & 0x3f) * 3;
                        output[y as usize * frame_width as usize + x as usize] =
                            [vram[clut], vram[clut + 1], vram[clut + 2], 255];
                    }
                }
            }
        }

        let Some(range) = self.surface_range(self.display_base, vram.len()) else {
            self.set_error(STATUS_INVALID_CONFIG);
            return output;
        };
        if self.index8 {
            for (out, &index) in output.iter_mut().zip(&vram[range]) {
                if index != 0 {
                    let clut = CLUT_START + index as usize * 3;
                    *out = [vram[clut], vram[clut + 1], vram[clut + 2], 255];
                }
            }
        } else {
            for (out, src) in output.iter_mut().zip(vram[range].chunks_exact(4)) {
                if src[3] != 0 {
                    *out = [src[0], src[1], src[2], src[3]];
                }
            }
        }
        output
    }

    fn execute_fifo(&self) {
        let mut fifo = self.fifo.borrow_mut();
        let mut vram = self.vram.borrow_mut();
        let range = self.draw_range(vram.len());
        if let (Some(range), false) = (&range, fifo.is_empty()) {
            vram_sync::before_write(&mut vram, range.start, range.len());
        }
        // With an invalid SURFACE_BASE the commands are consumed and their
        // pixels are discarded.
        let mut discarded = Vec::new();
        if range.is_none() && !fifo.is_empty() {
            self.set_error(STATUS_INVALID_CONFIG);
            let (_, height, stride) = self.draw_geometry();
            discarded = vec![0; (stride.max(0) * height) as usize * self.bytes_per_pixel()];
        }
        loop {
            self.executing.set(false);
            let Some(&header) = fifo.front() else { break };
            let opcode = (header >> 24) as u8;
            let length = match opcode {
                OP_SET_COLOR | OP_SCREEN_FILL | OP_NOP => 1,
                OP_LINE | OP_RECT | OP_ELLIPSE | OP_FILL_ELLIPSE => 5,
                OP_TRIANGLE => 7,
                OP_GLYPH => 4,
                OP_BLIT => 6,
                _ => 1,
            };
            if fifo.len() < length {
                break;
            }
            let mut words = [0u32; 7];
            for word in words.iter_mut().take(length) {
                *word = fifo.pop_front().expect("FIFO length checked");
            }
            if let Some(timer) = &self.timer {
                let clip = self.clip();
                let bounds = ClipBox {
                    x0: clip.x0,
                    y0: clip.y0,
                    x1: clip.x1,
                    y1: clip.y1,
                };
                timer.schedule(length as u32, sgc_command_cycles(&words[..length], bounds));
            }
            if let Some(log) = self.log.borrow_mut().as_mut() {
                log.push(opcode, &words[..length], true);
                self.executing.set(true);
            }
            match opcode {
                OP_SET_COLOR => {
                    let reserved = if self.index8 { 0x00ff_ff00 } else { 0x00ff_ffc0 };
                    if header & reserved != 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                    } else {
                        self.color_index.set(header as u8 & if self.index8 { 0xff } else { 0x3f });
                    }
                }
                OP_SCREEN_FILL => {
                    if header & 0x00ff_ffff != 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                    } else {
                        self.paint(&mut vram, &range, &mut discarded, Paint::Fill);
                    }
                }
                OP_LINE | OP_RECT => {
                    if header & 0x00ff_ffff != 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let Some(coords) = coordinates(&words[1..5]) else {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    };
                    if opcode == OP_LINE {
                        self.paint(&mut vram, &range, &mut discarded, Paint::Line(coords));
                    } else if coords[2] <= coords[0] || coords[3] <= coords[1] {
                        self.set_error(STATUS_FIFO_ERROR);
                    } else {
                        self.paint(&mut vram, &range, &mut discarded, Paint::Rect(coords));
                    }
                }
                OP_TRIANGLE => {
                    if header & 0x00ff_ffff != 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let Some(coords) = coordinates(&words[1..7]) else {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    };
                    if !self.paint(&mut vram, &range, &mut discarded, Paint::Triangle(coords)) {
                        self.set_error(STATUS_FIFO_ERROR);
                    }
                }
                OP_ELLIPSE | OP_FILL_ELLIPSE => {
                    let coords = coordinates(&words[1..5]);
                    if header & 0x00ff_ffff != 0 || coords.is_none() {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let coords = coords.unwrap();
                    if coords[2] < 0 || coords[3] < 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let paint = Paint::Ellipse(coords, opcode == OP_FILL_ELLIPSE);
                    self.paint(&mut vram, &range, &mut discarded, paint);
                }
                OP_GLYPH => {
                    if header & 0x00ff_ffff != 0
                        || words[1] & 0xffff_0000 != 0
                        || words[2] & 0xffff_0000 != 0
                        || words[3] & 0xffff_0000 != 0
                    {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let code_unit = words[1] as u16;
                    let x0 = words[2] as u16 as i16 as i32;
                    let y0 = words[3] as u16 as i16 as i32;
                    let paint = Paint::Glyph(code_unit, x0, y0);
                    self.paint(&mut vram, &range, &mut discarded, paint);
                }
                OP_BLIT => {
                    // 8-bit alpha source in VRAM -> INDEX8 ramp indices (spec_SGC.md BLIT).
                    let levels = ((header >> 16) & 0xff) as usize;
                    let (w, h) = ((words[2] & 0xffff) as usize, (words[2] >> 16) as usize);
                    let stride = words[3] as usize;
                    let src = words[1] as usize;
                    let base = self.color_index.get() as usize;
                    let at = coordinates(&words[4..6]);
                    let src_end = if w > 0 && h > 0 {
                        src.checked_add((h - 1) * stride + w)
                    } else {
                        None
                    };
                    let valid = header & 0xffff == 0
                        && self.index8
                        && (1..=64).contains(&levels)
                        && base + levels <= 256
                        && w > 0
                        && h > 0
                        && words[3] & 0xffff_0000 == 0
                        && stride >= w
                        && src_end.is_some_and(|end| end <= vram.len())
                        && at.is_some();
                    if !valid {
                        self.set_error(STATUS_FIFO_ERROR);
                        continue;
                    }
                    let Some(range) = &range else { continue };
                    vram_sync::before_read(&mut vram, src, (h - 1) * stride + w);
                    let at = at.unwrap();
                    let (x0, y0) = (at[0], at[1]);
                    let clip = self.clip();
                    let mut row = vec![0u8; w];
                    for r in 0..h {
                        let y = y0 + r as i32;
                        if y < clip.y0 || y >= clip.y1 {
                            continue;
                        }
                        row.copy_from_slice(&vram[src + r * stride..src + r * stride + w]);
                        let dst = &mut vram[range.clone()];
                        for (i, &a) in row.iter().enumerate() {
                            if a != 0 {
                                let index = (base + ((a as usize * levels) >> 8)) as u8;
                                put_pixel(dst, clip, x0 + i as i32, y, index);
                            }
                        }
                    }
                }
                OP_NOP => {
                    if header & 0x00ff_ffff != 0 {
                        self.set_error(STATUS_FIFO_ERROR);
                    }
                }
                _ => self.set_error(STATUS_FIFO_ERROR),
            }
        }
    }

    /// Draws one primitive with the current color into the command surface in
    /// its format. Returns false for a degenerate triangle.
    fn paint(
        &self,
        vram: &mut [u8],
        range: &Option<std::ops::Range<usize>>,
        discarded: &mut [u8],
        paint: Paint,
    ) -> bool {
        let clip = self.clip();
        if self.index8 {
            let color = self.color_index.get();
            let pixels = match range {
                Some(range) => &mut vram[range.clone()],
                None => discarded,
            };
            paint.run(pixels, clip, color)
        } else {
            let color = color_rgba(vram, self.color_index.get());
            paint.run(surface(vram, range, discarded), clip, color)
        }
    }

    pub fn read_register(&self, addr: u32) -> u8 {
        let aligned = addr & !3;
        let fifo_len = self.fifo_depth();
        let value = match aligned {
            0x00 => 0x5347_4331,
            0x04 => self.enabled as u32,
            0x08 => {
                (self.status.get() & !STATUS_BUSY)
                    | if self.enabled
                        && (fifo_len != 0 || self.timer.as_ref().is_some_and(|t| t.is_busy()))
                    {
                        STATUS_BUSY
                    } else {
                        0
                    }
            }
            0x10 => self.sat_base,
            0x14 => self.sprite_count,
            0x18 => self.output_gp as u32,
            0x1c => self.hi_res as u32,
            0x20 => 0,
            0x24 => (fifo_len << 16) | (FIFO_CAPACITY as u32 - fifo_len),
            0x28 => 0,
            0x2c => self.surface_base,
            0x30 => self.display_base,
            0x34 => self.index8 as u32,
            0x38 => self.surface_width,
            0x3c => self.surface_height,
            0x40 => self.surface_stride,
            0x44 => self.clip_min,
            0x48 => self.clip_max,
            _ => 0,
        };
        let shift = (3 - (addr & 3)) * 8;
        (value >> shift) as u8
    }

    pub fn write_register(&mut self, addr: u32, value: u8) {
        let aligned = addr & !3;
        let lane_shift = (3 - (addr & 3)) * 8;
        match aligned {
            0x04 => {
                if addr & 3 != 3 {
                    if value != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                } else {
                    if value & 2 != 0 {
                        self.reset();
                    }
                    if value & !3 != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                    self.enabled = value & 1 != 0;
                    self.tick();
                }
            }
            0x08 => self
                .status
                .set(self.status.get() & !((value as u32) << lane_shift)),
            0x10 => Self::write_u32_byte(&mut self.sat_base, addr, value),
            0x14 => Self::write_u32_byte(&mut self.sprite_count, addr, value),
            0x18 => {
                if addr & 3 != 3 {
                    if value != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                } else if value < 8 {
                    self.output_gp = value;
                } else {
                    self.set_error(STATUS_INVALID_CONFIG);
                }
            }
            0x1c => {
                if addr & 3 != 3 {
                    if value != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                } else {
                    match value {
                        0 => self.set_high_resolution(false),
                        1 => self.set_high_resolution(true),
                        _ => self.set_error(STATUS_INVALID_CONFIG),
                    }
                }
            }
            0x20 => self.write_fifo_byte(addr, value),
            0x28 => {
                if addr & 3 != 3 {
                    if value != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                } else {
                    if value & 1 != 0 {
                        if !self.fifo.borrow().is_empty() || self.fifo_write_mask != 0 {
                            self.set_error(STATUS_FIFO_ERROR);
                        }
                        self.fifo.borrow_mut().clear();
                        self.fifo_write_latch = 0;
                        self.fifo_write_mask = 0;
                        // FIFO_CLEAR also aborts the command in flight.
                        if let Some(timer) = &self.timer {
                            timer.reset();
                        }
                    }
                    if value & !1 != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                }
            }
            0x2c => Self::write_u32_byte(&mut self.surface_base, addr, value),
            0x30 => Self::write_u32_byte(&mut self.display_base, addr, value),
            0x38 => Self::write_u32_byte(&mut self.surface_width, addr, value),
            0x3c => Self::write_u32_byte(&mut self.surface_height, addr, value),
            0x40 => Self::write_u32_byte(&mut self.surface_stride, addr, value),
            0x44 => Self::write_u32_byte(&mut self.clip_min, addr, value),
            0x48 => Self::write_u32_byte(&mut self.clip_max, addr, value),
            0x34 => {
                if addr & 3 != 3 {
                    if value != 0 {
                        self.set_error(STATUS_INVALID_CONFIG);
                    }
                } else {
                    match value {
                        0 => self.set_index8(false),
                        1 => self.set_index8(true),
                        _ => self.set_error(STATUS_INVALID_CONFIG),
                    }
                }
            }
            _ => {}
        }
    }

    fn write_fifo_byte(&mut self, addr: u32, value: u8) {
        let lane = (addr & 3) as u8;
        let shift = (3 - lane) * 8;
        self.fifo_write_latch =
            (self.fifo_write_latch & !(0xff << shift)) | ((value as u32) << shift);
        self.fifo_write_mask |= 1 << lane;
        if self.fifo_write_mask == 0x0f {
            let word = self.fifo_write_latch;
            self.fifo_write_latch = 0;
            self.fifo_write_mask = 0;
            let queued = self.timer.as_ref().map_or(0, |t| t.queued_words()) as usize;
            let mut fifo = self.fifo.borrow_mut();
            if fifo.len() + queued >= FIFO_CAPACITY {
                self.set_error(STATUS_FIFO_FULL);
            } else {
                fifo.push_back(word);
            }
            drop(fifo);
            // The rasterizer outruns the bus: a command runs as soon as its
            // last word arrives, so the FIFO only holds a partial command.
            self.tick();
        }
    }

    fn write_u32_byte(target: &mut u32, addr: u32, value: u8) {
        let shift = (3 - (addr & 3)) * 8;
        *target = (*target & !(0xff << shift)) | ((value as u32) << shift);
    }

    fn reset(&mut self) {
        self.enabled = false;
        self.sat_base = 0;
        self.sprite_count = 0;
        self.output_gp = 1;
        self.status.set(0);
        self.fifo.borrow_mut().clear();
        if let Some(timer) = &self.timer {
            timer.reset();
        }
        self.fifo_write_latch = 0;
        self.fifo_write_mask = 0;
        self.color_index.set(0);
        self.hi_res = false;
        self.surface_base = SGC_DEFAULT_SURFACE_BASE;
        self.display_base = SGC_DEFAULT_SURFACE_BASE;
        self.index8 = false;
        self.surface_width = 0;
        self.surface_height = 0;
        self.surface_stride = 0;
        self.clip_min = 0;
        self.clip_max = u32::MAX;
        self.clear_surface();
    }

    fn set_error(&self, bit: u32) {
        self.status.set(self.status.get() | bit);
        if self.executing.get() {
            if let Some(log) = self.log.borrow_mut().as_mut() {
                log.mark_last_failed();
            }
        }
    }
}

enum Paint {
    Fill,
    Line([i32; 6]),
    Rect([i32; 6]),
    Triangle([i32; 6]),
    Ellipse([i32; 6], bool),
    Glyph(u16, i32, i32),
}

impl Paint {
    fn run<P: Copy>(self, pixels: &mut [P], clip: Clip, color: P) -> bool {
        match self {
            Paint::Fill => fill_clip(pixels, clip, color),
            Paint::Line(c) => draw_line(pixels, clip, c, color),
            Paint::Rect(c) => draw_rect(pixels, clip, c, color),
            Paint::Triangle(c) => return draw_triangle(pixels, clip, c, color),
            Paint::Ellipse(c, filled) => draw_ellipse(pixels, clip, c, color, filled),
            Paint::Glyph(code, x, y) => draw_glyph(pixels, clip, code, x, y, color),
        }
        true
    }
}

/// The command surface as RGBA pixels (bytes R, G, B, A in VRAM order).
fn surface<'a>(
    vram: &'a mut [u8],
    range: &Option<std::ops::Range<usize>>,
    discarded: &'a mut [u8],
) -> &'a mut [[u8; 4]] {
    let bytes = match range {
        Some(range) => &mut vram[range.clone()],
        None => discarded,
    };
    bytes.as_chunks_mut::<4>().0
}

fn coordinates(words: &[u32]) -> Option<[i32; 6]> {
    let mut coords = [0; 6];
    for (out, word) in coords.iter_mut().zip(words) {
        if word & 0xffff_0000 != 0 {
            return None;
        }
        *out = *word as u16 as i16 as i32;
    }
    Some(coords)
}

fn color_rgba(vram: &[u8], index: u8) -> [u8; 4] {
    let offset = CLUT_START + (index as usize & 0x3f) * 3;
    [vram[offset], vram[offset + 1], vram[offset + 2], 255]
}

/// Draw geometry: row stride in pixels and the exclusive clip rectangle,
/// already intersected with the surface.
#[derive(Clone, Copy)]
struct Clip {
    stride: i32,
    x0: i32,
    y0: i32,
    x1: i32,
    y1: i32,
}

impl Clip {
    fn full(width: i32, height: i32) -> Self {
        Self {
            stride: width,
            x0: 0,
            y0: 0,
            x1: width,
            y1: height,
        }
    }

    fn contains(&self, x: i32, y: i32) -> bool {
        (self.x0..self.x1).contains(&x) && (self.y0..self.y1).contains(&y)
    }

    fn is_empty(&self) -> bool {
        self.x1 <= self.x0 || self.y1 <= self.y0
    }
}

fn draw_line<P: Copy>(pixels: &mut [P], clip: Clip, coords: [i32; 6], color: P) {
    let (mut x0, mut y0, x1, y1) = (coords[0], coords[1], coords[2], coords[3]);
    let dx = (x1 - x0).abs();
    let sx = if x0 < x1 { 1 } else { -1 };
    let dy = -(y1 - y0).abs();
    let sy = if y0 < y1 { 1 } else { -1 };
    let mut error = dx + dy;
    loop {
        put_pixel(pixels, clip, x0, y0, color);
        if x0 == x1 && y0 == y1 {
            break;
        }
        let twice_error = 2 * error;
        if twice_error >= dy {
            error += dy;
            x0 += sx;
        }
        if twice_error <= dx {
            error += dx;
            y0 += sy;
        }
    }
}

fn draw_rect<P: Copy>(pixels: &mut [P], clip: Clip, coords: [i32; 6], color: P) {
    let x0 = coords[0].clamp(clip.x0, clip.x1);
    let y0 = coords[1].clamp(clip.y0, clip.y1);
    let x1 = coords[2].clamp(clip.x0, clip.x1);
    let y1 = coords[3].clamp(clip.y0, clip.y1);
    for y in y0..y1 {
        let start = y as usize * clip.stride as usize + x0 as usize;
        let end = y as usize * clip.stride as usize + x1 as usize;
        pixels[start..end].fill(color);
    }
}

fn fill_clip<P: Copy>(pixels: &mut [P], clip: Clip, color: P) {
    draw_rect(pixels, clip, [clip.x0, clip.y0, clip.x1, clip.y1, 0, 0], color);
}

fn edge(a: (i32, i32), b: (i32, i32), p: (i32, i32)) -> i64 {
    (b.0 - a.0) as i64 * (p.1 - a.1) as i64 - (b.1 - a.1) as i64 * (p.0 - a.0) as i64
}

fn draw_triangle<P: Copy>(pixels: &mut [P], clip: Clip, coords: [i32; 6], color: P) -> bool {
    let a = (coords[0], coords[1]);
    let b = (coords[2], coords[3]);
    let c = (coords[4], coords[5]);
    let area = edge(a, b, c);
    if area == 0 {
        return false;
    }
    if clip.is_empty()
        || a.0.max(b.0).max(c.0) < clip.x0
        || a.1.max(b.1).max(c.1) < clip.y0
        || a.0.min(b.0).min(c.0) >= clip.x1
        || a.1.min(b.1).min(c.1) >= clip.y1
    {
        return true;
    }
    let min_x = a.0.min(b.0).min(c.0).clamp(clip.x0, clip.x1 - 1);
    let max_x = a.0.max(b.0).max(c.0).clamp(clip.x0, clip.x1 - 1);
    let min_y = a.1.min(b.1).min(c.1).clamp(clip.y0, clip.y1 - 1);
    let max_y = a.1.max(b.1).max(c.1).clamp(clip.y0, clip.y1 - 1);
    let orientation = area.signum();
    for y in min_y..=max_y {
        for x in min_x..=max_x {
            let point = (x, y);
            if edge(a, b, point) * orientation >= 0
                && edge(b, c, point) * orientation >= 0
                && edge(c, a, point) * orientation >= 0
            {
                put_pixel(pixels, clip, x, y, color);
            }
        }
    }
    true
}

/// Integer samples of rx/ry ellipse. Outline is the inside pixels having at
/// least one outside four-neighbor in the UNCLIPPED ellipse. No floating point,
/// and clipping does not manufacture an outline along the display boundary.
fn draw_ellipse<P: Copy>(
    pixels: &mut [P],
    clip: Clip,
    coords: [i32; 6],
    color: P,
    filled: bool,
) {
    let (cx, cy, rx, ry) = (coords[0], coords[1], coords[2], coords[3]);
    if rx == 0 || ry == 0 {
        draw_line(pixels, clip, [cx - rx, cy - ry, cx + rx, cy + ry, 0, 0], color);
        return;
    }
    let a = i64::from(ry) * i64::from(ry);
    let b = i64::from(rx) * i64::from(rx);
    let limit = a * b;
    for y in (cy - ry).max(clip.y0)..=(cy + ry).min(clip.y1 - 1) {
        for x in (cx - rx).max(clip.x0)..=(cx + rx).min(clip.x1 - 1) {
            let dx = i64::from(x - cx);
            let dy = i64::from(y - cy);
            let f = dx * dx * a + dy * dy * b - limit;
            if f <= 0
                && (filled || f + (2 * dx.abs() + 1) * a > 0 || f + (2 * dy.abs() + 1) * b > 0)
            {
                put_pixel(pixels, clip, x, y, color);
            }
        }
    }
}

fn draw_glyph<P: Copy>(pixels: &mut [P], clip: Clip, code_unit: u16, x0: i32, y0: i32, color: P) {
    for row in 0..16 {
        let bits = lookup_row(UNIFONT_BMP_ROM, code_unit, row).expect("row is in glyph bounds");
        for x in 0..16 {
            if bits[x / 8] & (0x80 >> (x & 7)) != 0 {
                put_pixel(pixels, clip, x0 + x as i32, y0 + row as i32, color);
            }
        }
    }
}

fn put_pixel<P: Copy>(pixels: &mut [P], clip: Clip, x: i32, y: i32, color: P) {
    if clip.contains(x, y) {
        pixels[y as usize * clip.stride as usize + x as usize] = color;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const VRAM_SIZE: usize = 8 * 1024 * 1024;

    #[test]
    fn ellipse_outline_fill_degenerate_and_clip() {
        let color = [11, 22, 33, 255];
        let mut p = vec![[0; 4]; FRAME_PIXELS];
        draw_ellipse(
            &mut p,
            Clip::full(FRAME_WIDTH, FRAME_HEIGHT),
            [4, 4, 2, 2, 0, 0],
            color,
            false,
        );
        assert_eq!(p[4 * 320 + 4], [0; 4]);
        assert_eq!(p.iter().filter(|&&v| v == color).count(), 8);
        draw_ellipse(
            &mut p,
            Clip::full(FRAME_WIDTH, FRAME_HEIGHT),
            [4, 4, 2, 2, 0, 0],
            color,
            true,
        );
        assert_eq!(p.iter().filter(|&&v| v == color).count(), 13);
        p.fill([0; 4]);
        draw_ellipse(
            &mut p,
            Clip::full(FRAME_WIDTH, FRAME_HEIGHT),
            [0, 0, 0, 2, 0, 0],
            color,
            false,
        );
        assert_eq!(p.iter().filter(|&&v| v == color).count(), 3);
        draw_ellipse(
            &mut p,
            Clip::full(FRAME_WIDTH, FRAME_HEIGHT),
            [319, 239, 0, 0, 0, 0],
            color,
            false,
        );
        assert_eq!(p[239 * 320 + 319], color);
        p.fill([0; 4]);
        draw_ellipse(
            &mut p,
            Clip::full(FRAME_WIDTH, FRAME_HEIGHT),
            [0, 0, 20, 20, 0, 0],
            color,
            false,
        );
        assert_eq!(p[0], [0; 4]); // clip edge is not an ellipse boundary
    }

    #[test]
    fn high_resolution_uses_640x480_coordinates_and_screen_fill() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x1f, 1);
        assert!(sgc.high_resolution());
        assert_eq!(sgc.resolution(), (640, 480));
        assert_eq!(read_word(&sgc, 0x1c), 1);

        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1100_0000);
        for coordinate in [500, 400, 502, 402] {
            push_word(&mut sgc, coordinate);
        }
        sgc.tick();
        let frame = sgc.render_frame();
        assert_eq!(frame.len(), HD_FRAME_PIXELS);
        assert_eq!(frame[400 * 640 + 500], [240, 20, 10, 255]);
        assert_eq!(frame[401 * 640], [0, 0, 0, 0]);

        push_word(&mut sgc, 0x0100_0002);
        push_word(&mut sgc, 0x1400_0000);
        sgc.tick();
        let frame = sgc.render_frame();
        assert!(frame.iter().all(|&pixel| pixel == [5, 200, 30, 255]));

        sgc.write_register(0x1f, 2);
        assert!(sgc.high_resolution());
        assert_ne!(read_word(&sgc, 0x08) & STATUS_INVALID_CONFIG, 0);

        sgc.write_register(0x1f, 0);
        assert_eq!(sgc.resolution(), (320, 240));
        let frame = sgc.render_frame();
        assert_eq!(frame.len(), FRAME_PIXELS);
        assert!(frame.iter().all(|&pixel| pixel == [0, 0, 0, 0]));
    }

    #[test]
    fn ellipse_fifo_waits_rejects_bad_radius_and_continues() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x1600_0000);
        for v in [10, 10, 2] {
            push_word(&mut sgc, v);
        }
        sgc.tick();
        assert_eq!(read_word(&sgc, 0x24) >> 16, 4);
        assert!(sgc.render_frame().iter().all(|p| p[3] == 0));
        push_word(&mut sgc, 1);
        sgc.tick();
        assert_eq!(sgc.render_frame()[10 * 320 + 10][3], 255);
        push_word(&mut sgc, 0x1500_0000);
        for v in [10, 10, 0x8000, 1] {
            push_word(&mut sgc, v);
        }
        push_word(&mut sgc, 0xff00_0000);
        sgc.tick();
        assert_eq!(read_word(&sgc, 8) & STATUS_FIFO_ERROR, STATUS_FIFO_ERROR);
        assert_eq!(read_word(&sgc, 0x24) >> 16, 0);
    }

    #[test]
    fn command_surface_lives_in_vram_at_surface_base() {
        let mut sgc = enabled_sgc();
        let dot = |sgc: &mut Sgc| {
            for word in [0x0100_0001, 0x1100_0000, 1, 0, 2, 1] {
                push_word(sgc, word);
            }
            sgc.tick();
        };
        dot(&mut sgc);
        let first = SGC_DEFAULT_SURFACE_BASE as usize + 4;
        assert_eq!(&sgc.vram.borrow()[first..first + 4], &[240, 20, 10, 255]);

        // A new draw base leaves the displayed surface alone.
        set_word(&mut sgc, 0x2c, 0x0070_0000);
        assert_eq!(read_word(&sgc, 0x2c), 0x0070_0000);
        for word in [0x0100_0002, 0x1100_0000, 3, 0, 4, 1] {
            push_word(&mut sgc, word);
        }
        sgc.tick();
        assert_eq!(sgc.render_frame()[1], [240, 20, 10, 255]);
        assert_eq!(sgc.render_frame()[3], [0; 4]);

        // Flipping the display base shows what was drawn there.
        set_word(&mut sgc, 0x30, 0x0070_0000);
        assert_eq!(read_word(&sgc, 0x30), 0x0070_0000);
        assert_eq!(sgc.render_frame()[1], [0; 4]);
        assert_eq!(sgc.render_frame()[3], [5, 200, 30, 255]);
        sgc.vram.borrow_mut()[0x70_0008..0x70_000c].copy_from_slice(&[1, 2, 3, 255]);
        assert_eq!(sgc.render_frame()[2], [1, 2, 3, 255]);
        assert_eq!(&sgc.vram.borrow()[first..first + 4], &[240, 20, 10, 255]);

        // Out of VRAM: the commands are consumed and nothing is drawn or shown.
        sgc.write_register(0x2c, 0xff);
        sgc.write_register(0x30, 0xff);
        dot(&mut sgc);
        assert_ne!(read_word(&sgc, 0x08) & STATUS_INVALID_CONFIG, 0);
        assert_eq!(read_word(&sgc, 0x24) >> 16, 0);
        assert!(sgc.render_frame().iter().all(|p| p[3] == 0));

        sgc.write_register(0x07, 3); // soft reset and enable
        assert_eq!(read_word(&sgc, 0x2c), SGC_DEFAULT_SURFACE_BASE);
        assert_eq!(read_word(&sgc, 0x30), SGC_DEFAULT_SURFACE_BASE);
        assert_eq!(&sgc.vram.borrow()[first..first + 4], &[0; 4]);
    }

    #[test]
    fn blit_maps_alpha_to_a_ramp_and_clips() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x37, 1); // INDEX8, 320x240
        let src = 0x10_0000usize;
        // 3x2 alpha source with stride 4: row0 = 0, 64, 255; row1 = 128, 0, 1.
        sgc.vram.borrow_mut()[src..src + 3].copy_from_slice(&[0, 64, 255]);
        sgc.vram.borrow_mut()[src + 4..src + 7].copy_from_slice(&[128, 0, 1]);
        push_word(&mut sgc, 0x0100_0010); // ramp base 16
        push_word(&mut sgc, 0x1704_0000); // 4 levels
        for v in [src as u32, 2 << 16 | 3, 4, 10, 20] {
            push_word(&mut sgc, v);
        }
        sgc.tick();
        assert_eq!(read_word(&sgc, 0x08) & STATUS_FIFO_ERROR, 0);
        let base = SGC_DEFAULT_SURFACE_BASE as usize;
        let at = |x: usize, y: usize| base + y * 320 + x;
        {
            let vram = sgc.vram.borrow();
            assert_eq!(vram[at(10, 20)], 0); // alpha 0 leaves the pixel
            assert_eq!(vram[at(11, 20)], 16 + 1); // 64 * 4 >> 8
            assert_eq!(vram[at(12, 20)], 16 + 3);
            assert_eq!(vram[at(10, 21)], 16 + 2);
            assert_eq!(vram[at(11, 21)], 0);
            assert_eq!(vram[at(12, 21)], 16); // alpha 1 is level 0, not transparent
        }
        // Errors: zero levels and a source past VRAM.
        push_word(&mut sgc, 0x1700_0000);
        for v in [src as u32, 1 << 16 | 1, 1, 0, 0] {
            push_word(&mut sgc, v);
        }
        sgc.tick();
        assert_ne!(read_word(&sgc, 0x08) & STATUS_FIFO_ERROR, 0);
    }

    #[test]
    fn index8_surface_draws_indices_and_displays_through_the_clut() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x1f, 1); // 640x480
        sgc.vram.borrow_mut()[CLUT_START + 200 * 3..CLUT_START + 200 * 3 + 3]
            .copy_from_slice(&[7, 8, 9]);
        // Format change clears and shrinks the surface to 1 byte per pixel.
        sgc.vram.borrow_mut()[SGC_DEFAULT_SURFACE_BASE as usize + 640] = 5;
        sgc.write_register(0x37, 1);
        assert_eq!(read_word(&sgc, 0x34), 1);
        assert_eq!(sgc.vram.borrow()[SGC_DEFAULT_SURFACE_BASE as usize + 640], 0);
        sgc.write_register(0x37, 2);
        assert_ne!(read_word(&sgc, 0x08) & STATUS_INVALID_CONFIG, 0);
        assert_eq!(read_word(&sgc, 0x34), 1);

        push_word(&mut sgc, 0x0100_00c8); // color 200 needs 8 bits
        push_word(&mut sgc, 0x1100_0000);
        for v in [2, 1, 4, 3] {
            push_word(&mut sgc, v);
        }
        sgc.tick();
        let base = SGC_DEFAULT_SURFACE_BASE as usize;
        {
            let vram = sgc.vram.borrow();
            assert_eq!(vram[base + 640 + 2], 200);
            assert_eq!(vram[base + 2 * 640 + 3], 200);
            assert_eq!(vram[base + 640 + 4], 0);
            assert_eq!(vram[base + 3 * 640 + 2], 0);
        }
        let frame = sgc.render_frame();
        assert_eq!(frame[640 + 2], [7, 8, 9, 255]);
        assert_eq!(frame[640 + 4], [0; 4]); // index 0 is transparent

        // Index 0 erases; reserved bits above bit 7 are an error.
        push_word(&mut sgc, 0x0100_0000);
        push_word(&mut sgc, 0x1400_0000);
        push_word(&mut sgc, 0x0100_0100);
        sgc.tick();
        assert_ne!(read_word(&sgc, 0x08) & STATUS_FIFO_ERROR, 0);
        assert!(sgc.render_frame().iter().all(|p| p[3] == 0));

        sgc.write_register(0x07, 3);
        assert_eq!(read_word(&sgc, 0x34), 0);
    }

    #[test]
    fn surface_size_stride_and_clip_registers_bound_drawing() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x37, 1);
        set_word(&mut sgc, 0x2c, 0x70_0000);
        set_word(&mut sgc, 0x38, 40);
        set_word(&mut sgc, 0x3c, 20);
        set_word(&mut sgc, 0x40, 64);
        let at = |x: usize, y: usize| 0x70_0000 + y * 64 + x;
        let rect = |sgc: &mut Sgc, color: u32, c: [u32; 4]| {
            push_word(sgc, 0x0100_0000 | color);
            push_word(sgc, 0x1100_0000);
            for v in c {
                push_word(sgc, v);
            }
            sgc.tick();
        };
        // Bounded by the 40x20 surface, not by RESOLUTION.
        rect(&mut sgc, 7, [30, 15, 100, 100]);
        {
            let vram = sgc.vram.borrow();
            assert_eq!(vram[at(39, 19)], 7);
            assert_eq!(vram[at(30, 15)], 7);
            assert_eq!(vram[at(40, 15)], 0); // stride padding is untouched
            assert_eq!(vram[at(30, 20)], 0);
        }
        // CLIP_MIN/MAX (y << 16 | x, max exclusive) limit every primitive.
        set_word(&mut sgc, 0x44, (5 << 16) | 5);
        set_word(&mut sgc, 0x48, (10 << 16) | 10);
        rect(&mut sgc, 9, [0, 0, 40, 20]);
        push_word(&mut sgc, 0x1400_0000); // SCREEN_FILL fills the clip only
        push_word(&mut sgc, 0x1300_0000);
        push_word(&mut sgc, 0x41);
        push_word(&mut sgc, 8);
        push_word(&mut sgc, 8);
        sgc.tick();
        {
            let vram = sgc.vram.borrow();
            assert_eq!(vram[at(5, 5)], 9);
            assert_eq!(vram[at(9, 9)], 9);
            assert_eq!(vram[at(10, 5)], 0);
            assert_eq!(vram[at(4, 9)], 0);
            assert_eq!(vram[at(5, 10)], 0);
            assert_eq!(vram[at(39, 19)], 7);
        }
        // A stride narrower than the width is INVALID_CONFIG and discards.
        set_word(&mut sgc, 0x40, 8);
        rect(&mut sgc, 3, [5, 5, 9, 9]);
        assert_ne!(read_word(&sgc, 0x08) & STATUS_INVALID_CONFIG, 0);
        assert_eq!(sgc.vram.borrow()[at(5, 5)], 9);
        sgc.write_register(0x07, 3);
        assert_eq!(read_word(&sgc, 0x38), 0);
        assert_eq!(read_word(&sgc, 0x48), u32::MAX);
    }

    #[test]
    fn long_command_streams_run_without_waiting_for_a_frame() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x1f, 1);
        // 400 rectangles (2000 words) in one go: far more than the FIFO holds.
        push_word(&mut sgc, 0x0100_0001);
        for i in 0..400u32 {
            push_word(&mut sgc, 0x1100_0000);
            for v in [i, 0, i + 1, 1] {
                push_word(&mut sgc, v);
            }
        }
        assert_eq!(read_word(&sgc, 0x08) & (STATUS_FIFO_FULL | STATUS_BUSY), 0);
        assert_eq!(sgc.render_frame()[399], [240, 20, 10, 255]);
    }

    fn set_word(sgc: &mut Sgc, offset: u32, value: u32) {
        for (lane, byte) in value.to_be_bytes().into_iter().enumerate() {
            sgc.write_register(offset + lane as u32, byte);
        }
    }

    fn enabled_sgc() -> Sgc {
        let vram = Rc::new(RefCell::new(vec![0; VRAM_SIZE]));
        {
            let mut memory = vram.borrow_mut();
            memory[CLUT_START + 3..CLUT_START + 6].copy_from_slice(&[240, 20, 10]);
            memory[CLUT_START + 6..CLUT_START + 9].copy_from_slice(&[5, 200, 30]);
        }
        let mut sgc = Sgc::new(vram);
        sgc.write_register(0x07, 1);
        sgc
    }

    fn push_word(sgc: &mut Sgc, word: u32) {
        for (lane, byte) in word.to_be_bytes().into_iter().enumerate() {
            sgc.write_register(0x20 + lane as u32, byte);
        }
    }

    fn read_word(sgc: &Sgc, offset: u32) -> u32 {
        (0..4).fold(0, |word, lane| {
            (word << 8) | sgc.read_register(offset + lane) as u32
        })
    }

    #[test]
    fn fifo_rect_clips_right_and_bottom_exclusive_and_keeps_pixels_between_frames() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1100_0000);
        push_word(&mut sgc, (-1i16 as u16) as u32);
        push_word(&mut sgc, 1);
        push_word(&mut sgc, 2);
        push_word(&mut sgc, 3);

        // The command ran when its last word arrived; no tick is needed.
        assert_eq!(read_word(&sgc, 0x24), 0x0000_0100);
        let frame = sgc.render_frame();
        assert_eq!(frame[1 * 320], [240, 20, 10, 255]);
        assert_eq!(frame[2 * 320 + 1], [240, 20, 10, 255]);
        assert_eq!(frame[3 * 320], [0, 0, 0, 0]);
        assert_eq!(sgc.render_frame()[1 * 320], [240, 20, 10, 255]);
    }

    #[test]
    fn fifo_screen_fill_overwrites_the_entire_command_plane_with_current_color() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1100_0000);
        for coordinate in [1, 1, 2, 2] {
            push_word(&mut sgc, coordinate);
        }
        push_word(&mut sgc, 0x0100_0002);
        push_word(&mut sgc, 0x1400_0000);

        sgc.tick();

        let frame = sgc.render_frame();
        assert_eq!(frame.len(), FRAME_PIXELS);
        assert!(frame.iter().all(|&pixel| pixel == [5, 200, 30, 255]));
        assert_eq!(read_word(&sgc, 0x24), 0x0000_0100);
        assert_eq!(read_word(&sgc, 0x08) & STATUS_FIFO_ERROR, 0);
    }

    #[test]
    fn fifo_screen_fill_rejects_reserved_header_bits_and_continues() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x1400_0001);
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1000_0000);
        for coordinate in [2, 3, 4, 3] {
            push_word(&mut sgc, coordinate);
        }

        sgc.tick();

        let frame = sgc.render_frame();
        assert_ne!(read_word(&sgc, 0x08) & STATUS_FIFO_ERROR, 0);
        assert_eq!(frame[3 * 320 + 2], [240, 20, 10, 255]);
        assert_eq!(frame[0], [0, 0, 0, 0]);
        assert_eq!(read_word(&sgc, 0x24), 0x0000_0100);
    }

    #[test]
    fn fifo_line_includes_clipped_endpoints_and_triangle_includes_edges() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1000_0000);
        for coordinate in [(-1i16 as u16) as u32, 2, 2, 2] {
            push_word(&mut sgc, coordinate);
        }
        push_word(&mut sgc, 0x0100_0002);
        push_word(&mut sgc, 0x1200_0000);
        for coordinate in [5, 2, 7, 2, 5, 4] {
            push_word(&mut sgc, coordinate);
        }
        sgc.tick();
        let frame = sgc.render_frame();
        assert_eq!(frame[2 * 320], [240, 20, 10, 255]);
        assert_eq!(frame[2 * 320 + 2], [240, 20, 10, 255]);
        assert_eq!(frame[2 * 320 + 3], [0, 0, 0, 0]);
        assert_eq!(frame[2 * 320 + 5], [5, 200, 30, 255]);
        assert_eq!(frame[3 * 320 + 6], [5, 200, 30, 255]);
    }

    #[test]
    fn disabled_sgc_holds_fifo_and_fifo_clear_preserves_drawn_pixels() {
        let mut sgc = enabled_sgc();
        sgc.enabled = false;
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1100_0000);
        for coordinate in [2, 2, 4, 4] {
            push_word(&mut sgc, coordinate);
        }
        sgc.tick();
        assert_eq!(read_word(&sgc, 0x24), 0x0006_00fa);
        assert_eq!(read_word(&sgc, 0x08) & STATUS_BUSY, 0);

        sgc.write_register(0x07, 1);
        sgc.tick();
        assert_eq!(read_word(&sgc, 0x24), 0x0000_0100);
        assert_eq!(sgc.render_frame()[2 * 320 + 2], [240, 20, 10, 255]);
        sgc.write_register(0x2b, 1);
        assert_eq!(sgc.render_frame()[2 * 320 + 2], [240, 20, 10, 255]);

        push_word(&mut sgc, 0x1000_0000);
        push_word(&mut sgc, 2);
        sgc.write_register(0x2b, 1);
        assert_ne!(sgc.status.get() & STATUS_FIFO_ERROR, 0);
        assert_eq!(read_word(&sgc, 0x24), 0x0000_0100);
    }
    #[test]
    fn incomplete_command_stays_queued_until_all_payload_words_arrive() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x0100_0002);
        push_word(&mut sgc, 0x1100_0000);
        push_word(&mut sgc, 4);
        push_word(&mut sgc, 4);
        sgc.tick();
        assert_eq!(read_word(&sgc, 0x24), 0x0003_00fd);
        assert_eq!(sgc.render_frame()[5 * 320 + 5], [0, 0, 0, 0]);

        push_word(&mut sgc, 7);
        push_word(&mut sgc, 6);
        sgc.tick();
        let frame = sgc.render_frame();
        assert_eq!(frame[4 * 320 + 5], [5, 200, 30, 255]);
        assert_eq!(frame[6 * 320 + 6], [0, 0, 0, 0]);
    }

    #[test]
    fn fifo_overflow_is_sticky_and_dropped_word_does_not_change_accepted_commands() {
        let mut sgc = enabled_sgc();
        sgc.write_register(0x07, 0); // disabled: the FIFO holds its words
        for _ in 0..FIFO_CAPACITY {
            push_word(&mut sgc, 0xff00_0000);
        }
        push_word(&mut sgc, 0x0100_0001);
        assert_ne!(sgc.status.get() & STATUS_FIFO_FULL, 0);
        assert_eq!(read_word(&sgc, 0x24), 0x0100_0000);
        sgc.write_register(0x0b, STATUS_FIFO_FULL as u8);
        assert_eq!(sgc.status.get() & STATUS_FIFO_FULL, 0);
    }

    #[test]
    fn degenerate_triangle_sets_fifo_error_and_following_glyph_executes() {
        let mut sgc = enabled_sgc();
        push_word(&mut sgc, 0x0100_0001);
        push_word(&mut sgc, 0x1200_0000);
        for coordinate in [1, 1, 2, 2, 3, 3] {
            push_word(&mut sgc, coordinate);
        }
        push_word(&mut sgc, 0x1300_0000);
        push_word(&mut sgc, 0x0000_3042);
        push_word(&mut sgc, 10);
        push_word(&mut sgc, 10);
        sgc.tick();
        assert_ne!(sgc.status.get() & STATUS_FIFO_ERROR, 0);

        let row = lookup_row(UNIFONT_BMP_ROM, 0x3042, 1).unwrap();
        let x = (0..16)
            .find(|x| row[x / 8] & (0x80 >> (x & 7)) != 0)
            .unwrap();
        assert_eq!(sgc.render_frame()[11 * 320 + 10 + x], [240, 20, 10, 255]);
    }
}
