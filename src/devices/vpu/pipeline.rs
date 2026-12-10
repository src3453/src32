//! The VPU v2 pipeline after the vertex stage (doc/spec_VPU.md §11.7–11.9):
//! clipping, viewport, the fixed-point rasterizer (1/16 pixel, top-left rule,
//! pixel centres), perspective-correct varyings, the FS in 2x2 quads, the depth
//! test, blending and the RGB555 output. v1 draw commands use it too, so every
//! triangle the VPU draws follows these rules.

use super::fmath;
use super::shader::{self, CONSTANTS, LANES, LodMode, Machine, Program, Reg, Sampling, VARYINGS};
use super::texture::{self, SamplerMode, Texture};
use super::vpu::{Target, rgb555_dither};

/// A vertex in clip space with its varyings (`o0`, `o1`..`o8` of the VS).
#[derive(Clone, Copy, Debug)]
pub struct ClipVertex {
    pub position: [f32; 4],
    pub varyings: [[f32; 4]; VARYINGS],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BlendEquation {
    pub src: u8,
    pub dst: u8,
    pub op: u8,
}

impl BlendEquation {
    pub fn decode(word: u32) -> Option<Self> {
        let (src, dst, op) = ((word & 0xf) as u8, (word >> 4 & 0xf) as u8, (word >> 8 & 0x7) as u8);
        (word & !0x7ff == 0 && src <= 14 && dst <= 14 && op <= 4).then_some(Self { src, dst, op })
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Blend {
    pub enabled: bool,
    pub rgb: BlendEquation,
    pub alpha: BlendEquation,
    pub constant: [u32; 4],
}

impl Blend {
    pub const DISABLED: Self = Self {
        enabled: false,
        rgb: BlendEquation { src: 1, dst: 0, op: 0 },
        alpha: BlendEquation { src: 1, dst: 0, op: 0 },
        constant: [0; 4],
    };
}

/// Raster-operation state (`SET_STATE` 2..6 and `SET_BLEND`).
#[derive(Clone, Copy, Debug)]
pub struct RopState {
    pub cull_back: bool,
    pub depth_test: bool,
    /// 0 NEVER, 1 LESS, 2 LEQUAL, 3 EQUAL, 4 GEQUAL, 5 GREATER, 6 ALWAYS.
    pub depth_func: u32,
    pub depth_write: bool,
    /// bit0 R, bit1 G, bit2 B, bit3 A.
    pub write_mask: u8,
    pub blend: Blend,
    /// `SET_STATE` 7: write the 8-bit result as is (RGB888) instead of RGB555.
    pub color888: bool,
}

impl RopState {
    pub const RESET: Self = Self {
        cull_back: false,
        depth_test: true,
        depth_func: 1,
        depth_write: true,
        write_mask: 0xf,
        blend: Blend::DISABLED,
        color888: false,
    };

    fn depth_passes(&self, z: f32, stored: f32) -> bool {
        if !self.depth_test {
            return true;
        }
        match self.depth_func {
            0 => false,
            1 => z < stored,
            2 => z <= stored,
            3 => z == stored,
            4 => z >= stored,
            5 => z > stored,
            _ => true,
        }
    }
}

/// Everything a triangle needs besides its vertices.
pub struct DrawState<'a> {
    pub target: Target,
    pub rop: RopState,
    pub fs: &'a Program,
    pub fs_constants: &'a [[f32; 4]; CONSTANTS],
    pub samplers: [Option<(Texture, SamplerMode)>; shader::SAMPLERS],
}

/// Rasterizer work for one triangle, for the timing model.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RasterStats {
    pub triangles: u64,
    pub bbox: u64,
    pub covered: u64,
    /// FS instructions executed by the covered, depth-passing lanes (reference path only).
    pub fs_executed: u64,
}

fn lerp(a: f32, b: f32, t: f32) -> f32 {
    fmath::add(a, fmath::mul(t, fmath::sub(b, a)))
}

fn clip_distance(p: &[f32; 4], plane: usize) -> f32 {
    let [x, y, z, w] = *p;
    match plane {
        0 => fmath::add(x, w),
        1 => fmath::sub(w, x),
        2 => fmath::add(y, w),
        3 => fmath::sub(w, y),
        4 => fmath::ftz(z),
        _ => fmath::sub(w, z),
    }
}

/// Sutherland–Hodgman against `-w<=x<=w`, `-w<=y<=w`, `0<=z<=w`, in that order.
pub fn clip(triangle: [ClipVertex; 3]) -> Vec<ClipVertex> {
    let mut polygon = triangle.to_vec();
    for plane in 0..6 {
        let Some(&last) = polygon.last() else { break };
        let mut previous = last;
        let mut previous_distance = clip_distance(&previous.position, plane);
        let mut out = Vec::with_capacity(polygon.len() + 1);
        for &current in &polygon {
            let distance = clip_distance(&current.position, plane);
            let (pin, cin) = (previous_distance >= 0.0, distance >= 0.0);
            if pin != cin {
                let t = fmath::mul(previous_distance, fmath::rcp(fmath::sub(previous_distance, distance)));
                out.push(ClipVertex {
                    position: std::array::from_fn(|i| lerp(previous.position[i], current.position[i], t)),
                    varyings: std::array::from_fn(|k| {
                        std::array::from_fn(|c| lerp(previous.varyings[k][c], current.varyings[k][c], t))
                    }),
                });
            }
            if cin {
                out.push(current);
            }
            previous = current;
            previous_distance = distance;
        }
        polygon = out;
        if polygon.len() < 3 {
            return Vec::new();
        }
    }
    polygon
}

#[derive(Clone, Copy)]
struct ScreenVertex {
    /// 1/16 pixel fixed point.
    x: i64,
    y: i64,
    z: f32,
    inv_w: f32,
    varyings: [[f32; 4]; VARYINGS],
}

fn snap(v: f32) -> i64 {
    // NaN is 0 and the value saturates (it is bounded by clipping in practice).
    fmath::mul(v, 16.0).round_ties_even() as i64
}

fn to_screen(v: &ClipVertex, width: u32, height: u32) -> ScreenVertex {
    let inv_w = fmath::rcp(v.position[3]);
    let nx = fmath::mul(v.position[0], inv_w);
    let ny = fmath::mul(v.position[1], inv_w);
    let sx = fmath::mul(fmath::add(nx, 1.0), width as f32 * 0.5);
    let sy = fmath::mul(fmath::sub(1.0, ny), height as f32 * 0.5);
    ScreenVertex { x: snap(sx), y: snap(sy), z: fmath::mul(v.position[2], inv_w), inv_w, varyings: v.varyings }
}

fn edge(a: (i64, i64), b: (i64, i64), p: (i64, i64)) -> i64 {
    (b.0 - a.0) * (p.1 - a.1) - (b.1 - a.1) * (p.0 - a.0)
}

/// Edge a->b owns pixels exactly on it when it is a top or a left edge
/// (screen y grows downwards; the triangle is oriented with positive area).
fn top_left(a: (i64, i64), b: (i64, i64)) -> bool {
    let (dx, dy) = (b.0 - a.0, b.1 - a.1);
    dy < 0 || (dy == 0 && dx > 0)
}

/// Pixels a screen-space triangle covers, in quads. `vertices` are 1/16-pixel
/// positions. Returns the oriented vertex order (indices) with the positive
/// doubled area, or `None` for a degenerate or culled triangle.
pub struct Coverage {
    pub order: [usize; 3],
    pub area: i64,
    v: [(i64, i64); 3],
    pub x0: i64,
    pub x1: i64,
    pub y0: i64,
    pub y1: i64,
}

impl Coverage {
    pub fn new(v: [(i64, i64); 3], cull_back: bool, width: u32, height: u32) -> Option<Self> {
        let area = edge(v[0], v[1], v[2]);
        // Front faces are counter-clockwise in NDC: negative area on screen.
        if area == 0 || (cull_back && area > 0) {
            return None;
        }
        let order = if area > 0 { [0, 1, 2] } else { [0, 2, 1] };
        let v = order.map(|i| v[i]);
        let min_x = v.iter().map(|p| p.0).min().unwrap();
        let max_x = v.iter().map(|p| p.0).max().unwrap();
        let min_y = v.iter().map(|p| p.1).min().unwrap();
        let max_y = v.iter().map(|p| p.1).max().unwrap();
        // Pixel centres 16x+8 inside [min, max].
        let x0 = (min_x - 8 + 15).div_euclid(16).max(0);
        let x1 = (max_x - 8).div_euclid(16).min(i64::from(width) - 1);
        let y0 = (min_y - 8 + 15).div_euclid(16).max(0);
        let y1 = (max_y - 8).div_euclid(16).min(i64::from(height) - 1);
        Some(Self { order, area: area.abs(), v, x0, x1, y0, y1 })
    }

