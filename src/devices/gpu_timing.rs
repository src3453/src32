//! Cycle-count model of the SGC and VPU, measured on the RTL.
//!
//! The emulator draws a command the moment its last FIFO word arrives. With
//! `gpu_timing: rtl` in config.yaml it additionally charges each command the
//! number of 48 MHz system cycles the RTL needs for it: STATUS.BUSY stays set
//! while the engine works and the FIFO occupancy registers count the commands
//! that have not started. Pixels still appear at once, so only the timing a
//! guest can observe (status polling, FIFO space, wall-clock throughput)
//! changes.
//!
//! The constants come from `tools/rtl-timing` (Icarus runs of `sgc_commands`,
//! `vpu_shaded_raster`, `vpu_geometry` and `vpu_state_commands` with ideal
//! memory: 1-cycle acks and `pixel_ready` always high). `doc/spec_gpu_timing.md`
//! lists every constant, its source and what is extrapolated.

use std::cell::{Cell, RefCell};
use std::collections::VecDeque;
use std::path::Path;
use std::rc::Rc;

/// Rectangle (exclusive upper bounds) the SGC scan loops are limited to.
#[derive(Clone, Copy, Debug)]
pub struct ClipBox {
    pub x0: i32,
    pub y0: i32,
    pub x1: i32,
    pub y1: i32,
}

impl ClipBox {
    fn width(&self) -> i64 {
        i64::from((self.x1 - self.x0).max(0))
    }
    fn height(&self) -> i64 {
        i64::from((self.y1 - self.y0).max(0))
    }

    /// Pixels of the inclusive box `[lx, hx] x [ly, hy]` that lie inside the clip.
    fn clipped_inclusive(&self, lx: i64, ly: i64, hx: i64, hy: i64) -> i64 {
        let w = hx.min(i64::from(self.x1) - 1) - lx.max(i64::from(self.x0)) + 1;
        let h = hy.min(i64::from(self.y1) - 1) - ly.max(i64::from(self.y0)) + 1;
        if w <= 0 || h <= 0 { 0 } else { w * h }
    }
}

// ---- SGC (sgc_commands.sv, ack = 1, pixel_ready = 1) ----------------------

/// LOAD (one cycle per word) + DECODE; SET_COLOR and NOP stop here.
/// The other opcodes below are totals for the whole command, FIFO load included.
const SGC_SIMPLE_EXTRA: u64 = 1;
/// A command rejected in DECODE (bad header, coordinates, empty rectangle, degenerate triangle).
const SGC_REJECT_EXTRA: u64 = 2;
const SGC_SCREEN_FILL: u64 = 13;
const SGC_RECT: u64 = 17;
const SGC_LINE: u64 = 16;
const SGC_TRIANGLE: u64 = 18;
const SGC_ELLIPSE_SETUP: u64 = 38;
const SGC_ELLIPSE_OFFSCREEN: u64 = 19;
/// BOUNDARY, TEST and EMIT per box pixel.
const SGC_ELLIPSE_PER_PIXEL: u64 = 3;
/// 32 font bytes with 8 bits each, independent of position and clipping.
const SGC_GLYPH: u64 = 367;
/// BLIT has no RTL (the RTL SGC lacks it): setup plus one cycle per source pixel, an estimate.
const SGC_BLIT_SETUP: u64 = 8;

