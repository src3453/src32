//! Textures for the sampler units: built-in patterns and PNG files, as RGBA8888
//! with a full mipmap chain.

use serde::{Deserialize, Serialize};

use crate::cge::png;
use crate::devices::vpu::texture::MAX_TEXTURE_SIZE;

/// Edge length of the built-in patterns.
const SIZE: usize = 256;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    pub width: u32,
    pub height: u32,
    /// Level 0 first; each level is `max(1, size >> level)`.
    pub levels: Vec<Vec<u8>>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Pattern {
    #[default]
    Checker,
    UvGrid,
    Noise,
    Bricks,
    BrickNormals,
    White,
    /// A PNG file.
    File,
}

impl Pattern {
    pub const ALL: [(Pattern, &'static str); 7] = [
        (Pattern::Checker, "Checker"),
        (Pattern::UvGrid, "UV grid"),
        (Pattern::Noise, "Noise"),
        (Pattern::Bricks, "Bricks"),
        (Pattern::BrickNormals, "Bricks (normal map)"),
        (Pattern::White, "White"),
        (Pattern::File, "PNG file"),
    ];

    pub fn label(self) -> &'static str {
        Self::ALL.iter().find(|(p, _)| *p == self).map_or("", |(_, l)| l)
    }

    /// A built-in pattern; white for `File`.
    pub fn build(self) -> Image {
        let unit = |x: usize| (x as f32 + 0.5) / SIZE as f32;
        let mut rgba = Vec::with_capacity(SIZE * SIZE * 4);
        for y in 0..SIZE {
            for x in 0..SIZE {
                let (u, v) = (unit(x), unit(y));
                let rgb = match self {
                    Self::Checker => [if (x / 32 + y / 32) % 2 == 0 { 0.9 } else { 0.25 }; 3],
                    Self::UvGrid => {
                        let line = if x % 32 < 2 || y % 32 < 2 { 1.0 } else { 0.0 };
                        [u, v, 0.2].map(|c: f32| c.max(line))
                    }
                    Self::Noise => [fractal_noise(u, v); 3],
                    Self::Bricks => brick_color(u, v),
                    Self::BrickNormals => brick_normal(u, v),
                    Self::White | Self::File => [1.0; 3],
                };
                rgba.extend(rgb.map(|c| (c.clamp(0.0, 1.0) * 255.0 + 0.5) as u8));
                rgba.push(255);
            }
        }
        Image::with_mipmaps(SIZE as u32, SIZE as u32, rgba)
    }
}

fn hash(x: i32, y: i32, seed: i32) -> f32 {
    let mut h = (x.wrapping_mul(374_761_393) ^ y.wrapping_mul(668_265_263) ^ seed.wrapping_mul(1_274_126_177)) as u32;
    h = (h ^ h >> 13).wrapping_mul(1_103_515_245);
    h = (h ^ h >> 16).wrapping_mul(2_654_435_769);
    (h >> 8) as f32 / (1 << 24) as f32
}

/// Value noise with `cells` cells per image, which repeats at the edges.
fn noise(u: f32, v: f32, cells: i32) -> f32 {
    let (x, y) = (u * cells as f32, v * cells as f32);
    let (i, j) = (x.floor(), y.floor());
    let smooth = |t: f32| t * t * (3.0 - 2.0 * t);
    let (a, b) = (smooth(x - i), smooth(y - j));
    let at = |dx: i32, dy: i32| hash((i as i32 + dx).rem_euclid(cells), (j as i32 + dy).rem_euclid(cells), cells);
    let mix = |p: f32, q: f32, t: f32| p + (q - p) * t;
    mix(mix(at(0, 0), at(1, 0), a), mix(at(0, 1), at(1, 1), a), b)
}

fn fractal_noise(u: f32, v: f32) -> f32 {
    (0..5).map(|o| noise(u, v, 4 << o) * 0.5f32.powi(o + 1)).sum::<f32>() / (1.0 - 0.5f32.powi(5))
}

const BRICKS: [f32; 2] = [4.0, 8.0];

