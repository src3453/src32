//! Debug GUI windows for the VPU, SGC, compositor and CPU counters.
//!
//! `prepare` snapshots the devices and uploads images before the ImGui frame;
//! the `draw_*` methods only read what `prepare` stored.

use std::cell::RefCell;
use std::collections::{HashMap, VecDeque};
use std::rc::Rc;

use cpt32::cpu_select::{AnyCpu, CpuCounters};
use cpt32::devices::debug::{CommandRecord, DebugImage};
use cpt32::devices::sgc::sgc::{self, SgcSnapshot};
use cpt32::devices::vdp::vdp::{CompositorDebugInfo, PixelSources, Vdp};
use cpt32::devices::vpu::asm;
use cpt32::devices::vpu::shader::Stage;
use cpt32::devices::vpu::vpu::{self, VpuSnapshot};
use imgui::{Condition, ProgressBar, TableFlags, TextureId, Ui};
use imgui_wgpu::{Renderer, Texture, TextureConfig};

use crate::debug_disk::DiskView;

pub(crate) const HISTORY: usize = 180;
pub(crate) const HEADING: [f32; 4] = [0.55, 0.80, 1.0, 1.0];
const BAD: [f32; 4] = [1.0, 0.45, 0.45, 1.0];

/// Which windows are open this frame.
#[derive(Clone, Copy, Default)]
pub struct Visibility {
    pub sgc: bool,
    pub vpu: bool,
    pub compositor: bool,
    pub cpu: bool,
    pub disk: bool,
}

// ---- textures ----------------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
enum Slot {
    SgcOutput,
    SgcDisplay,
    SgcSurface,
    VpuColor,
    VpuDisplay,
    VpuDepth,
    VpuTexture,
    Composite,
    Source(usize),
    Plane(usize),
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Alpha {
    /// Transparent pixels show a checkerboard.
    Checker,
    /// Alpha is ignored.
    Opaque,
}

struct Shown {
    id: TextureId,
    size: (usize, usize),
    /// The unmodified pixels, for the hover readout.
    image: DebugImage,
}

#[derive(Default)]
struct Images {
    shown: HashMap<Slot, Shown>,
    /// Slots filled by the current `prepare`.
    live: Vec<Slot>,
}

impl Images {
    fn set(
        &mut self,
        slot: Slot,
        image: DebugImage,
        alpha: Alpha,
        renderer: &mut Renderer,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
    ) {
        let size = (image.width, image.height);
        let limit = device.limits().max_texture_dimension_2d as usize;
        if size.0 == 0 || size.1 == 0 || size.0 > limit || size.1 > limit {
            return;
        }
        let mut pixels = image.rgba.clone();
        for (index, pixel) in pixels.chunks_exact_mut(4).enumerate() {
            if alpha == Alpha::Checker && pixel[3] != 255 {
                let (x, y) = (index % size.0, index / size.0);
                let under = if (x / 8 + y / 8) % 2 == 0 { 40 } else { 72 };
                let a = u32::from(pixel[3]);
                for channel in &mut pixel[..3] {
                    *channel = ((u32::from(*channel) * a + under * (255 - a)) / 255) as u8;
                }
            }
            pixel[3] = 255;
        }
        let reuse = self
            .shown
            .get(&slot)
            .filter(|shown| shown.size == size)
            .map(|shown| shown.id);
        let id = match reuse {
            Some(id) => id,
            None => {
                let texture = Texture::new(
                    device,
                    renderer,
                    TextureConfig {
                        size: wgpu::Extent3d {
                            width: size.0 as u32,
                            height: size.1 as u32,
                            depth_or_array_layers: 1,
                        },
                        label: Some("CPT32 debug image"),
                        format: Some(wgpu::TextureFormat::Rgba8UnormSrgb),
                        sampler_desc: wgpu::SamplerDescriptor {
                            mag_filter: wgpu::FilterMode::Nearest,
                            min_filter: wgpu::FilterMode::Nearest,
                            ..Default::default()
                        },
                        ..Default::default()
                    },
                );
                match self.shown.get(&slot) {
                    Some(old) => {
                        renderer.textures.replace(old.id, texture);
                        old.id
                    }
                    None => renderer.textures.insert(texture),
                }
            }
        };
        if let Some(texture) = renderer.textures.get(id) {
            texture.write(queue, &pixels, size.0 as u32, size.1 as u32);
        }
        self.shown.insert(slot, Shown { id, size, image });
        self.live.push(slot);
    }

    /// Draws a slot `width` pixels wide (at most; `None` = the window width)
    /// and returns the pixel under the mouse.
    fn draw(&self, ui: &Ui, slot: Slot, width: Option<f32>) -> Option<(usize, usize)> {
        let Some(shown) = self.shown.get(&slot).filter(|_| self.live.contains(&slot)) else {
            ui.text_disabled("(no image)");
            return None;
        };
        let (w, h) = (shown.size.0 as f32, shown.size.1 as f32);
        let width = width
            .unwrap_or_else(|| ui.content_region_avail()[0].min(w * 4.0))
            .max(32.0);
        let size = [width, width * h / w];
        imgui::Image::new(shown.id, size).build(ui);
        if !ui.is_item_hovered() {
            return None;
        }
        let (origin, mouse) = (ui.item_rect_min(), ui.io().mouse_pos);
        let x = ((mouse[0] - origin[0]) / size[0] * w).clamp(0.0, w - 1.0) as usize;
        let y = ((mouse[1] - origin[1]) / size[1] * h).clamp(0.0, h - 1.0) as usize;
        Some((x, y))
    }

    /// `draw` with the pixel value as a tooltip.
    fn draw_inspectable(&self, ui: &Ui, slot: Slot, width: Option<f32>) {
        if let Some((x, y)) = self.draw(ui, slot, width) {
            let [r, g, b, a] = self.shown[&slot].image.pixel(x, y);
            ui.tooltip_text(format!(
                "({x}, {y})  R {r:02X} G {g:02X} B {b:02X} A {a:02X}"
            ));
        }
    }
}

/// The tab a window showed last frame; only its images are rebuilt.
#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Tab {
    #[default]
    Other,
    Surfaces,
    Framebuffers,
    Textures,
    Preview,
    Sources,
    Planes,
}

// ---- command log ---------------------------------------------------------------

#[derive(Default)]
struct LogView {
    entries: Vec<CommandRecord>,
    total: u64,
    frozen: bool,
    clear_requested: bool,
    selected: Option<u64>,
}

