//! VPU v2 textures and samplers (doc/spec_VPU.md §11.6). A texture is either a
//! VRAM image chain (`SET_TEXTURE`) or a copy held by the VPU (v1
//! `TEXTURE_UPLOAD`). All filtering is integer arithmetic on 8-bit channels.

use std::sync::Arc;

use super::fmath;
use super::shader::{LANES, LodMode, Reg};

pub const MAX_TEXTURE_SIZE: u32 = 1024;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Format {
    Rgba4444,
    Rgba8888,
    Rgba16F,
    Rgba32F,
}

impl Format {
    fn bytes(self) -> usize {
        match self {
            Format::Rgba4444 => 2,
            Format::Rgba8888 => 4,
            Format::Rgba16F => 8,
            Format::Rgba32F => 16,
        }
    }

    /// Formats 0 and 1 use the integer 8-bit filter; 2 and 3 decode to binary32.
    pub(crate) fn is_float(self) -> bool {
        matches!(self, Format::Rgba16F | Format::Rgba32F)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum Storage {
    /// Byte offset in VRAM of face 0, level 0.
    Vram(u32),
    /// RGBA8888 bytes held by the VPU.
    Internal(Arc<[u8]>),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Texture {
    pub format: Format,
    pub width: u32,
    pub height: u32,
    pub levels: u32,
    pub cube: bool,
    pub storage: Storage,
}

fn level_size(size: u32, level: u32) -> u32 {
    (size >> level).max(1)
}

impl Texture {
    /// `SET_TEXTURE`: checks the description and that the chain fits in VRAM.
    pub fn in_vram(base: u32, format_word: u32, width: u32, height: u32, levels: u32, vram: usize) -> Option<Self> {
        if format_word & !0x10f != 0 {
            return None;
        }
        let format = match format_word & 0xf {
            0 => Format::Rgba4444,
            1 => Format::Rgba8888,
            2 => Format::Rgba16F,
            3 => Format::Rgba32F,
            _ => return None,
        };
        let cube = format_word & 0x100 != 0;
        let max_levels = 32 - width.max(height).leading_zeros();
        if !(1..=MAX_TEXTURE_SIZE).contains(&width)
            || !(1..=MAX_TEXTURE_SIZE).contains(&height)
            || levels == 0
            || levels > max_levels
            || (cube && width != height)
            || base % 4 != 0
        {
            return None;
        }
        let texture = Self { format, width, height, levels, cube, storage: Storage::Vram(base) };
        let end = u64::from(base) + texture.face_bytes() as u64 * texture.faces() as u64;
        (end <= vram as u64).then_some(texture)
    }

    /// A v1 `TEXTURE_UPLOAD` image: one level, RGBA8888 held by the VPU.
    pub fn internal(width: u32, height: u32, rgba: Arc<[u8]>) -> Self {
        Self { format: Format::Rgba8888, width, height, levels: 1, cube: false, storage: Storage::Internal(rgba) }
    }

    /// Where the texels live, for the debug GUI.
    pub fn storage_kind(&self) -> String {
        match &self.storage {
            Storage::Vram(base) => format!("VRAM 0x{base:06X}"),
            Storage::Internal(data) => format!("VPU internal, {} bytes", data.len()),
        }
    }

    fn faces(&self) -> usize {
        if self.cube { 6 } else { 1 }
    }

    /// Bytes of one level, padded to a multiple of 4.
    fn image_bytes(&self, level: u32) -> usize {
        let n = level_size(self.width, level) as usize * level_size(self.height, level) as usize * self.format.bytes();
        (n + 3) & !3
    }

    fn face_bytes(&self) -> usize {
        (0..self.levels).map(|l| self.image_bytes(l)).sum()
    }

    fn image_offset(&self, face: usize, level: u32) -> usize {
        face * self.face_bytes() + (0..level).map(|l| self.image_bytes(l)).sum::<usize>()
    }

    /// One face of one level as tightly packed RGBA8 (`wgsl.rs` uploads it).
    pub(crate) fn rgba8(&self, vram: &[u8], face: usize, level: u32) -> (u32, u32, Vec<u8>) {
        let (w, h) = (level_size(self.width, level), level_size(self.height, level));
        let offset = self.image_offset(face.min(self.faces() - 1), level);
        let mut out = Vec::with_capacity(w as usize * h as usize * 4);
        for y in 0..h {
            for x in 0..w {
                out.extend(self.texel(vram, offset, w, x, y).map(|v| v as u8));
            }
        }
        (w, h, out)
    }

    fn texel_bytes<'a>(&'a self, vram: &'a [u8], offset: usize, w: u32, x: u32, y: u32) -> &'a [u8] {
        let i = offset + (y as usize * w as usize + x as usize) * self.format.bytes();
        match &self.storage {
            Storage::Vram(base) => &vram[*base as usize + i..],
            Storage::Internal(data) => &data[i..],
        }
    }

    /// RGBA8 of texel (x, y) in an image starting `offset` bytes into the chain.
    /// Formats 2/3 are converted to 8-bit for the approximate GPU upload.
    fn texel(&self, vram: &[u8], offset: usize, w: u32, x: u32, y: u32) -> [u32; 4] {
        if self.format.is_float() {
            return self.texel_f32(vram, offset, w, x, y).map(fmath::unorm8);
        }
        let bytes = self.texel_bytes(vram, offset, w, x, y);
        match self.format {
            Format::Rgba8888 => [bytes[0], bytes[1], bytes[2], bytes[3]].map(u32::from),
            Format::Rgba4444 => {
                let v = u32::from(bytes[0]) << 8 | u32::from(bytes[1]);
                [v >> 12, v >> 8 & 15, v >> 4 & 15, v & 15].map(|n| n * 17)
            }
            Format::Rgba16F | Format::Rgba32F => unreachable!(),
        }
    }

    /// RGBA as binary32 (formats 2/3; formats 0/1 are `c / 255`).
    fn texel_f32(&self, vram: &[u8], offset: usize, w: u32, x: u32, y: u32) -> [f32; 4] {
        let bytes = self.texel_bytes(vram, offset, w, x, y);
        match self.format {
            Format::Rgba16F => std::array::from_fn(|c| {
                fmath::f16_to_f32_daz(u16::from_be_bytes([bytes[c * 2], bytes[c * 2 + 1]]))
            }),
            Format::Rgba32F => std::array::from_fn(|c| {
                fmath::ftz(f32::from_be_bytes(bytes[c * 4..c * 4 + 4].try_into().unwrap()))
            }),
            _ => self.texel(vram, offset, w, x, y).map(|v| v as f32 / 255.0),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Wrap {
    Repeat,
    Clamp,
    Mirror,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mip {
    None,
    Nearest,
    Linear,
}

/// `SET_SAMPLER` mode word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SamplerMode {
    pub wrap_u: Wrap,
    pub wrap_v: Wrap,
    pub mag_linear: bool,
    pub min_linear: bool,
    pub mip: Mip,
    /// LOD bias in 1/16 steps (signed 4.4).
    pub bias16: i8,
}

impl SamplerMode {
    pub const NEAREST_CLAMP: Self = Self {
        wrap_u: Wrap::Clamp,
        wrap_v: Wrap::Clamp,
        mag_linear: false,
        min_linear: false,
        mip: Mip::None,
        bias16: 0,
    };

    pub fn decode(word: u32) -> Option<Self> {
        if word & !0xffff != 0 {
            return None;
        }
        let wrap = |bits: u32| match bits & 3 {
            0 => Some(Wrap::Repeat),
            1 => Some(Wrap::Clamp),
            2 => Some(Wrap::Mirror),
            _ => None,
        };
        Some(Self {
            wrap_u: wrap(word)?,
            wrap_v: wrap(word >> 2)?,
            mag_linear: word & 0x10 != 0,
            min_linear: word & 0x20 != 0,
            mip: match (word >> 6) & 3 {
                0 => Mip::None,
                1 => Mip::Nearest,
                2 => Mip::Linear,
                _ => return None,
            },
            bias16: (word >> 8) as u8 as i8,
        })
    }
}

fn wrap(i: i64, size: u32, mode: Wrap) -> u32 {
    let n = i64::from(size);
    (match mode {
        Wrap::Repeat => i.rem_euclid(n),
        Wrap::Clamp => i.clamp(0, n - 1),
        Wrap::Mirror => {
            let m = i.rem_euclid(2 * n);
            if m >= n { 2 * n - 1 - m } else { m }
        }
    }) as u32
}

/// Coordinates of one lane after face selection: (face, s, t).
fn face_coords(texture: &Texture, coords: &Reg, lane: usize) -> (usize, f32, f32) {
    if !texture.cube {
        return (0, coords[0][lane], coords[1][lane]);
    }
    let [x, y, z] = [0, 1, 2].map(|c| fmath::ftz(coords[c][lane]));
    let (ax, ay, az) = (x.abs(), y.abs(), z.abs());
    // Face order +X, -X, +Y, -Y, +Z, -Z; (sc, tc, ma) as in OpenGL.
    let (face, sc, tc, ma) = if az >= ax && az >= ay {
        if z.is_sign_negative() { (5, -x, -y, az) } else { (4, x, -y, az) }
    } else if ay >= ax {
        if y.is_sign_negative() { (3, x, -z, ay) } else { (2, x, z, ay) }
    } else if x.is_sign_negative() {
        (1, z, -y, ax)
    } else {
        (0, -z, -y, ax)
    };
    let r = fmath::rcp(ma);
    let s = fmath::mul(fmath::add(fmath::mul(sc, r), 1.0), 0.5);
    let t = fmath::mul(fmath::add(fmath::mul(tc, r), 1.0), 0.5);
    (face, s, t)
}

/// One filtered level as either 8-bit RGBA or binary32 RGBA.
#[derive(Clone, Copy)]
enum Value {
    U8([u32; 4]),
    F32([f32; 4]),
}

fn weight(v: f32) -> u32 {
    fmath::floor_i32(fmath::mul(fmath::sub(v, v.floor()), 256.0)).clamp(0, 255) as u32
}

/// One level, one lane: nearest or bilinear, as RGBA8 (formats 0/1).
fn filter_u8(
    texture: &Texture,
    vram: &[u8],
    mode: &SamplerMode,
    face: usize,
    level: u32,
    s: f32,
    t: f32,
    linear: bool,
) -> [u32; 4] {
    let (w, h) = (level_size(texture.width, level), level_size(texture.height, level));
    let offset = texture.image_offset(face, level);
    let (wu, wv) = if texture.cube { (Wrap::Clamp, Wrap::Clamp) } else { (mode.wrap_u, mode.wrap_v) };
    let su = fmath::mul(s, w as f32);
    let sv = fmath::mul(t, h as f32);
    if !linear {
        let x = wrap(i64::from(fmath::floor_i32(su)), w, wu);
        let y = wrap(i64::from(fmath::floor_i32(sv)), h, wv);
        return texture.texel(vram, offset, w, x, y);
    }
    let su = fmath::sub(su, 0.5);
    let sv = fmath::sub(sv, 0.5);
    let i0 = i64::from(fmath::floor_i32(su));
    let j0 = i64::from(fmath::floor_i32(sv));
    let (a, b) = (weight(su), weight(sv));
    let x = [wrap(i0, w, wu), wrap(i0 + 1, w, wu)];
    let y = [wrap(j0, h, wv), wrap(j0 + 1, h, wv)];
    let c00 = texture.texel(vram, offset, w, x[0], y[0]);
    let c10 = texture.texel(vram, offset, w, x[1], y[0]);
    let c01 = texture.texel(vram, offset, w, x[0], y[1]);
    let c11 = texture.texel(vram, offset, w, x[1], y[1]);
    std::array::from_fn(|c| {
        (c00[c] * (256 - a) * (256 - b) + c10[c] * a * (256 - b) + c01[c] * (256 - a) * b + c11[c] * a * b + 32768)
            >> 16
    })
}

/// One level, one lane in binary32 (formats 2/3, spec §11.6).
fn filter_f32(
    texture: &Texture,
    vram: &[u8],
    mode: &SamplerMode,
    face: usize,
    level: u32,
    s: f32,
    t: f32,
    linear: bool,
) -> [f32; 4] {
    let (w, h) = (level_size(texture.width, level), level_size(texture.height, level));
    let offset = texture.image_offset(face, level);
    let (wu, wv) = if texture.cube { (Wrap::Clamp, Wrap::Clamp) } else { (mode.wrap_u, mode.wrap_v) };
    let su = fmath::mul(s, w as f32);
    let sv = fmath::mul(t, h as f32);
    if !linear {
        let x = wrap(i64::from(fmath::floor_i32(su)), w, wu);
        let y = wrap(i64::from(fmath::floor_i32(sv)), h, wv);
        return texture.texel_f32(vram, offset, w, x, y);
    }
    let su = fmath::sub(su, 0.5);
    let sv = fmath::sub(sv, 0.5);
    let i0 = i64::from(fmath::floor_i32(su));
    let j0 = i64::from(fmath::floor_i32(sv));
    let (a, b) = (weight(su), weight(sv));
    let x = [wrap(i0, w, wu), wrap(i0 + 1, w, wu)];
    let y = [wrap(j0, h, wv), wrap(j0 + 1, h, wv)];
    let c00 = texture.texel_f32(vram, offset, w, x[0], y[0]);
    let c10 = texture.texel_f32(vram, offset, w, x[1], y[0]);
    let c01 = texture.texel_f32(vram, offset, w, x[0], y[1]);
    let c11 = texture.texel_f32(vram, offset, w, x[1], y[1]);
    let wa0 = (256 - a) as f32 / 256.0;
    let wa1 = a as f32 / 256.0;
    let wb0 = (256 - b) as f32 / 256.0;
    let wb1 = b as f32 / 256.0;
    std::array::from_fn(|c| {
        fmath::add(
            fmath::add(
                fmath::mul(c00[c], fmath::mul(wa0, wb0)),
                fmath::mul(c10[c], fmath::mul(wa1, wb0)),
            ),
            fmath::add(
                fmath::mul(c01[c], fmath::mul(wa0, wb1)),
                fmath::mul(c11[c], fmath::mul(wa1, wb1)),
            ),
        )
    })
}

fn filter_value(
    texture: &Texture,
    vram: &[u8],
    mode: &SamplerMode,
    face: usize,
    level: u32,
    s: f32,
    t: f32,
    linear: bool,
) -> Value {
    if texture.format.is_float() {
        Value::F32(filter_f32(texture, vram, mode, face, level, s, t, linear))
    } else {
        Value::U8(filter_u8(texture, vram, mode, face, level, s, t, linear))
    }
}

fn mix_levels(a: Value, b: Value, f: u32) -> Value {
    match (a, b) {
        (Value::U8(a), Value::U8(b)) => {
            Value::U8(std::array::from_fn(|c| (a[c] * (256 - f) + b[c] * f + 128) >> 8))
        }
        (Value::F32(a), Value::F32(b)) => {
            let w0 = (256 - f) as f32 / 256.0;
            let w1 = f as f32 / 256.0;
            Value::F32(std::array::from_fn(|c| fmath::add(fmath::mul(a[c], w0), fmath::mul(b[c], w1))))
        }
        _ => a,
    }
}

fn sample_lane(texture: &Texture, vram: &[u8], mode: &SamplerMode, face: usize, s: f32, t: f32, lambda: f32) -> Value {
    if !(lambda > 0.0) {
        return filter_value(texture, vram, mode, face, 0, s, t, mode.mag_linear);
    }
    let last = texture.levels - 1;
    match mode.mip {
        Mip::None => filter_value(texture, vram, mode, face, 0, s, t, mode.min_linear),
        Mip::Nearest => {
            let level = (fmath::floor_i32(fmath::add(lambda, 0.5)).max(0) as u32).min(last);
            filter_value(texture, vram, mode, face, level, s, t, mode.min_linear)
        }
        Mip::Linear => {
            let base = fmath::floor_i32(lambda).max(0) as u32;
            if base >= last {
                filter_value(texture, vram, mode, face, last, s, t, mode.min_linear)
            } else {
                let f = fmath::floor_i32(fmath::mul(fmath::sub(lambda, lambda.floor()), 256.0)).clamp(0, 255) as u32;
                let a = filter_value(texture, vram, mode, face, base, s, t, mode.min_linear);
                let b = filter_value(texture, vram, mode, face, base + 1, s, t, mode.min_linear);
                mix_levels(a, b, f)
            }
        }
    }
}

/// The per-lane coordinates and LOD of a quad. `coords` holds the instruction's
/// source (x, y for 2D; x, y, z for a cube; w = bias or LOD).
fn quad_lanes(texture: &Texture, mode: &SamplerMode, coords: &Reg, lod: LodMode) -> ([(usize, f32, f32); LANES], [f32; LANES]) {
    let lanes: [(usize, f32, f32); LANES] = std::array::from_fn(|l| face_coords(texture, coords, l));
    // Coarse derivatives in level-0 texels: lane 1 - lane 0 (x), lane 2 - lane 0 (y).
    let (w0, h0) = (texture.width as f32, texture.height as f32);
    let scaled = |l: usize| (fmath::mul(lanes[l].1, w0), fmath::mul(lanes[l].2, h0));
    let (u0, v0) = scaled(0);
    let (u1, v1) = scaled(1);
    let (u2, v2) = scaled(2);
    let len2 = |du: f32, dv: f32| fmath::add(fmath::mul(du, du), fmath::mul(dv, dv));
    let rho2 = fmath::max(len2(fmath::sub(u1, u0), fmath::sub(v1, v0)), len2(fmath::sub(u2, u0), fmath::sub(v2, v0)));
    let auto = fmath::mul(fmath::lg2(rho2), 0.5);
    let bias = f32::from(mode.bias16) / 16.0;
    let lambda = std::array::from_fn(|lane| match lod {
        LodMode::Auto => fmath::add(auto, bias),
        LodMode::Bias => fmath::add(fmath::add(auto, bias), coords[3][lane]),
        LodMode::Explicit => fmath::ftz(coords[3][lane]),
    });
    (lanes, lambda)
}

/// Sample a whole quad. `coords` holds the instruction's source (x, y for 2D;
/// x, y, z for a cube; w = bias or LOD).
pub fn sample_quad(texture: &Texture, mode: &SamplerMode, vram: &[u8], coords: &Reg, lod: LodMode) -> Reg {
    let (lanes, lambda) = quad_lanes(texture, mode, coords, lod);
    let mut out = [[0.0; LANES]; 4];
    for lane in 0..LANES {
        let (face, s, t) = lanes[lane];
        match sample_lane(texture, vram, mode, face, s, t, lambda[lane]) {
            Value::U8(c) => {
                for k in 0..4 {
                    out[k][lane] = c[k] as f32 / 255.0;
                }
            }
            Value::F32(c) => {
                for k in 0..4 {
                    out[k][lane] = c[k];
                }
            }
        }
    }
    out
}

/// `TEX8` (spec §11.13): the same sample as packed RGBA8 words, R in the high
/// byte. Formats 2/3 are quantized with §11.9's `floor(saturate(c) * 255 + 0.5)`.
pub fn sample_quad8(texture: &Texture, mode: &SamplerMode, vram: &[u8], coords: &Reg, lod: LodMode) -> [u32; LANES] {
    let (lanes, lambda) = quad_lanes(texture, mode, coords, lod);
    std::array::from_fn(|lane| {
        let (face, s, t) = lanes[lane];
        let c: [u32; 4] = match sample_lane(texture, vram, mode, face, s, t, lambda[lane]) {
            Value::U8(c) => c,
            Value::F32(c) => c.map(fmath::unorm8),
        };
        c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3]
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn coords(u: [f32; 4], v: [f32; 4]) -> Reg {
        [u, v, [0.0; 4], [0.0; 4]]
    }

    fn rgba8_texture(vram: &mut Vec<u8>, base: usize, w: u32, h: u32, levels: u32, texels: &[[u8; 4]]) -> Texture {
        let t = Texture::in_vram(base as u32, 1, w, h, levels, vram.len()).unwrap();
        for (i, px) in texels.iter().enumerate() {
            vram[base + i * 4..base + i * 4 + 4].copy_from_slice(px);
        }
        t
    }

    #[test]
    fn layout_validation() {
        assert!(Texture::in_vram(0, 1, 4, 4, 3, 1 << 20).is_some());
        assert!(Texture::in_vram(0, 1, 4, 4, 4, 1 << 20).is_none()); // 4x4 has 3 levels
        assert!(Texture::in_vram(2, 1, 4, 4, 1, 1 << 20).is_none());
        assert!(Texture::in_vram(0, 0x101, 4, 2, 1, 1 << 20).is_none()); // cube must be square
        assert!(Texture::in_vram(0, 2, 4, 4, 1, 1 << 20).is_some()); // RGBA16F
        assert!(Texture::in_vram(0, 3, 4, 4, 1, 1 << 20).is_some()); // RGBA32F
        assert!(Texture::in_vram(0, 4, 4, 4, 1, 1 << 20).is_none());
        // 3x1 RGBA4444 is 6 bytes, padded to 8; level 1 (1x1) adds 4
        let t = Texture::in_vram(0, 0, 3, 1, 2, 12).unwrap();
        assert_eq!(t.face_bytes(), 12);
        assert!(Texture::in_vram(4, 0, 3, 1, 2, 12).is_none());
        assert_eq!(Texture::in_vram(0, 0x101, 2, 2, 2, 1 << 20).unwrap().image_offset(1, 1), 20 + 16);
    }

    #[test]
    fn nearest_wraps() {
        let mut vram = vec![0u8; 64];
        let t = rgba8_texture(&mut vram, 0, 2, 1, 1, &[[255, 0, 0, 255], [0, 255, 0, 255]]);
        let mut mode = SamplerMode::NEAREST_CLAMP;
        let c = coords([-0.25, 0.25, 0.75, 1.25], [0.5; 4]);
        let red = |r: &Reg, l: usize| r[0][l] == 1.0;
        let out = sample_quad(&t, &mode, &vram, &c, LodMode::Explicit);
        assert_eq!([0, 1, 2, 3].map(|l| red(&out, l)), [true, true, false, false]);
        mode.wrap_u = Wrap::Repeat;
        let out = sample_quad(&t, &mode, &vram, &c, LodMode::Explicit);
        assert_eq!([0, 1, 2, 3].map(|l| red(&out, l)), [false, true, false, true]);
        mode.wrap_u = Wrap::Mirror;
        let out = sample_quad(&t, &mode, &vram, &c, LodMode::Explicit);
        assert_eq!([0, 1, 2, 3].map(|l| red(&out, l)), [true, true, false, false]);
    }

    #[test]
    fn bilinear_weights_are_8_bit() {
        let mut vram = vec![0u8; 64];
        let t = rgba8_texture(&mut vram, 0, 2, 1, 1, &[[0, 0, 0, 255], [255, 255, 255, 255]]);
        let mode = SamplerMode { mag_linear: true, ..SamplerMode::NEAREST_CLAMP };
        // u = 0.5 is the midpoint between the two texel centres: (255*128 + 32768)>>16 per weight
        let out = sample_quad(&t, &mode, &vram, &coords([0.5; 4], [0.5; 4]), LodMode::Explicit);
        assert_eq!(out[0][0], 128.0 / 255.0);
        assert_eq!(out[3][0], 1.0);
    }

    #[test]
    fn mip_levels_from_quad_derivatives() {
        // 4x4 level 0 red, 2x2 level 1 green, 1x1 level 2 blue
        let mut texels = vec![[255, 0, 0, 255]; 16];
        texels.extend([[0, 255, 0, 255]; 4]);
        texels.push([0, 0, 255, 255]);
        let mut vram = vec![0u8; 256];
        let t = rgba8_texture(&mut vram, 0, 4, 4, 3, &texels);
        let mode = SamplerMode { mip: Mip::Nearest, ..SamplerMode::NEAREST_CLAMP };
        let step = |d: f32| coords([0.0, d, 0.0, d], [0.0, 0.0, d, d]);
        let colour = |r: Reg| [r[0][0], r[1][0], r[2][0]];
        // one texel per pixel: level 0; two: level 1; four: level 2
        assert_eq!(colour(sample_quad(&t, &mode, &vram, &step(0.25), LodMode::Auto)), [1.0, 0.0, 0.0]);
        assert_eq!(colour(sample_quad(&t, &mode, &vram, &step(0.5), LodMode::Auto)), [0.0, 1.0, 0.0]);
        assert_eq!(colour(sample_quad(&t, &mode, &vram, &step(1.0), LodMode::Auto)), [0.0, 0.0, 1.0]);
        let mut lod = step(0.0);
        lod[3] = [1.0; 4];
        assert_eq!(colour(sample_quad(&t, &mode, &vram, &lod, LodMode::Explicit)), [0.0, 1.0, 0.0]);
        // trilinear halfway between level 0 and 1 (lambda = 0.5)
        let mode = SamplerMode { mip: Mip::Linear, ..SamplerMode::NEAREST_CLAMP };
        lod[3] = [0.5; 4];
        let out = sample_quad(&t, &mode, &vram, &lod, LodMode::Explicit);
        assert_eq!([out[0][0], out[1][0]], [128.0 / 255.0, 128.0 / 255.0]);
    }

    #[test]
    fn cube_faces() {
        let mut vram = vec![0u8; 256];
        let colours: Vec<[u8; 4]> = (0..6).map(|f| [f as u8 * 40, 0, 0, 255]).collect();
        let t = Texture::in_vram(0, 0x101, 1, 1, 1, vram.len()).unwrap();
        for (f, c) in colours.iter().enumerate() {
            vram[f * 4..f * 4 + 4].copy_from_slice(c);
        }
        let dirs = [[2.0, 0.1, 0.1], [-2.0, 0.1, 0.1], [0.1, 3.0, 0.1], [0.1, -3.0, 0.1], [0.1, 0.1, 5.0], [0.1, 0.1, -5.0]];
        for (f, d) in dirs.iter().enumerate() {
            let c: Reg = [[d[0]; 4], [d[1]; 4], [d[2]; 4], [0.0; 4]];
            let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &c, LodMode::Explicit);
            assert_eq!(out[0][0], (f as f32 * 40.0) / 255.0, "face {f}");
        }
    }

    #[test]
    fn rgba16f_and_rgba32f_decode_and_filter() {
        let mut vram = vec![0u8; 256];
        // 2x1 RGBA16F: (1, -2, 0.5, 2^-14) and (NaN, inf, 0, 2^-24 subnormal)
        let halves: [[u16; 4]; 2] = [
            [0x3c00, 0xc000, 0x3800, 0x0400],
            [0x7e00, 0x7c00, 0x0000, 0x0001],
        ];
        for (i, texel) in halves.iter().enumerate() {
            for (c, h) in texel.iter().enumerate() {
                vram[i * 8 + c * 2..i * 8 + c * 2 + 2].copy_from_slice(&h.to_be_bytes());
            }
        }
        let t = Texture::in_vram(0, 2, 2, 1, 1, vram.len()).unwrap();
        let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &coords([0.0, 1.0, 0.0, 0.0], [0.0; 4]), LodMode::Explicit);
        assert_eq!([0, 1, 2, 3].map(|c| out[c][0]), [1.0, -2.0, 0.5, 6.103_515_6e-5]);
        assert!(out[0][1].is_nan());
        assert_eq!(out[1][1], f32::INFINITY);
        assert_eq!(out[3][1].to_bits(), 0); // DAZ16
        // Bilinear halfway between 0 and 1 in a 2x1 RGBA16F.
        vram[0..8].fill(0);
        vram[8..16].fill(0);
        for c in 0..4 {
            vram[8 + c * 2..8 + c * 2 + 2].copy_from_slice(&0x3c00u16.to_be_bytes());
        }
        let mut mode = SamplerMode::NEAREST_CLAMP;
        mode.mag_linear = true;
        let out = sample_quad(&t, &mode, &vram, &coords([0.5; 4], [0.5; 4]), LodMode::Explicit);
        assert_eq!([0, 1, 2, 3].map(|c| out[c][0]), [0.5; 4]);
        // TEX8 quantizes the binary32 result.
        let packed = sample_quad8(&t, &mode, &vram, &coords([0.5; 4], [0.5; 4]), LodMode::Explicit);
        assert_eq!(packed[0], 0x8080_8080);

        // 1x1 RGBA32F: denormal flushes, NaN/inf stay.
        let mut vram = vec![0u8; 64];
        for (c, v) in [1.5f32, -0.25, f32::NAN, f32::INFINITY].into_iter().enumerate() {
            vram[c * 4..c * 4 + 4].copy_from_slice(&v.to_be_bytes());
        }
        let t = Texture::in_vram(0, 3, 1, 1, 1, vram.len()).unwrap();
        let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &coords([0.0; 4], [0.0; 4]), LodMode::Explicit);
        assert_eq!(out[0][0], 1.5);
        assert_eq!(out[1][0], -0.25);
        assert!(out[2][0].is_nan());
        assert_eq!(out[3][0], f32::INFINITY);
        vram[0..4].copy_from_slice(&f32::from_bits(1).to_be_bytes());
        let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &coords([0.0; 4], [0.0; 4]), LodMode::Explicit);
        assert_eq!(out[0][0].to_bits(), 0);
    }

    #[test]
    fn float_mip_layout_offsets() {
        // 4x4 RGBA16F: 4*4*8 = 128, 2x2 = 32, 1x1 = 8 -> padded 128/32/8
        let t = Texture::in_vram(0, 2, 4, 4, 3, 1 << 20).unwrap();
        assert_eq!(t.face_bytes(), 168);
        assert_eq!(t.image_offset(0, 1), 128);
        assert_eq!(t.image_offset(0, 2), 160);
        // 2x2 RGBA32F cube: 2*2*16 = 64 per face
        let t = Texture::in_vram(0, 0x103, 2, 2, 1, 1 << 20).unwrap();
        assert_eq!(t.face_bytes(), 64);
        assert_eq!(t.image_offset(3, 0), 192);
        // 1024x1024 RGBA32F is 16 MiB.
        assert!(Texture::in_vram(0, 3, 1024, 1024, 1, 16 << 20).is_some());
        assert!(Texture::in_vram(0, 3, 1024, 1024, 1, 8 << 20).is_none());
    }

    #[test]
    fn rgba4444_in_vram_expands_nibbles() {
        let mut vram = vec![0u8; 16];
        vram[0..2].copy_from_slice(&[0x12, 0x3f]);
        let t = Texture::in_vram(0, 0, 1, 1, 1, vram.len()).unwrap();
        let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &coords([0.0; 4], [0.0; 4]), LodMode::Explicit);
        assert_eq!([out[0][0], out[1][0], out[2][0], out[3][0]], [17.0 / 255.0, 34.0 / 255.0, 51.0 / 255.0, 1.0]);
    }
}