    /// Edge values (b0, b1, b2 numerators) at the centre of pixel (x, y).
    pub fn edges(&self, x: i64, y: i64) -> [i64; 3] {
        let p = (x * 16 + 8, y * 16 + 8);
        [edge(self.v[1], self.v[2], p), edge(self.v[2], self.v[0], p), edge(self.v[0], self.v[1], p)]
    }

    pub fn covers(&self, e: &[i64; 3]) -> bool {
        let owners = [(1, 2), (2, 0), (0, 1)];
        e.iter().zip(owners).all(|(&e, (a, b))| e > 0 || (e == 0 && top_left(self.v[a], self.v[b])))
    }

    pub fn bbox_pixels(&self) -> u64 {
        if self.x1 < self.x0 || self.y1 < self.y0 {
            0
        } else {
            ((self.x1 - self.x0 + 1) * (self.y1 - self.y0 + 1)) as u64
        }
    }
}

struct QuadSampler<'a> {
    vram: &'a [u8],
    samplers: &'a [Option<(Texture, SamplerMode)>; shader::SAMPLERS],
}

impl Sampling for QuadSampler<'_> {
    fn sample(&self, unit: usize, coords: &Reg, lod: LodMode) -> Reg {
        match &self.samplers[unit] {
            Some((t, mode)) => texture::sample_quad(t, mode, self.vram, coords, lod),
            None => [[0.0; LANES]; 4],
        }
    }

    fn sample8(&self, unit: usize, coords: &Reg, lod: LodMode) -> [u32; LANES] {
        match &self.samplers[unit] {
            Some((t, mode)) => texture::sample_quad8(t, mode, self.vram, coords, lod),
            None => [0; LANES],
        }
    }
}