/// Cycles the RTL SGC needs for one FIFO command (`words[0]` is the header).
/// `clip` is the surface rectangle intersected with CLIP_MIN/CLIP_MAX.
pub fn sgc_command_cycles(words: &[u32], clip: ClipBox) -> u64 {
    let len = words.len() as u64;
    let reject = len + SGC_REJECT_EXTRA;
    let Some(&header) = words.first() else {
        return 0;
    };
    let opcode = (header >> 24) as u8;
    let header_clean = header & 0x00ff_ffff == 0;
    // Coordinates are signed 16-bit values in the low half of a word.
    let coords = |range: std::ops::Range<usize>| -> Option<Vec<i64>> {
        words
            .get(range)?
            .iter()
            .map(|&w| (w & 0xffff_0000 == 0).then_some(i64::from(w as u16 as i16)))
            .collect()
    };
    match opcode {
        0x01 | 0xff => len + SGC_SIMPLE_EXTRA,
        0x14 => {
            if !header_clean {
                return reject;
            }
            SGC_SCREEN_FILL + (clip.width() * clip.height()) as u64
        }
        0x10 => match coords(1..5) {
            Some(c) if header_clean => {
                let major = (c[2] - c[0]).abs().max((c[3] - c[1]).abs());
                SGC_LINE + major as u64 + 1
            }
            _ => reject,
        },
        0x11 => match coords(1..5) {
            Some(c) if header_clean && c[2] > c[0] && c[3] > c[1] => {
                let w = (c[2].min(i64::from(clip.x1)) - c[0].max(i64::from(clip.x0))).max(0);
                let h = (c[3].min(i64::from(clip.y1)) - c[1].max(i64::from(clip.y0))).max(0);
                SGC_RECT + (w * h) as u64
            }
            _ => reject,
        },
        0x12 => match coords(1..7) {
            Some(c) if header_clean => {
                let area = (c[2] - c[0]) * (c[5] - c[1]) - (c[3] - c[1]) * (c[4] - c[0]);
                if area == 0 {
                    return reject;
                }
                let (lx, hx) = (c[0].min(c[2]).min(c[4]), c[0].max(c[2]).max(c[4]));
                let (ly, hy) = (c[1].min(c[3]).min(c[5]), c[1].max(c[3]).max(c[5]));
                SGC_TRIANGLE + clip.clipped_inclusive(lx, ly, hx, hy) as u64
            }
            _ => reject,
        },
        0x13 => {
            if header_clean && coords(1..4).is_some() {
                SGC_GLYPH
            } else {
                reject
            }
        }
        0x17 => match coords(4..6) {
            Some(c) if words.len() == 6 && header & 0xffff == 0 => {
                let (w, h) = (i64::from(words[2] & 0xffff), i64::from(words[2] >> 16));
                let cw = (c[0] + w).min(i64::from(clip.x1)) - c[0].max(i64::from(clip.x0));
                let ch = (c[1] + h).min(i64::from(clip.y1)) - c[1].max(i64::from(clip.y0));
                SGC_BLIT_SETUP + (cw.max(0) * ch.max(0)) as u64
            }
            _ => reject,
        },
        0x15 | 0x16 => match coords(1..5) {
            Some(c) if header_clean && c[2] >= 0 && c[3] >= 0 => {
                let (lx, hx) = (c[0] - c[2], c[0] + c[2]);
                let (ly, hy) = (c[1] - c[3], c[1] + c[3]);
                if hx < i64::from(clip.x0)
                    || hy < i64::from(clip.y0)
                    || lx >= i64::from(clip.x1)
                    || ly >= i64::from(clip.y1)
                {
                    SGC_ELLIPSE_OFFSCREEN
                } else {
                    let pixels = clip.clipped_inclusive(lx, ly, hx, hy) as u64;
                    SGC_ELLIPSE_SETUP + SGC_ELLIPSE_PER_PIXEL * pixels
                }
            }
            _ => reject,
        },
        _ => reject,
    }
}

// ---- VPU (vpu_shaded_raster.sv, vpu_geometry.sv, vpu_state_commands.sv) ----

/// Fragment shader variants of the RTL, by cost.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PixelShader {
    Flat,
    Gouraud,
    Textured,
    TexturedGouraud,
}

/// Per-triangle setup of the plane-equation shader: six divisions for the
/// barycentric start values and gradients, then the plane coefficients.
const fn vpu_setup_cycles(shader: PixelShader) -> u64 {
    match shader {
        PixelShader::Flat => 113,
        PixelShader::Gouraud => 150,
        PixelShader::Textured => 123,
        PixelShader::TexturedGouraud => 143,
    }
}

/// Cycles per covered pixel: the planes advance by addition, so only Gouraud's
/// perspective divide (four 4-bit-per-clock dividers, 8 cycles, in parallel) and the texel fetch cost time.
const fn vpu_pixel_cycles(shader: PixelShader) -> u64 {
    match shader {
        PixelShader::Flat => 5,
        PixelShader::Gouraud => 17,
        PixelShader::Textured => 7,
        PixelShader::TexturedGouraud => 7,
    }
}

