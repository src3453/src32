//! VPU state for the debug GUI.

use super::*;
use crate::devices::debug::{CommandLog, DebugImage};

pub const STATUS_ERROR_BITS: u32 = COMMAND_ERROR | TARGET_ERROR;

#[derive(Clone, Debug)]
pub struct VpuSnapshot {
    pub status: u32,
    pub fifo_depth: u32,
    /// Opcode and payload words still missing of the command being received.
    pub pending: Option<(u8, usize)>,
    pub output_gp: u8,
    pub resolution: (usize, usize),
    pub gpu: bool,
    pub target: Target,
    pub display_base: u32,
    pub shading_mode: u32,
    pub lighting_enabled: bool,
    pub enabled_lights: usize,
    pub rop: RopState,
    pub matrices: [[f32; 16]; 3],
    /// Vertex and fragment program IDs (`None` = built-in / unbound).
    pub bound: [Option<u32>; 2],
    /// Stride and (slot, format kind, components, offset).
    pub layout: Option<(usize, Vec<(usize, u32, usize, usize)>)>,
    /// Texture ID and mode per sampler unit.
    pub samplers: Vec<(Option<u32>, SamplerMode)>,
    pub shaders: Vec<(u32, Arc<Program>)>,
    pub textures: Vec<(u32, Texture)>,
    /// Model ID and triangle count.
    pub models: Vec<(u32, usize)>,
    pub last_draw_cycles: u64,
}

pub fn opcode_name(opcode: u8) -> &'static str {
    match opcode {
        0x01 => "SET_STATE",
        0x02 => "SET_MATRIX",
        0x03 => "SET_TARGET",
        0x04 => "CLEAR",
        0x12 => "DRAW_FLAT_TRIANGLE",
        0x14 => "DRAW_TL_TRIANGLE",
        0x15 => "SET_LIGHT",
        0x16 => "DRAW_TL_TRIANGLE_N",
        0x17 => "TEXTURE_UPLOAD",
        0x18 => "DRAW_TEXTURED",
        0x19 => "DRAW_TEXTURED_N",
        0x1a => "UPLOAD_MODEL",
        0x1b => "DRAW_MODEL",
        0x20 => "UPLOAD_SHADER",
        0x21 => "SET_SHADER",
        0x22 => "SET_CONST",
        0x23 => "SET_ATTR_LAYOUT",
        0x24 => "SET_SAMPLER",
        0x25 => "DRAW_V2",
        0x26 => "SET_TEXTURE",
        0x27 => "SET_BLEND",
        0x7f => "NOP",
        _ => "?",
    }
}

impl Vpu {
    /// Records executed commands while enabled; disabling drops the log.
    pub fn set_debug_capture(&mut self, enabled: bool) {
        match (enabled, self.log.is_some()) {
            (true, false) => self.log = Some(CommandLog::default()),
            (false, true) => self.log = None,
            _ => {}
        }
    }

    pub fn debug_log(&self) -> Option<&CommandLog> {
        self.log.as_ref()
    }

    pub fn clear_debug_log(&mut self) {
        if let Some(log) = &mut self.log {
            log.clear();
        }
    }

    pub fn debug_snapshot(&self) -> VpuSnapshot {
        let mut shaders: Vec<_> = self
            .shaders
            .iter()
            .map(|(&id, p)| (id, Arc::clone(p)))
            .collect();
        shaders.sort_by_key(|(id, _)| *id);
        let mut textures: Vec<_> = self
            .textures
            .iter()
            .map(|(&id, t)| (id, t.clone()))
            .collect();
        textures.sort_by_key(|(id, _)| *id);
        let mut models: Vec<_> = self
            .models
            .iter()
            .map(|(&id, words)| (id, words.len() / 28))
            .collect();
        models.sort_unstable();
        let some = |id: u32| (id != NO_ID).then_some(id);
        VpuSnapshot {
            status: self.status_now(),
            fifo_depth: self.fifo_depth(),
            pending: self
                .expected
                .and_then(|left| Some((*self.command.first()? as u8, left))),
            output_gp: self.output_gp,
            resolution: self.resolution(),
            gpu: self.gpu,
            target: self.target,
            display_base: self.display_base,
            shading_mode: self.shading_mode,
            lighting_enabled: self.lighting_enabled,
            enabled_lights: self.lights.iter().filter(|light| light.enabled).count(),
            rop: self.rop,
            matrices: self.matrices,
            bound: [some(self.vs_id), some(self.fs_id)],
            layout: self.layout.as_ref().map(|layout| {
                let attributes = layout
                    .attributes
                    .iter()
                    .map(|a| (a.slot, a.kind, a.components, a.offset))
                    .collect();
                (layout.stride, attributes)
            }),
            samplers: self
                .samplers
                .iter()
                .map(|&(id, mode)| (some(id), mode))
                .collect(),
            shaders,
            textures,
            models,
            last_draw_cycles: self.work_cycles,
        }
    }