impl LogView {
    fn update(&mut self, log: Option<&cpt32::devices::debug::CommandLog>) {
        if self.frozen {
            return;
        }
        if let Some(log) = log {
            self.entries.clear();
            self.entries.extend(log.entries().iter().cloned());
            self.total = log.total();
        }
    }

    fn draw(&mut self, ui: &Ui, name: fn(u8) -> &'static str) {
        ui.checkbox("Freeze", &mut self.frozen);
        ui.same_line();
        if ui.button("Clear") {
            self.entries.clear();
            self.selected = None;
            self.clear_requested = true;
        }
        ui.same_line();
        ui.text(format!(
            "{} kept of {} executed since this window opened",
            self.entries.len(),
            self.total
        ));
        let height = (ui.content_region_avail()[1] * 0.62).max(120.0);
        ui.child_window("commands")
            .size([0.0, height])
            .border(true)
            .build(|| {
                let at_bottom = ui.scroll_y() >= ui.scroll_max_y() - 1.0;
                let mut clipper = imgui::ListClipper::new(self.entries.len() as i32).begin(ui);
                while clipper.step() {
                    for index in clipper.display_start()..clipper.display_end() {
                        let entry = &self.entries[index as usize];
                        let label = format!(
                            "{:>8} {} {:<20} {:>6} words##{}",
                            entry.seq,
                            if entry.ok { "  " } else { "!!" },
                            name(entry.opcode),
                            entry.total_words,
                            entry.seq
                        );
                        let _red =
                            (!entry.ok).then(|| ui.push_style_color(imgui::StyleColor::Text, BAD));
                        if ui
                            .selectable_config(label)
                            .selected(self.selected == Some(entry.seq))
                            .build()
                        {
                            self.selected = Some(entry.seq);
                        }
                    }
                }
                if !self.frozen && at_bottom {
                    ui.set_scroll_here_y_with_ratio(1.0);
                }
            });
        let selected = self
            .selected
            .and_then(|seq| self.entries.iter().find(|entry| entry.seq == seq));
        let Some(entry) = selected else {
            ui.text_disabled("Select a command to see its words.");
            return;
        };
        ui.child_window("words").border(true).build(|| {
            ui.text(format!(
                "#{} {} (opcode 0x{:02X}){}",
                entry.seq,
                name(entry.opcode),
                entry.opcode,
                if entry.ok { "" } else { "  raised an error" }
            ));
            for (index, &word) in entry.words.iter().enumerate() {
                ui.text(format!(
                    "[{index:>3}] 0x{word:08X}  {:>11}  {:>14.6}",
                    word as i32,
                    f32::from_bits(word)
                ));
            }
            if entry.total_words > entry.words.len() {
                ui.text_disabled(format!(
                    "... {} more words",
                    entry.total_words - entry.words.len()
                ));
            }
        });
    }
}

// ---- compositor ----------------------------------------------------------------

struct CompositorView {
    info: Option<CompositorDebugInfo>,
    size: (usize, usize),
    pixels: Vec<PixelSources>,
    sources: [bool; 4],
    planes: [bool; 8],
    live: bool,
    probe: (usize, usize),
    tab: Tab,
}

impl Default for CompositorView {
    fn default() -> Self {
        Self {
            info: None,
            size: (0, 0),
            pixels: Vec::new(),
            sources: [true; 4],
            planes: [true; 8],
            live: true,
            probe: (0, 0),
            tab: Tab::Other,
        }
    }
}

impl CompositorView {
    fn gp_mask(&self) -> u8 {
        (0..8).fold(0, |mask, gp| mask | u8::from(self.planes[gp]) << gp)
    }

    fn capture(&mut self, vdp: &Vdp) {
        self.info = Some(vdp.compositor_debug_info());
        if self.tab == Tab::Other || (!self.live && !self.pixels.is_empty()) {
            return;
        }
        let framebuffer = vdp.framebuffer();
        let (width, height) = framebuffer.dimensions();
        self.size = (width, height);
        self.pixels.clear();
        for y in 0..height {
            for x in 0..width {
                match framebuffer.pixel_sources(x, y) {
                    Some(sources) => self.pixels.push(sources),
                    None => {
                        self.pixels.clear();
                        return;
                    }
                }
            }
        }
    }

    fn image(&self, pixel: impl Fn(&PixelSources) -> [u8; 4]) -> DebugImage {
        let (width, height) = self.size;
        DebugImage {
            width,
            height,
            rgba: self.pixels.iter().flat_map(pixel).collect(),
        }
    }
}

// ---- CPU counters --------------------------------------------------------------

#[derive(Clone, Copy, Default)]
struct Ratio {
    hits: u128,
    total: u128,
}

impl Ratio {
    fn new(hits: u128, misses: u128) -> Self {
        Self {
            hits,
            total: hits + misses,
        }
    }

    fn percent(self) -> Option<f64> {
        (self.total != 0).then(|| self.hits as f64 * 100.0 / self.total as f64)
    }
}

/// The rates of one counter interval. A structure the CPU lacks is `None`.
#[derive(Clone, Copy, Default)]
struct Rates {
    decode: Option<Ratio>,
    l1_i: Option<Ratio>,
    l1_d: Option<Ratio>,
    native: Option<Ratio>,
    grouped: Option<Ratio>,
    stall: Option<Ratio>,
}

const RATE_NAMES: [&str; 6] = [
    "Decode cache hit rate",
    "L1 instruction cache hit rate",
    "L1 data cache hit rate",
    "JIT native instruction share",
    "Grouped issue cycles",
    "Pipeline stall cycle share",
];

impl Rates {
    fn list(self) -> [Option<Ratio>; 6] {
        [
            self.decode,
            self.l1_i,
            self.l1_d,
            self.native,
            self.grouped,
            self.stall,
        ]
    }