/// Cycles to rasterize one screen-space triangle: setup, one cycle for every
/// pixel of the clipped bounding box that is not covered, and the shader for
/// every covered pixel (before the depth test). A triangle outside the screen
/// or with no area only costs the coverage setup.
pub fn vpu_raster_cycles(shader: PixelShader, bbox: u64, covered: u64) -> u64 {
    vpu_setup_cycles(shader) + bbox.saturating_sub(covered) + covered * vpu_pixel_cycles(shader)
}

const VPU_GEOMETRY_UNLIT: u64 = 15092;
const VPU_GEOMETRY_LIT_GOURAUD: (u64, u64) = (21311, 4635);
const VPU_GEOMETRY_LIT_FLAT: (u64, u64) = (20236, 1545);
/// Mean of the measured plane cases (+0.7k..+3.2k) for a clipped polygon with 4 or more vertices.
const VPU_GEOMETRY_CLIPPED: u64 = 2200;
const VPU_GEOMETRY_REJECTED: u64 = 8385;

/// Cycles of the T&L microprogram for one triangle. `lit` is `Some(gouraud)`
/// when lighting runs; `lights` counts the enabled lights; `vertices` is the
/// size of the clipped polygon (0 when the triangle is clipped away).
pub fn vpu_geometry_cycles(lit: Option<bool>, lights: u32, vertices: usize) -> u64 {
    if vertices < 3 {
        return VPU_GEOMETRY_REJECTED;
    }
    let base = match lit {
        None => VPU_GEOMETRY_UNLIT,
        Some(true) => VPU_GEOMETRY_LIT_GOURAUD.0 + VPU_GEOMETRY_LIT_GOURAUD.1 * u64::from(lights),
        Some(false) => VPU_GEOMETRY_LIT_FLAT.0 + VPU_GEOMETRY_LIT_FLAT.1 * u64::from(lights),
    };
    base + if vertices > 3 {
        VPU_GEOMETRY_CLIPPED
    } else {
        0
    }
}

/// Cycles of a v2 `DRAW_V2` (spec_VPU §11). No RTL exists yet, so this is an
/// assumption: one cycle per VS instruction and vertex plus fetch, the raster
/// setup of the textured shader per triangle, one cycle per uncovered pixel of
/// the bounding box, and one cycle per executed FS instruction plus 4 for the
/// ROP of each covered pixel. `*_executed` are totals over vertices and pixels.
pub fn vpu_v2_draw_cycles(
    vertices: u64,
    vs_executed: u64,
    fs_executed: u64,
    triangles: u64,
    bbox: u64,
    covered: u64,
) -> u64 {
    vs_executed
        + vertices * 4
        + triangles * vpu_setup_cycles(PixelShader::Textured)
        + bbox.saturating_sub(covered)
        + fs_executed
        + covered * 4
}

/// Cycles of the commands that are not triangles. `words` includes the header.
/// SET_STATE, SET_MATRIX and SET_LIGHT are measured; the rest are assumptions
/// (one cycle per word and per cleared pixel) because the RTL has no such block yet.
pub fn vpu_command_cycles(opcode: u8, words: usize, clear_pixels: u64) -> u64 {
    match opcode {
        0x01 => 6,
        0x02 => 52,
        0x15 => 51,
        0x04 => 16 + clear_pixels,
        _ => words as u64 + 2,
    }
}

// ---- Command queue timing --------------------------------------------------

/// Tracks when the engine is busy and how many FIFO words still wait for it.
/// Commands execute functionally at once; this only keeps the clock.
pub struct CommandTimer {
    clock: Rc<Cell<u64>>,
    free_at: Cell<u64>,
    /// (start cycle, words) of commands that have not started yet.
    waiting: RefCell<VecDeque<(u64, u32)>>,
}

impl CommandTimer {
    pub fn new(clock: Rc<Cell<u64>>) -> Self {
        Self {
            clock,
            free_at: Cell::new(0),
            waiting: RefCell::new(VecDeque::new()),
        }
    }

    /// Queue a command of `words` FIFO words that takes `cycles` to run.
    pub fn schedule(&self, words: u32, cycles: u64) {
        let now = self.clock.get();
        let start = self.free_at.get().max(now);
        self.free_at.set(start + cycles.max(1));
        if start > now {
            self.waiting.borrow_mut().push_back((start, words));
        }
    }

