//! `DRAW_V2` on the page's WebGPU device (wasm32).
//!
//! The vertex program and clipping run here; tiles, fragment programs and
//! blending run on the GPU. Commands go to the page one way
//! (`web_host::gpu_command`), and the color and depth targets stay on the GPU
//! until something reads their VRAM (`vram_sync`), which is the only point
//! that waits for the GPU.
use super::*;
use crate::devices::vpu::shader::{LANES, Machine};
use crate::devices::vpu::texture::Storage;
use crate::web_host;
use std::cell::{Cell, RefCell};
use std::collections::{HashMap, HashSet};

// Command words; `web/www/gpu.js` decodes the same layout.
const CREATE: u32 = 1;
const DESTROY: u32 = 2;
const FILL: u32 = 3;
const DRAW: u32 = 4;
const PIPELINE: u32 = 5;
const TEXTURE: u32 = 6;
const DROP_TEXTURE: u32 = 7;

/// Textures kept on the GPU before the least recently used half is dropped.
const MAX_TEXTURES: usize = 256;
const PAGE: usize = 4096;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Kind {
    /// RGBA8888 bytes.
    Color,
    /// binary32, big-endian in VRAM and native on the GPU.
    Depth,
}

/// A target image on the GPU.
struct Surface {
    id: u32,
    kind: Kind,
    base: usize,
    stride: usize,
    width: usize,
    height: usize,
    /// The GPU copy is newer than VRAM.
    stale: bool,
}

impl Surface {
    fn end(&self) -> usize {
        self.base + (self.height - 1) * self.stride + self.width * 4
    }

    fn overlaps(&self, start: usize, len: usize) -> bool {
        start < self.end() && self.base < start.saturating_add(len)
    }

    /// Target rows packed for the GPU.
    fn pack(&self, vram: &[u8]) -> Vec<u8> {
        let mut out = Vec::with_capacity(self.width * self.height * 4);
        for y in 0..self.height {
            let row = &vram[self.base + y * self.stride..][..self.width * 4];
            match self.kind {
                Kind::Color => out.extend_from_slice(row),
                Kind::Depth => out.extend(row.chunks_exact(4).flat_map(|b| [b[3], b[2], b[1], b[0]])),
            }
        }
        out
    }

    fn unpack(&self, vram: &mut [u8], pixels: &[u8]) {
        for (y, source) in pixels.chunks_exact(self.width * 4).enumerate() {
            let row = &mut vram[self.base + y * self.stride..][..self.width * 4];
            match self.kind {
                Kind::Color => row.copy_from_slice(source),
                Kind::Depth => {
                    for (to, from) in row.chunks_exact_mut(4).zip(source.chunks_exact(4)) {
                        to.copy_from_slice(&[from[3], from[2], from[1], from[0]]);
                    }
                }
            }
        }
    }
}

struct TextureEntry {
    id: u32,
    used: u64,
}

/// What identifies a texture image: its description and, for one in VRAM, the
/// write counters of the pages it covers.
#[derive(Clone, PartialEq, Eq, Hash)]
struct TextureKey {
    place: (bool, usize),
    size: (u32, u32),
    wide: bool,
    version: u64,
}

#[derive(Default)]
struct Engine {
    surfaces: Vec<Surface>,
    pipelines: HashSet<u64>,
    textures: HashMap<TextureKey, TextureEntry>,
    /// Internal textures are identified by address, so keep them alive.
    held: HashMap<usize, std::sync::Arc<[u8]>>,
    next_id: u32,
    draws: u64,
    readbacks: u64,
    /// Writes to each VRAM page, for `TextureKey::version`.
    page_writes: Vec<u64>,
}

thread_local! {
    static ENGINE: RefCell<Engine> = RefCell::default();
    /// Address range covering every surface; empty when there is none.
    static BOUNDS: Cell<(usize, usize)> = const { Cell::new((usize::MAX, 0)) };
}

/// Counters for the page's debugger: draws, readbacks, surfaces, textures.
pub fn statistics() -> [u64; 4] {
    ENGINE.with_borrow(|e| [e.draws, e.readbacks, e.surfaces.len() as u64, e.textures.len() as u64])
}

/// Forget everything on the GPU, for a new machine.
pub fn reset() {
    ENGINE.with_borrow_mut(|engine| {
        for surface in std::mem::take(&mut engine.surfaces) {
            command(&[DESTROY, surface.id]);
        }
        for (_, texture) in engine.textures.drain() {
            command(&[DROP_TEXTURE, texture.id]);
        }
        engine.held.clear();
        engine.page_writes.clear();
        engine.update_bounds();
    });
}

pub fn available() -> bool {
    web_host::gpu_available()
}

pub fn is_stale(start: usize, len: usize) -> bool {
    let (low, high) = BOUNDS.get();
    start < high
        && low < start.saturating_add(len)
        && ENGINE.with_borrow(|e| e.surfaces.iter().any(|s| s.stale && s.overlaps(start, len)))
}