/// A colour channel from the FS: NaN is 0, clamped, `floor(c * 255 + 0.5)`.
pub fn unorm8(c: f32) -> u32 {
    fmath::unorm8(c)
}

fn mul8(a: u32, b: u32) -> u32 {
    let t = a * b + 128;
    (t + (t >> 8)) >> 8
}

fn blend_channel(e: &BlendEquation, c: usize, s: &[u32; 4], d: &[u32; 4], k: &[u32; 4]) -> u32 {
    let factor = |f: u8| match f {
        0 => 0,
        1 => 255,
        2 => s[c],
        3 => 255 - s[c],
        4 => d[c],
        5 => 255 - d[c],
        6 => s[3],
        7 => 255 - s[3],
        8 => d[3],
        9 => 255 - d[3],
        10 => k[c],
        11 => 255 - k[c],
        12 => k[3],
        13 => 255 - k[3],
        _ => if c == 3 { 255 } else { s[3].min(255 - d[3]) },
    };
    let (a, b) = (mul8(s[c], factor(e.src)), mul8(d[c], factor(e.dst)));
    match e.op {
        0 => (a + b).min(255),
        1 => a.saturating_sub(b),
        2 => b.saturating_sub(a),
        3 => s[c].min(d[c]),
        _ => s[c].max(d[c]),
    }
}

/// Write one fragment through blending, RGB555 quantization and the write mask.
pub fn write_color(vram: &mut [u8], target: &Target, rop: &RopState, x: usize, y: usize, rgba: [u32; 4]) {
    let index = target.color_offset(x, y);
    let dst: [u32; 4] = std::array::from_fn(|c| u32::from(vram[index + c]));
    let out: [u32; 4] = if rop.blend.enabled {
        std::array::from_fn(|c| {
            let e = if c == 3 { &rop.blend.alpha } else { &rop.blend.rgb };
            blend_channel(e, c, &rgba, &dst, &rop.blend.constant)
        })
    } else {
        rgba
    };
    let bytes = if rop.color888 {
        [out[0] as u8, out[1] as u8, out[2] as u8, out[3] as u8]
    } else {
        let rgb = rgb555_dither([out[0] as u8, out[1] as u8, out[2] as u8], x, y);
        [rgb[0], rgb[1], rgb[2], out[3] as u8]
    };
    for c in 0..4 {
        if rop.write_mask & (1 << c) != 0 {
            vram[index + c] = bytes[c];
        }
    }
}

