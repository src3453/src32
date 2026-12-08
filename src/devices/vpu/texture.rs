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
}

impl Format {
    fn bytes(self) -> usize {
        match self {
            Format::Rgba4444 => 2,
            Format::Rgba8888 => 4,
        }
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

    /// RGBA8 of texel (x, y) in an image starting `offset` bytes into the chain.
    fn texel(&self, vram: &[u8], offset: usize, w: u32, x: u32, y: u32) -> [u32; 4] {
        let i = offset + (y as usize * w as usize + x as usize) * self.format.bytes();
        let bytes: &[u8] = match &self.storage {
            Storage::Vram(base) => &vram[*base as usize + i..],
            Storage::Internal(data) => &data[i..],
        };
        match self.format {
            Format::Rgba8888 => [bytes[0], bytes[1], bytes[2], bytes[3]].map(u32::from),
            Format::Rgba4444 => {
                let v = u32::from(bytes[0]) << 8 | u32::from(bytes[1]);
                [v >> 12, v >> 8 & 15, v >> 4 & 15, v & 15].map(|n| n * 17)
            }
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

/// One level, one lane: nearest or bilinear, as RGBA8.
fn filter(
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
    let weight = |v: f32| fmath::floor_i32(fmath::mul(fmath::sub(v, v.floor()), 256.0)).clamp(0, 255) as u32;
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

/// Sample a whole quad. `coords` holds the instruction's source (x, y for 2D;
/// x, y, z for a cube; w = bias or LOD).
pub fn sample_quad(texture: &Texture, mode: &SamplerMode, vram: &[u8], coords: &Reg, lod: LodMode) -> Reg {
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
    let mut out = [[0.0; LANES]; 4];
    for lane in 0..LANES {
        let (face, s, t) = lanes[lane];
        let lambda = match lod {
            LodMode::Auto => fmath::add(auto, bias),
            LodMode::Bias => fmath::add(fmath::add(auto, bias), coords[3][lane]),
            LodMode::Explicit => fmath::ftz(coords[3][lane]),
        };
        let rgba = if !(lambda > 0.0) {
            filter(texture, vram, mode, face, 0, s, t, mode.mag_linear)
        } else {
            let last = texture.levels - 1;
            match mode.mip {
                Mip::None => filter(texture, vram, mode, face, 0, s, t, mode.min_linear),
                Mip::Nearest => {
                    let level = (fmath::floor_i32(fmath::add(lambda, 0.5)).max(0) as u32).min(last);
                    filter(texture, vram, mode, face, level, s, t, mode.min_linear)
                }
                Mip::Linear => {
                    let base = fmath::floor_i32(lambda).max(0) as u32;
                    if base >= last {
                        filter(texture, vram, mode, face, last, s, t, mode.min_linear)
                    } else {
                        let f = fmath::floor_i32(fmath::mul(fmath::sub(lambda, lambda.floor()), 256.0)).clamp(0, 255) as u32;
                        let a = filter(texture, vram, mode, face, base, s, t, mode.min_linear);
                        let b = filter(texture, vram, mode, face, base + 1, s, t, mode.min_linear);
                        std::array::from_fn(|c| (a[c] * (256 - f) + b[c] * f + 128) >> 8)
                    }
                }
            }
        };
        for c in 0..4 {
            out[c][lane] = rgba[c] as f32 / 255.0;
        }
    }
    out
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
        assert!(Texture::in_vram(0, 2, 4, 4, 1, 1 << 20).is_none());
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
    fn rgba4444_in_vram_expands_nibbles() {
        let mut vram = vec![0u8; 16];
        vram[0..2].copy_from_slice(&[0x12, 0x3f]);
        let t = Texture::in_vram(0, 0, 1, 1, 1, vram.len()).unwrap();
        let out = sample_quad(&t, &SamplerMode::NEAREST_CLAMP, &vram, &coords([0.0; 4], [0.0; 4]), LodMode::Explicit);
        assert_eq!([out[0][0], out[1][0], out[2][0], out[3][0]], [17.0 / 255.0, 34.0 / 255.0, 51.0 / 255.0, 1.0]);
    }
}
