//! SGC state for the debug GUI.

use super::*;
use crate::devices::debug::{CommandLog, DebugImage};

#[derive(Clone, Copy, Debug)]
pub struct SgcSprite {
    pub index: usize,
    pub x: i16,
    pub y: i16,
    pub width: u8,
    pub height: u8,
    pub pattern: u32,
    pub palette: u8,
    pub priority: u8,
    pub scale: (u8, u8),
    pub flags: u8,
}

#[derive(Clone, Debug)]
pub struct SgcSnapshot {
    pub enabled: bool,
    pub status: u32,
    pub output_gp: u8,
    pub resolution: (usize, usize),
    pub sat_base: u32,
    pub sprite_count: u32,
    pub surface_base: u32,
    pub display_base: u32,
    pub index8: bool,
    /// Width, height and stride of the command surface in pixels.
    pub geometry: (i32, i32, i32),
    pub clip_min: u32,
    pub clip_max: u32,
    pub color_index: u8,
    /// Words of a command whose payload is still arriving.
    pub fifo: Vec<u32>,
    /// Table entries inside SAT memory, at most `SGC_MAX_SPRITES`.
    pub sprites: Vec<SgcSprite>,
}

pub fn opcode_name(opcode: u8) -> &'static str {
    match opcode {
        OP_SET_COLOR => "SET_COLOR",
        OP_LINE => "LINE",
        OP_RECT => "RECT",
        OP_TRIANGLE => "TRIANGLE",
        OP_GLYPH => "GLYPH",
        OP_SCREEN_FILL => "SCREEN_FILL",
        OP_ELLIPSE => "ELLIPSE",
        OP_FILL_ELLIPSE => "FILL_ELLIPSE",
        OP_BLIT => "BLIT",
        OP_NOP => "NOP",
        _ => "?",
    }
}

impl Sgc {
    /// Records executed commands while enabled; disabling drops the log.
    pub fn set_debug_capture(&self, enabled: bool) {
        let mut log = self.log.borrow_mut();
        match (enabled, log.is_some()) {
            (true, false) => *log = Some(CommandLog::default()),
            (false, true) => *log = None,
            _ => {}
        }
    }

    pub fn debug_log(&self) -> std::cell::Ref<'_, Option<CommandLog>> {
        self.log.borrow()
    }

    pub fn clear_debug_log(&self) {
        if let Some(log) = self.log.borrow_mut().as_mut() {
            log.clear();
        }
    }

    pub fn debug_snapshot(&self) -> SgcSnapshot {
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let vram = self.vram.borrow();
        let sat = self.sat_base as usize;
        let sprites = (0..(self.sprite_count as usize).min(SGC_MAX_SPRITES))
            .map_while(|index| {
                let start = sat.checked_add(index * ENTRY_SIZE)?;
                let entry = vram.get(start..start.checked_add(ENTRY_SIZE)?)?;
                Some(SgcSprite {
                    index,
                    x: i16::from_be_bytes([entry[0], entry[1]]),
                    y: i16::from_be_bytes([entry[2], entry[3]]),
                    width: entry[4],
                    height: entry[5],
                    pattern: u32::from_be_bytes([entry[6], entry[7], entry[8], entry[9]]),
                    palette: entry[10] & 0x3f,
                    priority: entry[11],
                    scale: (entry[12], entry[13]),
                    flags: entry[14],
                })
            })
            .collect();
        SgcSnapshot {
            enabled: self.enabled,
            status: self.status.get(),
            output_gp: self.output_gp,
            resolution: self.resolution(),
            sat_base: self.sat_base,
            sprite_count: self.sprite_count,
            surface_base: self.surface_base,
            display_base: self.display_base,
            index8: self.index8,
            geometry: self.draw_geometry(),
            clip_min: self.clip_min,
            clip_max: self.clip_max,
            color_index: self.color_index.get(),
            fifo: self.fifo.borrow().iter().copied().collect(),
            sprites,
        }
    }

    /// The surface at SURFACE_BASE (`display` false) or DISPLAY_BASE, with
    /// INDEX8 resolved through the CLUT. Index 0 stays transparent.
    pub fn debug_surface(&self, display: bool) -> Option<DebugImage> {
        let base = if display {
            self.display_base
        } else {
            self.surface_base
        };
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let vram = self.vram.borrow();
        let range = self.surface_range(base, vram.len())?;
        let (width, height, stride) = self.draw_geometry();
        let (width, height, stride) = (
            usize::try_from(width).ok()?,
            usize::try_from(height).ok()?,
            usize::try_from(stride).ok()?,
        );
        if !self.index8 {
            return DebugImage::from_surface(&vram, range.start, width, height, stride * 4);
        }
        let mut image = DebugImage::new(width, height);
        for y in 0..height {
            for x in 0..width {
                let index = *vram.get(range.start + y * stride + x)?;
                if index != 0 {
                    let [r, g, b, a] = color_rgba(&vram, index);
                    image.put(x, y, [r, g, b, a]);
                }
            }
        }
        Some(image)
    }

    /// What the VDP composites: sprites under the displayed surface.
    pub fn debug_output(&self) -> Option<DebugImage> {
        let pixels = self.render_frame();
        let (width, height) = self.resolution();
        (pixels.len() == width * height).then(|| DebugImage {
            width,
            height,
            rgba: pixels.into_flattened(),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn capture_records_commands_and_their_errors() {
        let vram = Rc::new(RefCell::new(vec![0; 8 << 20]));
        let mut sgc = Sgc::new(vram);
        sgc.set_debug_capture(true);
        sgc.write_register(0x07, 1);
        for word in [
            u32::from(OP_SET_COLOR) << 24 | 1,
            u32::from(OP_SCREEN_FILL) << 24 | 1,
        ] {
            for (lane, byte) in word.to_be_bytes().into_iter().enumerate() {
                sgc.write_register(0x20 + lane as u32, byte);
            }
        }
        let log = sgc.debug_log();
        let entries = log.as_ref().unwrap().entries();
        assert_eq!(entries.len(), 2);
        assert_eq!((entries[0].opcode, entries[0].ok), (OP_SET_COLOR, true));
        assert_eq!((entries[1].opcode, entries[1].ok), (OP_SCREEN_FILL, false));
        assert_eq!(sgc.debug_snapshot().color_index, 1);
    }
}