    /// Rates between `before` and `now`; `before` of all zeroes gives totals.
    fn between(now: &CpuCounters, before: Option<&CpuCounters>) -> Self {
        let delta = |new: u128, old: u128| new.saturating_sub(old);
        let instructions = delta(now.instructions, before.map_or(0, |b| b.instructions));
        let cycles = delta(now.cycles, before.map_or(0, |b| b.cycles));
        let decode = now.decode_cache.map(|(hits, misses)| {
            let (h, m) = before.and_then(|b| b.decode_cache).unwrap_or((0, 0));
            Ratio::new(delta(hits, h), delta(misses, m))
        });
        // The L1 counters are 32-bit and wrap.
        let l1 = now.l1.map(|(ih, im, dh, dm)| {
            let (a, b, c, d) = before.and_then(|b| b.l1).unwrap_or((0, 0, 0, 0));
            let wrap = |new: u32, old: u32| u128::from(new.wrapping_sub(old));
            (
                Ratio::new(wrap(ih, a), wrap(im, b)),
                Ratio::new(wrap(dh, c), wrap(dm, d)),
            )
        });
        let native = now.jit.map(|jit| Ratio {
            hits: delta(
                jit.native_instructions,
                before
                    .and_then(|b| b.jit)
                    .map_or(0, |j| j.native_instructions),
            )
            .min(instructions),
            total: instructions,
        });
        let grouped = now.dispatch.map(|stats| {
            let old = before.and_then(|b| b.dispatch).unwrap_or_default();
            Ratio {
                hits: u128::from(stats.grouped_cycles.saturating_sub(old.grouped_cycles)),
                total: u128::from(stats.issue_cycles.saturating_sub(old.issue_cycles)),
            }
        });
        let stall = now.pipeline.map(|(stalls, _)| Ratio {
            hits: delta(stalls, before.and_then(|b| b.pipeline).map_or(0, |p| p.0)).min(cycles),
            total: cycles,
        });
        Self {
            decode,
            l1_i: l1.map(|l| l.0),
            l1_d: l1.map(|l| l.1),
            native,
            grouped,
            stall,
        }
    }
}

/// `now` with every running total counted from `base`. Gauges (cached blocks,
/// code bytes) and the SDRAM maximum stall keep their current values.
fn counters_since(now: &CpuCounters, base: &CpuCounters) -> CpuCounters {
    let mut out = *now;
    out.cycles = now.cycles.saturating_sub(base.cycles);
    out.instructions = now.instructions.saturating_sub(base.instructions);
    out.spin_skipped_cycles = now
        .spin_skipped_cycles
        .saturating_sub(base.spin_skipped_cycles);
    if let (Some((hits, misses)), Some((h, m))) = (&mut out.decode_cache, base.decode_cache) {
        *hits = hits.saturating_sub(h);
        *misses = misses.saturating_sub(m);
    }
    if let (Some(l1), Some(old)) = (&mut out.l1, base.l1) {
        // The L1 counters are 32-bit and wrap.
        *l1 = (
            l1.0.wrapping_sub(old.0),
            l1.1.wrapping_sub(old.1),
            l1.2.wrapping_sub(old.2),
            l1.3.wrapping_sub(old.3),
        );
    }
    if let (Some((stalls, flushes)), Some((s, f))) = (&mut out.pipeline, base.pipeline) {
        *stalls = stalls.saturating_sub(s);
        *flushes = flushes.saturating_sub(f);
    }
    if let (Some(jit), Some(old)) = (&mut out.jit, base.jit) {
        jit.batch_compilations = jit
            .batch_compilations
            .saturating_sub(old.batch_compilations);
        jit.native_batches = jit.native_batches.saturating_sub(old.native_batches);
        jit.batched_instructions = jit
            .batched_instructions
            .saturating_sub(old.batched_instructions);
        jit.compilations = jit.compilations.saturating_sub(old.compilations);
        jit.compile_time = jit.compile_time.saturating_sub(old.compile_time);
        jit.compile_failures = jit.compile_failures.saturating_sub(old.compile_failures);
        jit.native_instructions = jit
            .native_instructions
            .saturating_sub(old.native_instructions);
        jit.fallback_cycles = jit.fallback_cycles.saturating_sub(old.fallback_cycles);
        jit.invalidations = jit.invalidations.saturating_sub(old.invalidations);
        jit.cache_resets = jit.cache_resets.saturating_sub(old.cache_resets);
        jit.memory_helper_calls = jit
            .memory_helper_calls
            .saturating_sub(old.memory_helper_calls);
        jit.fast_page_fills = jit.fast_page_fills.saturating_sub(old.fast_page_fills);
    }
    if let (Some(stats), Some(old)) = (&mut out.dispatch, base.dispatch) {
        stats.issue_cycles = stats.issue_cycles.saturating_sub(old.issue_cycles);
        stats.grouped_cycles = stats.grouped_cycles.saturating_sub(old.grouped_cycles);
        stats.splits = stats.splits.saturating_sub(old.splits);
        stats.stall_cycles = stats.stall_cycles.saturating_sub(old.stall_cycles);
    }
    if let (Some(sdram), Some(old)) = (&mut out.sdram, base.sdram) {
        for (stats, old) in [
            (&mut sdram.reads, old.reads),
            (&mut sdram.writes, old.writes),
            (&mut sdram.fills, old.fills),
        ] {
            stats.count = stats.count.saturating_sub(old.count);
            stats.stall_cycles = stats.stall_cycles.saturating_sub(old.stall_cycles);
        }
    }
    out
}

#[derive(Default)]
struct CpuView {
    /// Counters at the last "Reset totals"; `None` counts from CPU reset.
    baseline: Option<CpuCounters>,
    now: Option<CpuCounters>,
    frame: Rates,
    history: [VecDeque<f32>; 6],
}

impl CpuView {
    fn sample(&mut self, counters: CpuCounters) {
        // A counter that went backwards means the CPU was reset.
        let earlier = self.now.or(self.baseline);
        if earlier.is_some_and(|old| counters.cycles < old.cycles) {
            *self = Self::default();
        }
        let advanced = self.now.is_none_or(|old| counters.cycles != old.cycles);
        if advanced {
            self.frame = Rates::between(&counters, self.now.as_ref());
            for (history, ratio) in self.history.iter_mut().zip(self.frame.list()) {
                let Some(percent) = ratio.and_then(Ratio::percent) else {
                    continue;
                };
                if history.len() == HISTORY {
                    history.pop_front();
                }
                history.push_back(percent as f32);
            }
        }
        self.now = Some(counters);
    }

    /// The counters the totals show.
    fn totals(&self) -> Option<CpuCounters> {
        let now = self.now?;
        Some(match &self.baseline {
            Some(base) => counters_since(&now, base),
            None => now,
        })
    }
}

// ---- views -----------------------------------------------------------------------

#[derive(Default)]
pub struct DebugViews {
    images: Images,
    visible: Visibility,
    sgc: Option<SgcSnapshot>,
    sgc_tab: Tab,
    sgc_log: LogView,
    vpu: Option<VpuSnapshot>,
    vpu_tab: Tab,
    vpu_log: LogView,
    vpu_shader: Option<u32>,
    vpu_texture: Option<u32>,
    vpu_face: i32,
    vpu_level: i32,
    vpu_constant_stage: usize,
    vpu_constants: Vec<(usize, [f32; 4])>,
    depth_range: Option<(f32, f32)>,
    compositor: CompositorView,
    cpu: CpuView,
    disk: DiskView,
}