/// Draws one clip-space triangle. Returns the rasterizer work.
pub fn draw_triangle(vram: &mut [u8], state: &DrawState, triangle: [ClipVertex; 3]) -> RasterStats {
    let mut stats = RasterStats::default();
    let polygon = clip(triangle);
    if polygon.len() < 3 {
        return stats;
    }
    let (width, height) = (state.target.width, state.target.height);
    let screen: Vec<ScreenVertex> = polygon.iter().map(|v| to_screen(v, width, height)).collect();
    for i in 1..screen.len() - 1 {
        let tri = [screen[0], screen[i], screen[i + 1]];
        if let Some(coverage) = Coverage::new(tri.map(|v| (v.x, v.y)), state.rop.cull_back, width, height) {
            let tri = coverage.order.map(|k| tri[k]);
            let s = rasterize(vram, state, &coverage, &tri);
            stats.triangles += 1;
            stats.bbox += s.bbox;
            stats.covered += s.covered;
            stats.fs_executed += s.fs_executed;
        }
    }
    stats
}

fn rasterize(vram: &mut [u8], state: &DrawState, cov: &Coverage, tri: &[ScreenVertex; 3]) -> RasterStats {
    let mut stats = RasterStats { triangles: 1, bbox: cov.bbox_pixels(), ..Default::default() };
    if stats.bbox == 0 {
        return stats;
    }
    let fs = state.fs;
    let inv_area = fmath::rcp(cov.area as f32);
    let needed = fs.inputs_read >> 1; // v1..v8
    let early_depth = !fs.writes_depth;
    let target = &state.target;
    let mut qy = cov.y0 & !1;
    while qy <= cov.y1 {
        let mut qx = cov.x0 & !1;
        while qx <= cov.x1 {
            let lanes: [(i64, i64); LANES] = [(qx, qy), (qx + 1, qy), (qx, qy + 1), (qx + 1, qy + 1)];
            let mut live = [false; LANES];
            let mut machine = Machine::new(fs, state.fs_constants);
            let mut depth = [0.0f32; LANES];
            for (l, &(x, y)) in lanes.iter().enumerate() {
                let e = cov.edges(x, y);
                let inside = x >= cov.x0 && x <= cov.x1 && y >= cov.y0 && y <= cov.y1;
                live[l] = inside && cov.covers(&e);
                let b = e.map(|e| fmath::mul(e as f32, inv_area));
                let z = fmath::add(fmath::add(tri[0].z, fmath::mul(b[1], fmath::sub(tri[1].z, tri[0].z))), fmath::mul(b[2], fmath::sub(tri[2].z, tri[0].z)));
                let q = [0, 1, 2].map(|i| fmath::mul(b[i], tri[i].inv_w));
                let d = fmath::add(fmath::add(q[0], q[1]), q[2]);
                let rd = fmath::rcp(d);
                let (p1, p2) = (fmath::mul(q[1], rd), fmath::mul(q[2], rd));
                depth[l] = z;
                let v0 = [fmath::add(x as f32, 0.5), fmath::add(y as f32, 0.5), z, d];
                for c in 0..4 {
                    machine.inputs[0][c][l] = v0[c];
                }
                for k in 0..VARYINGS {
                    if needed & (1 << k) == 0 {
                        continue;
                    }
                    for c in 0..4 {
                        let a = [tri[0].varyings[k][c], tri[1].varyings[k][c], tri[2].varyings[k][c]];
                        machine.inputs[1 + k][c][l] = fmath::add(fmath::add(a[0], fmath::mul(p1, fmath::sub(a[1], a[0]))), fmath::mul(p2, fmath::sub(a[2], a[0])));
                    }
                }
                if live[l] {
                    stats.covered += 1;
                    if early_depth {
                        live[l] = depth_ok(vram, target, &state.rop, x as usize, y as usize, &mut depth[l]);
                    }
                }
            }
            if live.iter().any(|&l| l) {
                {
                    let sampler = QuadSampler { vram, samplers: &state.samplers };
                    machine.run(Some(&sampler));
                }
                stats.fs_executed += (0..LANES).filter(|&l| live[l]).map(|l| machine.executed[l]).sum::<u64>();
                for (l, &(x, y)) in lanes.iter().enumerate() {
                    if !live[l] || machine.killed[l] {
                        continue;
                    }
                    let (x, y) = (x as usize, y as usize);
                    if !early_depth {
                        depth[l] = machine.outputs[1][0][l];
                        if !depth_ok(vram, target, &state.rop, x, y, &mut depth[l]) {
                            continue;
                        }
                    }
                    if state.rop.depth_write {
                        target.set_depth_bits(vram, x, y, depth[l].to_bits());
                    }
                    let rgba = std::array::from_fn(|c| unorm8(machine.outputs[0][c][l]));
                    write_color(vram, target, &state.rop, x, y, rgba);
                }
            }
            qx += 2;
        }
        qy += 2;
    }
    stats
}