/// Distance to the mortar in units of a brick's height, and the brick's number.
fn brick(u: f32, v: f32) -> (f32, i32, i32) {
    let row = (v * BRICKS[1]).floor();
    let x = u * BRICKS[0] + if row as i32 % 2 == 0 { 0.0 } else { 0.5 };
    let (fx, fy) = (x - x.floor(), v * BRICKS[1] - row);
    let aspect = BRICKS[1] / BRICKS[0];
    let edge = (fx.min(1.0 - fx) * aspect).min(fy.min(1.0 - fy));
    (edge, (x.floor() as i32).rem_euclid(BRICKS[0] as i32), row as i32)
}

fn brick_height(u: f32, v: f32) -> f32 {
    let (u, v) = (u.rem_euclid(1.0), v.rem_euclid(1.0));
    ((brick(u, v).0 - 0.06) / 0.08).clamp(0.0, 1.0) + fractal_noise(u, v) * 0.35
}

fn brick_color(u: f32, v: f32) -> [f32; 3] {
    let (edge, x, y) = brick(u, v);
    let grain = fractal_noise(u, v) * 0.3 + 0.75;
    if edge < 0.08 {
        return [0.62, 0.6, 0.56].map(|c| c * grain);
    }
    let shade = 0.75 + 0.4 * hash(x, y, 7);
    [0.68, 0.3, 0.2].map(|c| c * shade * grain)
}

/// Tangent space normal, green up as in OpenGL.
fn brick_normal(u: f32, v: f32) -> [f32; 3] {
    let d = 1.0 / SIZE as f32;
    let dx = brick_height(u + d, v) - brick_height(u - d, v);
    let down = brick_height(u, v + d) - brick_height(u, v - d);
    let n = super::math::normalize_or([-dx * 1.5, down * 1.5, 1.0], [0.0, 0.0, 1.0]);
    n.map(|c| c * 0.5 + 0.5)
}

impl Image {
    /// `rgba` is level 0, row by row from the top.
    pub fn with_mipmaps(width: u32, height: u32, rgba: Vec<u8>) -> Self {
        let mut levels = vec![rgba];
        let (mut w, mut h) = (width as usize, height as usize);
        while w > 1 || h > 1 {
            let next = halve(w, h, levels.last().unwrap());
            (w, h) = ((w / 2).max(1), (h / 2).max(1));
            levels.push(next);
        }
        Self { width, height, levels }
    }

    /// A PNG file, halved until the VPU can hold it.
    pub fn from_png(data: &[u8]) -> Result<Self, String> {
        let image = png::decode(data)?;
        let (mut w, mut h, mut rgba) = (image.width, image.height, image.rgba);
        while w.max(h) > MAX_TEXTURE_SIZE as usize {
            rgba = halve(w, h, &rgba);
            (w, h) = ((w / 2).max(1), (h / 2).max(1));
        }
        Ok(Self::with_mipmaps(w as u32, h as u32, rgba))
    }
}

fn halve(w: usize, h: usize, rgba: &[u8]) -> Vec<u8> {
    let (nw, nh) = ((w / 2).max(1), (h / 2).max(1));
    let mut out = Vec::with_capacity(nw * nh * 4);
    for y in 0..nh {
        for x in 0..nw {
            for c in 0..4 {
                let at = |dx: usize, dy: usize| {
                    u32::from(rgba[((2 * y + dy).min(h - 1) * w + (2 * x + dx).min(w - 1)) * 4 + c])
                };
                out.push(((at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1) + 2) / 4) as u8);
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mipmaps_reach_one_texel() {
        let image = Image::with_mipmaps(5, 2, vec![100; 40]);
        let sizes: Vec<usize> = image.levels.iter().map(Vec::len).collect();
        assert_eq!(sizes, [40, 8, 4]);
        assert!(image.levels.iter().flatten().all(|&b| b == 100));
    }

    #[test]
    fn patterns_fill_the_image_and_normals_point_out() {
        for (pattern, name) in Pattern::ALL {
            let image = pattern.build();
            assert_eq!(image.levels[0].len(), SIZE * SIZE * 4, "{name}");
            assert_eq!(image.levels.len(), 9);
        }
        assert!(Pattern::BrickNormals.build().levels[0].chunks_exact(4).all(|p| p[2] > 128));
    }

    #[test]
    fn large_pngs_are_halved() {
        let (w, h) = (2048, 3);
        let image = Image::from_png(&png::encode_rgba(w, h, &vec![9; w * h * 4])).unwrap();
        assert_eq!((image.width, image.height, image.levels[0].len()), (1024, 1, 4096));
        assert!(Image::from_png(b"no").is_err());
    }
}