impl DebugViews {
    pub fn prepare(
        &mut self,
        visible: Visibility,
        cpu: &AnyCpu,
        vdp: &Rc<RefCell<Vdp>>,
        renderer: &mut Renderer,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
    ) {
        self.visible = visible;
        self.images.live.clear();
        let vdp = vdp.borrow();

        // Command capture runs only while the window is open.
        vdp.sgc().set_debug_capture(visible.sgc);
        vdp.vpu().borrow_mut().set_debug_capture(visible.vpu);

        if visible.sgc {
            let device_sgc = vdp.sgc();
            if std::mem::take(&mut self.sgc_log.clear_requested) {
                device_sgc.clear_debug_log();
            }
            self.sgc_log.update(device_sgc.debug_log().as_ref());
            self.sgc = Some(device_sgc.debug_snapshot());
            let images = if self.sgc_tab == Tab::Surfaces {
                vec![
                    (Slot::SgcDisplay, device_sgc.debug_surface(true)),
                    (Slot::SgcSurface, device_sgc.debug_surface(false)),
                    // `render_frame` is empty while the SGC is disabled.
                    (Slot::SgcOutput, device_sgc.debug_output()),
                ]
            } else {
                Vec::new()
            };
            for (slot, image) in images {
                if let Some(image) = image {
                    self.images
                        .set(slot, image, Alpha::Checker, renderer, device, queue);
                }
            }
        }

        if visible.vpu {
            let mut device_vpu = vdp.vpu().borrow_mut();
            if std::mem::take(&mut self.vpu_log.clear_requested) {
                device_vpu.clear_debug_log();
            }
            self.vpu_log.update(device_vpu.debug_log());
            let snapshot = device_vpu.debug_snapshot();
            self.depth_range = None;
            if self.vpu_tab == Tab::Framebuffers {
                if let Some(image) = device_vpu.debug_color_target() {
                    self.images.set(
                        Slot::VpuColor,
                        image,
                        Alpha::Opaque,
                        renderer,
                        device,
                        queue,
                    );
                }
                if let Some(image) = device_vpu.debug_display() {
                    self.images.set(
                        Slot::VpuDisplay,
                        image,
                        Alpha::Checker,
                        renderer,
                        device,
                        queue,
                    );
                }
                if let Some((image, range)) = device_vpu.debug_depth_target() {
                    self.depth_range = range;
                    self.images.set(
                        Slot::VpuDepth,
                        image,
                        Alpha::Opaque,
                        renderer,
                        device,
                        queue,
                    );
                }
            }
            if !snapshot
                .textures
                .iter()
                .any(|(id, _)| Some(*id) == self.vpu_texture)
            {
                self.vpu_texture = snapshot.textures.first().map(|(id, _)| *id);
            }
            let shown = self.vpu_texture.filter(|_| self.vpu_tab == Tab::Textures);
            if let Some(image) = shown.and_then(|id| {
                device_vpu.debug_texture(
                    id,
                    self.vpu_face.max(0) as usize,
                    self.vpu_level.max(0) as u32,
                )
            }) {
                self.images.set(
                    Slot::VpuTexture,
                    image,
                    Alpha::Checker,
                    renderer,
                    device,
                    queue,
                );
            }
            self.vpu_constants = device_vpu
                .debug_constants(self.vpu_constant_stage)
                .iter()
                .enumerate()
                .filter(|(_, value)| value.iter().any(|v| v.to_bits() != 0))
                .map(|(index, value)| (index, *value))
                .collect();
            self.vpu = Some(snapshot);
        }

        if visible.compositor {
            self.compositor.capture(&vdp);
            let view = &self.compositor;
            let (sources, mask) = (view.sources, view.gp_mask());
            if view.tab == Tab::Preview && !view.pixels.is_empty() {
                let composite = view.image(|p| p.compose(sources, mask));
                self.images.set(
                    Slot::Composite,
                    composite,
                    Alpha::Opaque,
                    renderer,
                    device,
                    queue,
                );
            }
            if view.tab == Tab::Sources && !view.pixels.is_empty() {
                for source in 0..4 {
                    let image = view.image(|p| p.0[source].1);
                    self.images.set(
                        Slot::Source(source),
                        image,
                        Alpha::Checker,
                        renderer,
                        device,
                        queue,
                    );
                }
            }
            if view.tab == Tab::Planes && !view.pixels.is_empty() {
                for gp in 0..8 {
                    let image = view.image(|p| p.planes(sources)[gp]);
                    if image.rgba.chunks_exact(4).any(|pixel| pixel[3] != 0) {
                        self.images.set(
                            Slot::Plane(gp),
                            image,
                            Alpha::Checker,
                            renderer,
                            device,
                            queue,
                        );
                    }
                }
            }
        }

        if visible.cpu {
            self.cpu.sample(cpu.counters());
        } else {
            // The totals keep their starting point while the window is closed.
            self.cpu = CpuView {
                baseline: self.cpu.baseline,
                ..CpuView::default()
            };
        }

        if visible.disk {
            if self.disk.take_reset_request() {
                cpu.reset_disk_debug_stats();
            }
            self.disk
                .sample(std::time::Instant::now(), cpu.disk_debug_info());
        } else {
            self.disk = DiskView::default();
        }
    }

    pub fn draw(
        &mut self,
        ui: &Ui,
        sgc_open: &mut bool,
        vpu_open: &mut bool,
        compositor_open: &mut bool,
        cpu_open: &mut bool,
        disk_open: &mut bool,
    ) {
        // A window opened by this frame's menu click has no snapshot until the next frame.
        if self.visible.sgc && *sgc_open {
            self.draw_sgc(ui, sgc_open);
        }
        if self.visible.vpu && *vpu_open {
            self.draw_vpu(ui, vpu_open);
        }
        if self.visible.compositor && *compositor_open {
            self.draw_compositor(ui, compositor_open);
        }
        if self.visible.cpu && *cpu_open {
            self.draw_cpu(ui, cpu_open);
        }
        if self.visible.disk && *disk_open {
            self.disk.draw(ui, disk_open);
        }
    }