    /// FIFO words of commands that have not started.
    pub fn queued_words(&self) -> u32 {
        let now = self.clock.get();
        let mut waiting = self.waiting.borrow_mut();
        while waiting.front().is_some_and(|&(start, _)| start <= now) {
            waiting.pop_front();
        }
        waiting.iter().map(|&(_, words)| words).sum()
    }

    /// A command is running or queued.
    pub fn is_busy(&self) -> bool {
        self.clock.get() < self.free_at.get()
    }

    pub fn reset(&self) {
        self.free_at.set(0);
        self.waiting.borrow_mut().clear();
    }
}

/// `gpu_timing` in config.yaml: `rtl` (or `true`) charges RTL cycle counts, `off` (default) does not.
pub fn gpu_timing_from_config(path: &Path) -> Result<bool, String> {
    let contents = match std::fs::read_to_string(path) {
        Ok(contents) => contents,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(format!("{}: {error}", path.display())),
    };
    gpu_timing_from_yaml(&contents)
}

pub fn gpu_timing_from_yaml(contents: &str) -> Result<bool, String> {
    if contents.trim().is_empty() {
        return Ok(false);
    }
    let root: yaml_serde::Value =
        yaml_serde::from_str(contents).map_err(|error| format!("invalid YAML: {error}"))?;
    match root.get("gpu_timing") {
        None | Some(yaml_serde::Value::Null) => Ok(false),
        Some(yaml_serde::Value::Bool(value)) => Ok(*value),
        Some(yaml_serde::Value::String(text)) => match text.as_str() {
            "rtl" => Ok(true),
            "off" => Ok(false),
            _ => Err(format!(
                "`gpu_timing` must be `rtl` or `off` (got `{text}`)"
            )),
        },
        Some(_) => Err("`gpu_timing` must be `rtl` or `off`".into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SGC_RESULTS: &str = include_str!("../../tools/rtl-timing/results/sgc.json");
    const VPU_RESULTS: &str = include_str!("../../tools/rtl-timing/results/vpu.json");

    fn full_screen() -> ClipBox {
        ClipBox {
            x0: 0,
            y0: 0,
            x1: 320,
            y1: 240,
        }
    }

    /// Every measured SGC case, split into its commands, must be predicted exactly.
    #[test]
    fn sgc_model_reproduces_every_rtl_measurement() {
        let results: yaml_serde::Value = yaml_serde::from_str(SGC_RESULTS).unwrap();
        let cases = results.as_sequence().unwrap();
        assert!(cases.len() > 60);
        for case in cases {
            let label = case["label"].as_str().unwrap();
            let words: Vec<u32> = case["words"]
                .as_sequence()
                .unwrap()
                .iter()
                .map(|v| v.as_u64().unwrap() as u32)
                .collect();
            let measured = case["cycles"].as_u64().unwrap();
            let mut total = 0;
            let mut rest = &words[..];
            while !rest.is_empty() {
                let len = match (rest[0] >> 24) as u8 {
                    0x10 | 0x11 | 0x15 | 0x16 => 5,
                    0x12 => 7,
                    0x13 => 4,
                    _ => 1,
                };
                total += sgc_command_cycles(&rest[..len], full_screen());
                rest = &rest[len..];
            }
            assert_eq!(total, measured, "SGC case {label}");
        }
    }

    #[test]
    fn vpu_raster_model_matches_the_shaded_rasterizer() {
        let results: yaml_serde::Value = yaml_serde::from_str(VPU_RESULTS).unwrap();
        for case in results["shade"].as_sequence().unwrap() {
            let shader = match case["mode"].as_str().unwrap() {
                "flat" => PixelShader::Flat,
                "gouraud" => PixelShader::Gouraud,
                "tex_gouraud" => PixelShader::TexturedGouraud,
                _ => PixelShader::Textured,
            };
            let (bbox, covered, cycles) = (
                case["bbox"].as_u64().unwrap(),
                case["pixels"].as_u64().unwrap(),
                case["cycles"].as_u64().unwrap() as i64,
            );
            if bbox == 0 {
                continue;
            }
            let predicted = vpu_raster_cycles(shader, bbox, covered) as i64;
            // The flat shader varies by about one cycle per pixel with the triangle shape.
            let tolerance = if shader == PixelShader::Flat {
                3 + covered as i64 / 40
            } else {
                3
            };
            assert!(
                (predicted - cycles).abs() <= tolerance,
                "{}: predicted {predicted}, RTL {cycles}",
                case["label"].as_str().unwrap()
            );
        }
    }

    #[test]
    fn vpu_geometry_and_state_models_match_the_rtl() {
        let results: yaml_serde::Value = yaml_serde::from_str(VPU_RESULTS).unwrap();
        let geometry = |label: &str| -> u64 {
            results["geometry"]
                .as_sequence()
                .unwrap()
                .iter()
                .find(|c| c["label"].as_str() == Some(label))
                .unwrap_or_else(|| panic!("missing {label}"))["cycles"]
                .as_u64()
                .unwrap()
        };
        assert_eq!(
            vpu_geometry_cycles(None, 0, 3),
            geometry("gouraud_identity")
        );
        for lights in [1u32, 2, 3, 4, 6, 8] {
            assert_eq!(
                vpu_geometry_cycles(Some(true), lights, 3),
                geometry(&format!("lights_gouraud_{lights}")),
                "gouraud, {lights} lights"
            );
            assert_eq!(
                vpu_geometry_cycles(Some(false), lights, 3),
                geometry(&format!("lights_flat_{lights}")),
                "flat, {lights} lights"
            );
        }
        assert_eq!(vpu_geometry_cycles(None, 0, 0), geometry("fully_outside"));
        for label in [
            "clip_0_-1.5",
            "clip_0_1.5",
            "clip_1_-1.5",
            "clip_2_-0.5",
            "clip_2_1.5",
        ] {
            let err = vpu_geometry_cycles(None, 0, 4) as i64 - geometry(label) as i64;
            assert!(err.abs() <= 1000, "{label}: {err}");
        }
        for state in results["state"].as_sequence().unwrap() {
            assert_eq!(
                vpu_command_cycles(
                    state["opcode"].as_u64().unwrap() as u8,
                    state["length"].as_u64().unwrap() as usize + 1,
                    0
                ),
                state["cycles"].as_u64().unwrap()
            );
        }
    }

    #[test]
    fn clipping_reduces_the_scanned_area() {
        let rect = [0x1100_0000, 10, 10, 110, 60];
        let screen = full_screen();
        assert_eq!(sgc_command_cycles(&rect, screen), 17 + 100 * 50);
        let small = ClipBox {
            x0: 50,
            y0: 0,
            x1: 100,
            y1: 20,
        };
        assert_eq!(sgc_command_cycles(&rect, small), 17 + 50 * 10);
        // A line is not clipped: the walker runs its whole length.
        assert_eq!(
            sgc_command_cycles(&[0x1000_0000, 0, 5, 300, 5], small),
            16 + 301
        );
    }

    #[test]
    fn timer_tracks_busy_and_queued_words() {
        let clock = Rc::new(Cell::new(100));
        let timer = CommandTimer::new(Rc::clone(&clock));
        assert!(!timer.is_busy());
        timer.schedule(5, 50);
        timer.schedule(7, 30);
        assert!(timer.is_busy());
        // The first command started at once; only the second waits.
        assert_eq!(timer.queued_words(), 7);
        clock.set(149);
        assert_eq!(timer.queued_words(), 7);
        clock.set(150);
        assert_eq!(timer.queued_words(), 0);
        assert!(timer.is_busy());
        clock.set(180);
        assert!(!timer.is_busy());
        timer.schedule(1, 10);
        assert!(timer.is_busy());
        timer.reset();
        assert!(!timer.is_busy());
    }

    #[test]
    fn config_key_is_parsed() {
        assert_eq!(gpu_timing_from_yaml(""), Ok(false));
        assert_eq!(gpu_timing_from_yaml("gpu_timing: rtl"), Ok(true));
        assert_eq!(gpu_timing_from_yaml("gpu_timing: off"), Ok(false));
        assert_eq!(gpu_timing_from_yaml("gpu_timing: true"), Ok(true));
        assert!(gpu_timing_from_yaml("gpu_timing: fast").is_err());
    }
}