pub fn before_read(vram: &mut [u8], start: usize, len: usize) {
    if is_stale(start, len) {
        ENGINE.with_borrow_mut(|engine| engine.write_back(vram, start, len));
    }
}

pub fn before_write(vram: &mut [u8], start: usize, len: usize) {
    if len == 0 {
        return;
    }
    before_read(vram, start, len);
    let (low, high) = BOUNDS.get();
    ENGINE.with_borrow_mut(|engine| {
        if start < high && low < start.saturating_add(len) {
            engine.discard(start, len);
        }
        engine.count_writes(vram.len(), start, len);
    });
}

fn command(words: &[u32]) {
    web_host::gpu_command(words, &[]);
}

impl Engine {
    fn update_bounds(&self) {
        BOUNDS.set(self.surfaces.iter().fold((usize::MAX, 0), |(low, high), surface| {
            (low.min(surface.base), high.max(surface.end()))
        }));
    }

    fn count_writes(&mut self, vram_len: usize, start: usize, len: usize) {
        self.page_writes.resize(vram_len.div_ceil(PAGE), 0);
        let last = (start + len - 1) / PAGE;
        for writes in &mut self.page_writes[start / PAGE..=last] {
            *writes += 1;
        }
    }

    fn write_back(&mut self, vram: &mut [u8], start: usize, len: usize) {
        for n in 0..self.surfaces.len() {
            let surface = &mut self.surfaces[n];
            if !surface.stale || !surface.overlaps(start, len) {
                continue;
            }
            surface.stale = false;
            let mut pixels = vec![0; surface.width * surface.height * 4];
            // A lost device leaves VRAM as it was; `available` is false then.
            if web_host::gpu_read(surface.id, &mut pixels) {
                surface.unpack(vram, &pixels);
            }
            self.readbacks += 1;
        }
    }

    /// Drop the surfaces in a range whose contents are already in VRAM or
    /// about to be replaced.
    fn discard(&mut self, start: usize, len: usize) {
        self.surfaces.retain(|surface| {
            let keep = !surface.overlaps(start, len);
            if !keep {
                command(&[DESTROY, surface.id]);
            }
            keep
        });
        self.update_bounds();
    }

    fn allocate_id(&mut self) -> u32 {
        self.next_id += 1;
        self.next_id
    }

    /// The GPU image of one target plane. A new one is filled from VRAM,
    /// unless the caller overwrites it (`upload` false). Marks it newer than
    /// VRAM when the caller draws to it.
    fn surface(&mut self, vram: &mut [u8], kind: Kind, target: &Target, upload: bool, draws: bool) -> u32 {
        let (base, stride) = match kind {
            Kind::Color => (target.color_base as usize, target.color_stride as usize),
            Kind::Depth => (target.z_base as usize, target.z_stride as usize),
        };
        let mut wanted = Surface {
            id: 0,
            kind,
            base,
            stride,
            width: target.width as usize,
            height: target.height as usize,
            stale: draws,
        };
        let len = wanted.end() - base;
        if draws {
            self.count_writes(vram.len(), base, len);
        }
        if let Some(surface) = self.surfaces.iter_mut().find(|s| {
            (s.kind, s.base, s.stride, s.width, s.height) == (kind, base, stride, wanted.width, wanted.height)
        }) {
            surface.stale |= draws;
            return surface.id;
        }
        self.write_back(vram, base, len);
        self.discard(base, len);
        wanted.id = self.allocate_id();
        let header = [CREATE, wanted.id, wanted.width as u32, wanted.height as u32];
        let pixels = if upload { wanted.pack(vram) } else { Vec::new() };
        web_host::gpu_command(&header, &pixels);
        let id = wanted.id;
        self.surfaces.push(wanted);
        self.update_bounds();
        id
    }

    fn texture(&mut self, vram: &mut [u8], texture: &Texture) -> u32 {
        let size = (texture.width, texture.height);
        let wide = texture.format == super::super::texture::Format::Rgba8888;
        let key = match &texture.storage {
            Storage::Vram(base) => {
                let base = *base as usize;
                let len = size.0 as usize * size.1 as usize * if wide { 4 } else { 2 };
                self.write_back(vram, base, len);
                self.page_writes.resize(vram.len().div_ceil(PAGE), 0);
                let version = self.page_writes[base / PAGE..=(base + len - 1) / PAGE].iter().sum();
                TextureKey { place: (true, base), size, wide, version }
            }
            Storage::Internal(data) => {
                let place = (false, data.as_ptr() as usize);
                self.held.entry(place.1).or_insert_with(|| data.clone());
                TextureKey { place, size, wide, version: 0 }
            }
        };
        let used = self.draws;
        if let Some(entry) = self.textures.get_mut(&key) {
            entry.used = used;
            return entry.id;
        }
        if self.textures.len() >= MAX_TEXTURES {
            let mut ages: Vec<u64> = self.textures.values().map(|entry| entry.used).collect();
            ages.sort_unstable();
            let limit = ages[ages.len() / 2].min(used.saturating_sub(1));
            let held = &mut self.held;
            self.textures.retain(|key, entry| {
                let keep = entry.used > limit;
                if !keep {
                    command(&[DROP_TEXTURE, entry.id]);
                    if !key.place.0 {
                        held.remove(&key.place.1);
                    }
                }
                keep
            });
        }
        let id = self.allocate_id();
        let (width, height, rgba) = texture.rgba8(vram, 0, 0);
        web_host::gpu_command(&[TEXTURE, id, width, height], &rgba);
        self.textures.insert(key, TextureEntry { id, used });
        id
    }
}