    fn draw_sgc(&mut self, ui: &Ui, open: &mut bool) {
        let Self {
            sgc,
            sgc_tab,
            sgc_log,
            images,
            ..
        } = self;
        let Some(state) = sgc.as_ref() else {
            return;
        };
        ui.window("SGC Debug")
            .opened(open)
            .size([760.0, 640.0], Condition::FirstUseEver)
            .build(|| {
                let Some(_tabs) = ui.tab_bar("sgc") else {
                    return;
                };
                *sgc_tab = Tab::Other;
                if let Some(_tab) = ui.tab_item("State") {
                    let (width, height, stride) = state.geometry;
                    ui.text(format!(
                        "{}  |  {}x{} -> GP{}  |  STATUS 0x{:08X}",
                        if state.enabled { "enabled" } else { "disabled" },
                        state.resolution.0,
                        state.resolution.1,
                        state.output_gp,
                        state.status
                    ));
                    ui.text(format!(
                        "SURFACE_BASE 0x{:06X}  DISPLAY_BASE 0x{:06X}  {}",
                        state.surface_base,
                        state.display_base,
                        if state.index8 { "INDEX8" } else { "RGBA8888" }
                    ));
                    ui.text(format!("Surface {width}x{height}, stride {stride} pixels"));
                    ui.text(format!(
                        "CLIP_MIN 0x{:08X}  CLIP_MAX 0x{:08X}  color index {}",
                        state.clip_min, state.clip_max, state.color_index
                    ));
                    ui.text(format!(
                        "SAT 0x{:06X}, {} sprites",
                        state.sat_base, state.sprite_count
                    ));
                    ui.separator();
                    ui.text_colored(
                        HEADING,
                        format!("FIFO: {} words of an incomplete command", state.fifo.len()),
                    );
                    for (index, word) in state.fifo.iter().enumerate() {
                        ui.text(format!("[{index}] 0x{word:08X}"));
                    }
                }
                if let Some(_tab) = ui.tab_item("Commands") {
                    sgc_log.draw(ui, sgc::opcode_name);
                }
                if let Some(_tab) = ui.tab_item("Surfaces") {
                    *sgc_tab = Tab::Surfaces;
                    ui.text_colored(
                        HEADING,
                        "Composited output (sprites under the displayed surface)",
                    );
                    images.draw_inspectable(ui, Slot::SgcOutput, None);
                    ui.text_colored(
                        HEADING,
                        format!("Displayed surface (0x{:06X})", state.display_base),
                    );
                    images.draw_inspectable(ui, Slot::SgcDisplay, None);
                    ui.text_colored(
                        HEADING,
                        format!("Draw surface (0x{:06X})", state.surface_base),
                    );
                    images.draw_inspectable(ui, Slot::SgcSurface, None);
                }
                if let Some(_tab) = ui.tab_item("Sprites") {
                    draw_sprites(ui, state);
                }
            });
    }

    fn draw_vpu(&mut self, ui: &Ui, open: &mut bool) {
        let Self {
            vpu,
            vpu_tab,
            vpu_log,
            vpu_shader,
            vpu_texture,
            vpu_face,
            vpu_level,
            vpu_constant_stage,
            vpu_constants,
            depth_range,
            images,
            ..
        } = self;
        let Some(state) = vpu.as_ref() else {
            return;
        };
        ui.window("VPU Debug")
            .opened(open)
            .size([800.0, 660.0], Condition::FirstUseEver)
            .build(|| {
                let Some(_tabs) = ui.tab_bar("vpu") else {
                    return;
                };
                *vpu_tab = Tab::Other;
                if let Some(_tab) = ui.tab_item("State") {
                    draw_vpu_state(ui, state);
                }
                if let Some(_tab) = ui.tab_item("Commands") {
                    vpu_log.draw(ui, vpu::opcode_name);
                }
                if let Some(_tab) = ui.tab_item("Framebuffers") {
                    *vpu_tab = Tab::Framebuffers;
                    let half = (ui.content_region_avail()[0] / 2.0 - 8.0).max(160.0);
                    let t = state.target;
                    ui.group(|| {
                        ui.text_colored(
                            HEADING,
                            format!("Color target 0x{:06X} (alpha ignored)", t.color_base),
                        );
                        images.draw_inspectable(ui, Slot::VpuColor, Some(half));
                    });
                    ui.same_line();
                    ui.group(|| {
                        ui.text_colored(HEADING, format!("Displayed 0x{:06X}", state.display_base));
                        images.draw_inspectable(ui, Slot::VpuDisplay, Some(half));
                    });
                    ui.text_colored(
                        HEADING,
                        format!(
                            "Depth target 0x{:06X} (near = bright, far = black)",
                            t.z_base
                        ),
                    );
                    match depth_range {
                        Some((near, far)) => ui.text(format!("Depth drawn: {near:.6} .. {far:.6}")),
                        None => ui.text_disabled("Every pixel is at the far plane"),
                    }
                    images.draw_inspectable(ui, Slot::VpuDepth, Some(half));
                }
                if let Some(_tab) = ui.tab_item("Shaders") {
                    draw_shaders(ui, state, vpu_shader);
                }
                if let Some(_tab) = ui.tab_item("Constants") {
                    ui.radio_button("Vertex", vpu_constant_stage, 0);
                    ui.same_line();
                    ui.radio_button("Fragment", vpu_constant_stage, 1);
                    ui.text_disabled("Constants that are all zero bits are not listed.");
                    ui.child_window("constants").border(true).build(|| {
                        for &(index, [x, y, z, w]) in vpu_constants.iter() {
                            ui.text(format!(
                                "c{index:<4} {x:>14.6} {y:>14.6} {z:>14.6} {w:>14.6}"
                            ));
                        }
                    });
                }
                if let Some(_tab) = ui.tab_item("Textures") {
                    *vpu_tab = Tab::Textures;
                    if state.textures.is_empty() {
                        ui.text("No textures.");
                    }
                    ui.child_window("texture list")
                        .size([250.0, 0.0])
                        .border(true)
                        .build(|| {
                            for (id, texture) in &state.textures {
                                let label = format!(
                                    "{id}: {:?} {}x{}{}##{id}",
                                    texture.format,
                                    texture.width,
                                    texture.height,
                                    if texture.cube { " cube" } else { "" }
                                );
                                if ui
                                    .selectable_config(label)
                                    .selected(*vpu_texture == Some(*id))
                                    .build()
                                {
                                    *vpu_texture = Some(*id);
                                    (*vpu_face, *vpu_level) = (0, 0);
                                }
                            }
                        });
                    ui.same_line();
                    ui.group(|| {
                        let selected = state
                            .textures
                            .iter()
                            .find(|(id, _)| Some(*id) == *vpu_texture);
                        if let Some((_, texture)) = selected {
                            ui.text(format!(
                                "{} level(s), {:?}",
                                texture.levels,
                                texture.storage_kind()
                            ));
                            let width = ui.push_item_width(120.0);
                            if texture.levels > 1 {
                                ui.slider("Level", 0, texture.levels as i32 - 1, vpu_level);
                            }
                            if texture.cube {
                                ui.slider("Face", 0, 5, vpu_face);
                            }
                            width.end();
                            images.draw_inspectable(ui, Slot::VpuTexture, None);
                        }
                    });
                }
            });
    }