/// Clamp the fragment depth to [0, 1] (NaN discards) and run the depth test.
fn depth_ok(vram: &[u8], target: &Target, rop: &RopState, x: usize, y: usize, z: &mut f32) -> bool {
    if z.is_nan() {
        return false;
    }
    *z = z.clamp(0.0, 1.0);
    rop.depth_passes(*z, f32::from_bits(target.depth_bits(vram, x, y)))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn quad_cover(v: [(i64, i64); 3]) -> Vec<(i64, i64)> {
        let c = Coverage::new(v, false, 64, 64).unwrap();
        let mut out = vec![];
        for y in c.y0..=c.y1 {
            for x in c.x0..=c.x1 {
                if c.covers(&c.edges(x, y)) {
                    out.push((x, y));
                }
            }
        }
        out
    }

    #[test]
    fn top_left_rule_shares_edges_exactly_once() {
        // Square (0.5, 0.5)-(4.5, 4.5): centres on the top and left edges
        // belong to it, those on the right and bottom do not.
        let p = |x: f32, y: f32| ((x * 16.0) as i64, (y * 16.0) as i64);
        let (a, b, c, d) = (p(0.5, 0.5), p(4.5, 0.5), p(4.5, 4.5), p(0.5, 4.5));
        let mut all = quad_cover([a, b, d]);
        all.extend(quad_cover([b, c, d]));
        all.sort();
        let expected: Vec<(i64, i64)> = (0..4).flat_map(|x| (0..4).map(move |y| (x, y))).collect();
        assert_eq!(all, expected);
        // Either winding covers the same pixels.
        assert_eq!(quad_cover([a, d, b]), quad_cover([a, b, d]));
    }

    #[test]
    fn fan_around_a_point_covers_each_pixel_once() {
        let centre = (8 * 16 + 3, 8 * 16 + 11);
        let ring = [(0, 0), (16 * 16, 7), (16 * 16 + 5, 16 * 16), (3, 16 * 16 - 1)];
        let mut seen = std::collections::HashMap::new();
        for i in 0..4 {
            for p in quad_cover([centre, ring[i], ring[(i + 1) % 4]]) {
                *seen.entry(p).or_insert(0) += 1;
            }
        }
        assert!(seen.values().all(|&n| n == 1));
        assert!(seen.len() > 200);
    }

    #[test]
    fn culling_and_degenerate_triangles() {
        let cw_on_screen = [(0, 0), (160, 0), (0, 160)]; // positive area = back face
        assert!(Coverage::new(cw_on_screen, true, 64, 64).is_none());
        assert!(Coverage::new(cw_on_screen, false, 64, 64).is_some());
        assert!(Coverage::new([(0, 0), (160, 0), (0, -160)], true, 64, 64).is_some());
        assert!(Coverage::new([(0, 0), (16, 16), (32, 32)], false, 64, 64).is_none());
    }

    #[test]
    fn blend_factors() {
        let e = BlendEquation::decode(0x0_7_6).unwrap(); // SRC_ALPHA, ONE_MINUS_SRC_ALPHA, ADD
        let s = [255, 0, 0, 128];
        let d = [0, 0, 255, 255];
        assert_eq!(blend_channel(&e, 0, &s, &d, &[0; 4]), 128);
        assert_eq!(blend_channel(&e, 2, &s, &d, &[0; 4]), 127);
        assert!(BlendEquation::decode(0x500).is_none());
        assert!(BlendEquation::decode(0xf).is_none());
        assert_eq!(mul8(255, 255), 255);
        assert_eq!(mul8(255, 0), 0);
        assert_eq!(mul8(128, 255), 128);
    }
}