    /// Constant bank of a stage (0 = vertex, 1 = fragment).
    pub fn debug_constants(&self, stage: usize) -> &[[f32; 4]] {
        &self.constants[stage.min(1)][..]
    }

    /// The draw color target, as stored.
    pub fn debug_color_target(&self) -> Option<DebugImage> {
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let t = self.target;
        DebugImage::from_surface(
            &self.vram.borrow(),
            t.color_base as usize,
            t.width as usize,
            t.height as usize,
            t.color_stride as usize,
        )
    }

    /// The surface at DISPLAY_BASE.
    pub fn debug_display(&self) -> Option<DebugImage> {
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let (width, height) = self.resolution();
        DebugImage::from_surface(
            &self.vram.borrow(),
            self.display_base as usize,
            width,
            height,
            width * 4,
        )
    }

    /// The depth target in grey (near = bright) with the depth range of the
    /// pixels in front of the far plane. Far pixels are black.
    pub fn debug_depth_target(&self) -> Option<(DebugImage, Option<(f32, f32)>)> {
        let t = self.target;
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let vram = self.vram.borrow();
        let (width, height) = (t.width as usize, t.height as usize);
        let end = (height.checked_sub(1)?)
            .checked_mul(t.z_stride as usize)?
            .checked_add(t.z_base as usize + width * 4)?;
        if end > vram.len() {
            return None;
        }
        let depth = |x, y| f32::from_bits(t.depth_bits(&vram, x, y));
        let mut range: Option<(f32, f32)> = None;
        for y in 0..height {
            for x in 0..width {
                let z = depth(x, y);
                if z.is_finite() && z < FAR_DEPTH {
                    let (low, high) = range.unwrap_or((z, z));
                    range = Some((low.min(z), high.max(z)));
                }
            }
        }
        let mut image = DebugImage::new(width, height);
        for y in 0..height {
            for x in 0..width {
                let z = depth(x, y);
                let grey = match range {
                    Some((low, high)) if z.is_finite() && z < FAR_DEPTH => {
                        let span = (high - low).max(f32::MIN_POSITIVE);
                        (255.0 - (z - low) / span * 191.0).clamp(64.0, 255.0) as u8
                    }
                    _ => 0,
                };
                image.put(x, y, [grey, grey, grey, 255]);
            }
        }
        Some((image, range))
    }

    /// One face and level of a texture; float formats are converted to 8 bits.
    pub fn debug_texture(&self, id: u32, face: usize, level: u32) -> Option<DebugImage> {
        vram_sync::before_read_cell(&self.vram, 0, usize::MAX);
        let texture = self.textures.get(&id)?;
        let level = level.min(texture.levels.saturating_sub(1));
        let (width, height, rgba) = texture.rgba8(&self.vram.borrow(), face, level);
        Some(DebugImage {
            width: width as usize,
            height: height as usize,
            rgba,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn capture_records_commands_and_their_errors() {
        let mut vpu = Vpu::new(Rc::new(RefCell::new(vec![0; 8 << 20])));
        vpu.set_debug_capture(true);
        // SET_STATE with a valid and an unknown ID, then an invalid SET_TARGET.
        for word in [
            0x0100_0002,
            3,
            0,
            0x0100_0002,
            99,
            0,
            0x0300_0006,
            0,
            0,
            0,
            0,
            0,
            0,
        ] {
            vpu.push(word);
        }
        let ok: Vec<_> = vpu
            .debug_log()
            .unwrap()
            .entries()
            .iter()
            .map(|e| e.ok)
            .collect();
        assert_eq!(ok, [true, false, false]);
        let snapshot = vpu.debug_snapshot();
        assert!(!snapshot.rop.depth_test);
        assert_eq!(snapshot.status & STATUS_ERROR_BITS, STATUS_ERROR_BITS);
        assert!(vpu.debug_color_target().is_some());
        assert!(vpu.debug_depth_target().is_some());
        assert!(vpu.debug_display().is_some());
    }
}