    fn draw_compositor(&mut self, ui: &Ui, open: &mut bool) {
        let Self {
            compositor, images, ..
        } = self;
        ui.window("Compositor Debug")
            .opened(open)
            .size([700.0, 620.0], Condition::FirstUseEver)
            .build(|| {
                let Some(info) = compositor.info.as_ref() else {
                    return;
                };
                ui.text(format!(
                    "Display: {:?} | {} | Output: {}x{}",
                    info.display_mode,
                    if info.enabled { "enabled" } else { "disabled" },
                    info.width,
                    info.height
                ));
                ui.text("Composition order: GP0 (back) to GP7 (front)");
                let Some(_tabs) = ui.tab_bar("compositor") else {
                    return;
                };
                compositor.tab = Tab::Other;
                if let Some(_tab) = ui.tab_item("Assignments") {
                    for (gp, components) in info.gp_components.iter().enumerate() {
                        ui.text(format!("GP{gp}"));
                        if components.is_empty() {
                            ui.same_line();
                            ui.text_disabled("No configured image source");
                        }
                        for component in components {
                            ui.bullet_text(component);
                        }
                    }
                }
                if let Some(_tab) = ui.tab_item("Preview") {
                    compositor.tab = Tab::Preview;
                    ui.checkbox("Live", &mut compositor.live);
                    ui.same_line();
                    ui.text_disabled("Toggles below change only this preview.");
                    for (index, name) in PixelSources::NAMES.iter().enumerate() {
                        if index != 0 {
                            ui.same_line();
                        }
                        ui.checkbox(*name, &mut compositor.sources[index]);
                    }
                    for gp in 0..8 {
                        if gp != 0 {
                            ui.same_line();
                        }
                        ui.checkbox(format!("GP{gp}"), &mut compositor.planes[gp]);
                    }
                    if let Some(at) = images.draw(ui, Slot::Composite, None) {
                        compositor.probe = at;
                    }
                    draw_probe(ui, compositor);
                }
                if let Some(_tab) = ui.tab_item("Sources") {
                    compositor.tab = Tab::Sources;
                    let half = (ui.content_region_avail()[0] / 2.0 - 8.0).max(160.0);
                    for (index, name) in PixelSources::NAMES.iter().enumerate() {
                        if index % 2 == 1 {
                            ui.same_line();
                        }
                        ui.group(|| {
                            let gp = compositor.pixels.first().map_or(0, |p| p.0[index].0);
                            ui.text_colored(HEADING, format!("{name} -> GP{gp}"));
                            images.draw_inspectable(ui, Slot::Source(index), Some(half));
                        });
                    }
                }
                if let Some(_tab) = ui.tab_item("Planes") {
                    compositor.tab = Tab::Planes;
                    let half = (ui.content_region_avail()[0] / 2.0 - 8.0).max(160.0);
                    let used: Vec<usize> = (0..8)
                        .filter(|&gp| images.live.contains(&Slot::Plane(gp)))
                        .collect();
                    if used.is_empty() {
                        ui.text("Every plane is transparent.");
                    }
                    for (position, gp) in used.into_iter().enumerate() {
                        if position % 2 == 1 {
                            ui.same_line();
                        }
                        ui.group(|| {
                            ui.text_colored(HEADING, format!("GP{gp}"));
                            images.draw_inspectable(ui, Slot::Plane(gp), Some(half));
                        });
                    }
                }
            });
    }

    fn draw_cpu(&mut self, ui: &Ui, open: &mut bool) {
        let view = &mut self.cpu;
        ui.window("CPU Cache / JIT Statistics")
            .opened(open)
            .size([620.0, 640.0], Condition::FirstUseEver)
            .build(|| {
                if ui.button("Reset totals") {
                    view.baseline = view.now;
                }
                if view.baseline.is_some() {
                    ui.same_line();
                    if ui.button("Count from CPU reset") {
                        view.baseline = None;
                    }
                }
                let Some(now) = view.totals() else {
                    return;
                };
                ui.text(format!(
                    "CPU: {}  |  {} instructions  |  {} cycles",
                    now.kind.as_str(),
                    now.instructions,
                    now.cycles
                ));
                ui.text_disabled("Rows cover the structures this CPU kind has. \"Frame\" is the last running frame.");
                let totals = Rates::between(&now, None);
                for (index, (frame, total)) in view.frame.list().into_iter().zip(totals.list()).enumerate() {
                    let Some(total) = total else {
                        continue;
                    };
                    ui.separator();
                    ui.text_colored(HEADING, RATE_NAMES[index]);
                    let frame = frame.unwrap_or_default();
                    for (label, ratio) in [("Frame", frame), ("Total", total)] {
                        // A frame without accesses keeps the bar so the
                        // rows below do not move.
                        let percent = ratio.percent();
                        ProgressBar::new((percent.unwrap_or(0.0) / 100.0) as f32)
                            .size([200.0, 14.0])
                            .overlay_text(
                                percent.map_or_else(|| "-".to_string(), |p| format!("{p:.3}%")),
                            )
                            .build(ui);
                        ui.same_line();
                        match percent {
                            Some(_) => {
                                ui.text(format!("{label}: {} / {}", ratio.hits, ratio.total));
                            }
                            None => ui.text_disabled(format!("{label}: no accesses")),
                        }
                    }
                    let values: Vec<f32> = view.history[index].iter().copied().collect();
                    if !values.is_empty() {
                        ui.plot_lines(format!("##history{index}"), &values)
                            .scale_min(0.0)
                            .scale_max(100.0)
                            .graph_size([ui.content_region_avail()[0], 36.0])
                            .build();
                    }
                }
                ui.separator();
                draw_cpu_totals(ui, &now);
            });
    }
}