/// Fill the color and/or depth plane of `target` on the GPU. `color` is the
/// 4x4 pattern of RGBA bytes that the dithered clear color makes. Returns
/// false when the caller must clear VRAM itself.
pub fn clear_target(vram: &mut [u8], target: &Target, color: Option<[[u8; 4]; 16]>, depth: Option<f32>) -> bool {
    if !available() {
        return false;
    }
    ENGINE.with_borrow_mut(|engine| {
        let mut fill = |kind, pattern: [u32; 16]| {
            let id = engine.surface(vram, kind, target, false, true);
            let mut words = vec![FILL, id, target.width, target.height];
            words.extend(pattern);
            command(&words);
        };
        if let Some(pattern) = color {
            fill(Kind::Color, pattern.map(u32::from_le_bytes));
        }
        if let Some(value) = depth {
            fill(Kind::Depth, [value.to_bits(); 16]);
        }
    });
    true
}

/// Outputs of the vertex program for every vertex, as `draw_v2` computes them.
fn run_vertices(
    vs: &Program,
    constants: &[[f32; 4]; CONSTANTS],
    attributes: &[[f32; 4]],
) -> Vec<pipeline::ClipVertex> {
    let count = attributes.len() / ATTRIBUTES;
    let mut out = Vec::with_capacity(count);
    for first in (0..count).step_by(LANES) {
        let mut machine = Machine::new(vs, constants);
        let lanes = (count - first).min(LANES);
        for slot in 0..ATTRIBUTES {
            for lane in 0..LANES {
                let value = if lane < lanes {
                    attributes[(first + lane) * ATTRIBUTES + slot]
                } else {
                    [0.0, 0.0, 0.0, 1.0]
                };
                for c in 0..4 {
                    machine.inputs[slot][c][lane] = value[c];
                }
            }
        }
        machine.run(None);
        for lane in 0..lanes {
            let o = |k: usize| -> [f32; 4] { std::array::from_fn(|c| machine.outputs[k][c][lane]) };
            out.push(pipeline::ClipVertex { position: o(0), varyings: std::array::from_fn(|k| o(k + 1)) });
        }
    }
    out
}

/// Queue one `DRAW_V2`. `None` when the page has no usable WebGPU device.
pub fn draw_target(
    mem: &mut [u8],
    state: &DrawState<'_>,
    vs: &Program,
    vs_constants: &[[f32; 4]; CONSTANTS],
    attributes: &[[f32; 4]],
    indices: &[u32],
    topology: u32,
) -> Option<RasterStats> {
    if !available() || indices.len() < 3 {
        return None;
    }
    let target = state.target;
    let vertices = run_vertices(vs, vs_constants, attributes);
    let vertex = |index: usize| vertices.get(index).copied();
    let input = raster_input(&target, state.rop.cull_back, vertex, indices, topology)?;
    if input.tiles == 0 {
        return Some(input.stats);
    }
    ENGINE.with_borrow_mut(|engine| {
        engine.draws += 1;
        // Textures first: sampling the current target reads it back.
        let (source, units) = raster_wgsl(state.fs);
        let mut textures = [0; SAMPLERS];
        for (unit, id) in textures.iter_mut().enumerate() {
            if units & (1 << unit) != 0 {
                *id = engine.texture(mem, &state.samplers[unit].as_ref()?.0);
            }
        }
        let key = hash_source(&source);
        if engine.pipelines.insert(key) {
            let header = [PIPELINE, key as u32, (key >> 32) as u32, u32::from(units)];
            web_host::gpu_command(&header, source.as_bytes());
        }
        let color = engine.surface(mem, Kind::Color, &target, true, true);
        let depth = engine.surface(mem, Kind::Depth, &target, true, true);
        let params = params_bytes(&target, state, input.triangle_count(), units);
        let parts = [
            params,
            bytes_of_vec4_slice(&input.triangles),
            bytes_of_constants(state.fs_constants),
            words_bytes(&input.bins),
        ];
        let mut header = vec![DRAW, key as u32, (key >> 32) as u32, color, depth, input.tiles as u32];
        header.extend(textures);
        header.extend(parts.iter().map(|part| part.len() as u32));
        web_host::gpu_command(&header, &parts.concat());
        Some(input.stats)
    })
}