fn draw_cpu_totals(ui: &Ui, now: &CpuCounters) {
    if let Some(jit) = now.jit {
        ui.text_colored(HEADING, "JIT compiler (totals)");
        ui.text(format!(
            "Compilations {} (batch {}), failures {}, compile time {:.1} ms",
            jit.compilations,
            jit.batch_compilations,
            jit.compile_failures,
            jit.compile_time.as_secs_f64() * 1_000.0
        ));
        ui.text(format!(
            "Cached blocks {}, native code {} bytes, invalidations {}, cache resets {}",
            jit.cached_blocks, jit.native_code_bytes, jit.invalidations, jit.cache_resets
        ));
        let average = jit.batched_instructions as f64 / jit.native_batches.max(1) as f64;
        ui.text(format!(
            "Native batches {} (average {average:.1} instructions)",
            jit.native_batches
        ));
        ui.text(format!(
            "Interpreter ticks {}, memory helper calls {}, fast page fills {}",
            jit.fallback_cycles, jit.memory_helper_calls, jit.fast_page_fills
        ));
    } else {
        ui.text_disabled("JIT: not in use (--cpu jit or jit-relaxed, built with --features jit)");
    }
    if let Some(stats) = now.dispatch {
        ui.text_colored(HEADING, "Grouped issue (totals)");
        ui.text(format!(
            "Issue cycles {}, grouped {}, split groups {}, stall cycles {}",
            stats.issue_cycles, stats.grouped_cycles, stats.splits, stats.stall_cycles
        ));
    }
    if let Some((stalls, flushes)) = now.pipeline {
        ui.text_colored(HEADING, "Pipeline (totals)");
        let per_thousand = flushes as f64 * 1_000.0 / now.instructions.max(1) as f64;
        ui.text(format!(
            "Stall cycles {stalls}, flushes {flushes} ({per_thousand:.2} per 1000 instructions)"
        ));
    }
    if let Some(sdram) = now.sdram {
        ui.text_colored(HEADING, "SDRAM model (totals)");
        for (name, stats) in [
            ("Reads", sdram.reads),
            ("Writes", sdram.writes),
            ("Line fills", sdram.fills),
        ] {
            let average = stats.stall_cycles as f64 / stats.count.max(1) as f64;
            ui.text(format!(
                "{name:<10} {:>12}  average stall {average:.2}, max {}",
                stats.count, stats.max_stall
            ));
        }
    }
    ui.text(format!(
        "Cycles skipped by spin-loop fast-forward: {}",
        now.spin_skipped_cycles
    ));
}

fn draw_sprites(ui: &Ui, state: &SgcSnapshot) {
    if state.sprites.is_empty() {
        ui.text("The sprite table is empty.");
        return;
    }
    let flags = TableFlags::BORDERS | TableFlags::ROW_BG | TableFlags::SCROLL_Y;
    let Some(_table) = ui.begin_table_with_flags("sprites", 8, flags) else {
        return;
    };
    for name in [
        "#", "Position", "Size", "Scale", "Pattern", "Palette", "Priority", "Flags",
    ] {
        ui.table_setup_column(name);
    }
    ui.table_headers_row();
    for sprite in &state.sprites {
        ui.table_next_row();
        let flags = format!(
            "{}{}{}",
            if sprite.flags & 1 != 0 { "on" } else { "off" },
            if sprite.flags & 2 != 0 { " flipX" } else { "" },
            if sprite.flags & 4 != 0 { " flipY" } else { "" },
        );
        for cell in [
            sprite.index.to_string(),
            format!("{}, {}", sprite.x, sprite.y),
            format!("{}x{}", sprite.width, sprite.height),
            format!("{}x{}", sprite.scale.0, sprite.scale.1),
            format!("0x{:06X}", sprite.pattern),
            sprite.palette.to_string(),
            sprite.priority.to_string(),
            flags,
        ] {
            ui.table_next_column();
            ui.text(cell);
        }
    }
}

fn draw_vpu_state(ui: &Ui, state: &VpuSnapshot) {
    let id = |id: Option<u32>| id.map_or_else(|| "built-in".to_string(), |id| id.to_string());
    ui.text(format!(
        "{}x{} -> GP{}  |  STATUS 0x{:08X}  |  FIFO {} words  |  {} rasterizer",
        state.resolution.0,
        state.resolution.1,
        state.output_gp,
        state.status,
        state.fifo_depth,
        if state.gpu { "GPU (WGSL)" } else { "CPU" }
    ));
    if state.status & vpu::STATUS_ERROR_BITS != 0 {
        ui.text_colored(BAD, "A command or target error is set.");
    }
    if let Some((opcode, left)) = state.pending {
        ui.text(format!(
            "Receiving {}: {left} payload words left",
            vpu::opcode_name(opcode)
        ));
    }
    let t = state.target;
    ui.text(format!(
        "Target {}x{}: color 0x{:06X} (stride {}), depth 0x{:06X} (stride {})",
        t.width, t.height, t.color_base, t.color_stride, t.z_base, t.z_stride
    ));
    ui.text(format!("DISPLAY_BASE 0x{:06X}", state.display_base));
    ui.text(format!(
        "Cycles charged for the last command: {}",
        state.last_draw_cycles
    ));
    ui.separator();
    ui.text_colored(HEADING, "Raster state");
    let rop = state.rop;
    const DEPTH: [&str; 7] = [
        "NEVER", "LESS", "LEQUAL", "EQUAL", "GEQUAL", "GREATER", "ALWAYS",
    ];
    ui.text(format!(
        "Cull back {}  |  depth test {} ({}), write {}  |  write mask 0x{:X}  |  {}",
        rop.cull_back,
        rop.depth_test,
        DEPTH.get(rop.depth_func as usize).unwrap_or(&"?"),
        rop.depth_write,
        rop.write_mask,
        if rop.color888 { "RGB888" } else { "RGB555" }
    ));
    let blend = rop.blend;
    ui.text(format!(
        "Blend {}: rgb src {} dst {} op {}, alpha src {} dst {} op {}, constant {:?}",
        if blend.enabled { "on" } else { "off" },
        blend.rgb.src,
        blend.rgb.dst,
        blend.rgb.op,
        blend.alpha.src,
        blend.alpha.dst,
        blend.alpha.op,
        blend.constant
    ));
    ui.separator();
    ui.text_colored(HEADING, "Draw state");
    ui.text(format!(
        "Vertex program {}, fragment program {}",
        id(state.bound[0]),
        id(state.bound[1])
    ));
    ui.text(format!(
        "v1: shading mode {}, lighting {}, {} light(s) enabled",
        state.shading_mode, state.lighting_enabled, state.enabled_lights
    ));
    match &state.layout {
        Some((stride, attributes)) => {
            ui.text(format!("Vertex stride {stride} bytes"));
            const KIND: [&str; 4] = ["f32", "unorm8", "s16", "u16"];
            for &(slot, kind, components, offset) in attributes {
                ui.bullet_text(format!(
                    "v{slot}: {} x{components} at +{offset}",
                    KIND.get(kind as usize).unwrap_or(&"?")
                ));
            }
        }
        None => ui.text_disabled("No vertex attribute layout"),
    }
    for (unit, (texture, mode)) in state.samplers.iter().enumerate() {
        if let Some(texture) = texture {
            ui.text(format!("s{unit}: texture {texture}, {mode:?}"));
        }
    }
    ui.text(format!("Models: {}", state.models.len()));
    for (id, triangles) in &state.models {
        ui.bullet_text(format!("{id}: {triangles} triangles"));
    }
    if ui.collapsing_header("v1 matrices", imgui::TreeNodeFlags::empty()) {
        for (name, matrix) in ["Model", "View", "Projection"].iter().zip(&state.matrices) {
            ui.text(*name);
            for row in matrix.chunks_exact(4) {
                ui.text(format!(
                    "{:>12.5} {:>12.5} {:>12.5} {:>12.5}",
                    row[0], row[1], row[2], row[3]
                ));
            }
        }
    }
}

fn draw_shaders(ui: &Ui, state: &VpuSnapshot, selected: &mut Option<u32>) {
    if state.shaders.is_empty() {
        ui.text("No shader programs have been uploaded.");
        return;
    }
    if !state.shaders.iter().any(|(id, _)| Some(*id) == *selected) {
        *selected = state
            .bound
            .into_iter()
            .flatten()
            .next()
            .or(state.shaders.first().map(|s| s.0));
    }
    ui.child_window("programs")
        .size([220.0, 0.0])
        .border(true)
        .build(|| {
            for (id, program) in &state.shaders {
                let stage = if program.stage == Stage::Vertex {
                    "VS"
                } else {
                    "FS"
                };
                let bound = if state.bound.contains(&Some(*id)) {
                    " (bound)"
                } else {
                    ""
                };
                let label = format!("{id}: {stage} {} instr{bound}##{id}", program.code.len());
                if ui
                    .selectable_config(label)
                    .selected(*selected == Some(*id))
                    .build()
                {
                    *selected = Some(*id);
                }
            }
        });
    ui.same_line();
    let Some((_, program)) = state.shaders.iter().find(|(id, _)| Some(*id) == *selected) else {
        return;
    };
    ui.child_window("listing")
        .border(true)
        .horizontal_scrollbar(true)
        .build(|| {
            ui.text(format!(
                "VSIv{}  {:?}  worst case {} instructions{}{}",
                program.isa,
                program.precision,
                program.cost,
                if program.writes_depth {
                    "  writes depth"
                } else {
                    ""
                },
                if program.kills { "  uses kill" } else { "" }
            ));
            ui.text(format!(
                "inputs 0x{:04X}  outputs 0x{:04X}  samplers 0x{:02X}",
                program.inputs_read, program.outputs_written, program.samplers_used
            ));
            ui.separator();
            ui.text_colored(HEADING, asm::directive(program));
            for (index, instruction) in program.code.iter().enumerate() {
                ui.text(format!(
                    "{index:>4}  {}",
                    asm::format_instruction(instruction)
                ));
            }
        });
}

fn draw_probe(ui: &Ui, view: &CompositorView) {
    let (x, y) = view.probe;
    let Some(sources) = view
        .pixels
        .get(y * view.size.0 + x)
        .filter(|_| x < view.size.0)
    else {
        ui.text_disabled("Hover the preview to inspect a pixel.");
        return;
    };
    let hex = |[r, g, b, a]: [u8; 4]| format!("#{r:02X}{g:02X}{b:02X} A {a:3}");
    ui.text(format!(
        "Pixel ({x}, {y}) -> {}",
        hex(sources.compose(view.sources, view.gp_mask()))
    ));
    for (index, name) in PixelSources::NAMES.iter().enumerate() {
        let (gp, pixel) = sources.0[index];
        let hidden = !view.sources[index] || !view.planes[usize::from(gp & 7)];
        ui.text(format!(
            "  GP{gp}  {name:<20} {}{}",
            hex(pixel),
            if hidden { "  (hidden)" } else { "" }
        ));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use cpt32::cpu_select::CpuKind;

    fn counters(instructions: u128, decode: (u128, u128)) -> CpuCounters {
        CpuCounters {
            kind: CpuKind::Cached,
            cycles: instructions,
            instructions,
            decode_cache: Some(decode),
            l1: None,
            pipeline: None,
            jit: None,
            dispatch: None,
            sdram: None,
            spin_skipped_cycles: 0,
        }
    }

    #[test]
    fn frame_rates_use_the_counter_deltas() {
        let mut view = CpuView::default();
        view.sample(counters(100, (50, 50)));
        view.sample(counters(200, (140, 60)));
        assert_eq!(view.frame.decode.and_then(Ratio::percent), Some(90.0));
        // A paused frame keeps the last rates; a reset starts over.
        view.sample(counters(200, (140, 60)));
        assert_eq!(view.history[0].len(), 2);
        view.sample(counters(10, (1, 1)));
        assert_eq!(view.history[0].len(), 1);
    }

    #[test]
    fn reset_totals_count_from_the_button_until_a_cpu_reset() {
        let mut view = CpuView::default();
        view.sample(counters(100, (50, 50)));
        view.baseline = view.now;
        view.sample(counters(130, (70, 60)));
        let totals = view.totals().unwrap();
        assert_eq!(totals.instructions, 30);
        assert_eq!(totals.decode_cache, Some((20, 10)));
        view.sample(counters(5, (1, 1)));
        assert_eq!(view.totals().unwrap().instructions, 5);
    }

    #[test]
    fn l1_counters_wrap() {
        let mut before = counters(0, (0, 0));
        before.l1 = Some((u32::MAX, 0, 0, 0));
        let mut now = counters(8, (0, 0));
        now.l1 = Some((2, 1, 0, 0));
        let rates = Rates::between(&now, Some(&before));
        let l1_i = rates.l1_i.unwrap();
        assert_eq!((l1_i.hits, l1_i.total), (3, 4));
    }
}
