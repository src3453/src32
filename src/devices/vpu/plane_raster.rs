//! Integer model of the RTL plane-equation shader (`vpu_plane_raster.sv`).
//!
//! The RTL is the reference; this file reproduces it bit for bit so the
//! emulator's triangles match the hardware (pixels, depth and error cases).
//! Change both together and regenerate `tools/rtl-timing/results/plane_vectors.txt`.
//!
//! Per triangle the RTL divides once per barycentric start value and gradient
//! (Q32), builds every attribute as a plane `a2 + b0*(a0-a2) + b1*(a1-a2)` held
//! as `raw Q16 value << 32` in 80 bits, and steps the planes by adding gradients
//! while the coverage scan moves. Gouraud (non-textured) colour divides the colour
//! planes by the `sum(b_i/w_i)` plane per pixel.

use super::vpu::rgb555_dither;

/// What the shader is asked to draw (the RTL `shading_mode`, `textured`, `width`, `height`).
#[derive(Clone, Copy, Debug)]
pub struct Config {
    pub shading_mode: u32,
    pub textured: bool,
    pub tex_width: u32,
    pub tex_height: u32,
    /// Render target size in pixels (the RTL is fixed at 320x240).
    pub screen_width: i64,
    pub screen_height: i64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pixel {
    pub x: u32,
    pub y: u32,
    /// RGBA after texture modulation and RGB555 dithering (as `pixel_rgba`).
    pub rgba: [u8; 4],
    /// Interpolated depth, raw Q16.16 (as `pixel_depth`).
    pub depth: i32,
}

#[derive(Debug, Default)]
pub struct Raster {
    pub pixels: Vec<Pixel>,
    /// Pixels of the clipped bounding box (0 when the triangle is rejected).
    pub bbox: u64,
    /// The RTL `error` flag: the triangle was aborted (pixels before it stay).
    pub error: bool,
}

const PLANE_BITS: u32 = 80;
const ONE_PLANE: i128 = 1 << 48;

fn wrap_plane(v: i128) -> i128 {
    (v << (128 - PLANE_BITS)) >> (128 - PLANE_BITS)
}

fn s20(word: i32) -> i64 {
    let v = (word >> 8) as i64;
    (v << 44) >> 44
}

fn edge(a: (i64, i64), b: (i64, i64), s: (i64, i64)) -> i64 {
    (s.0 - a.0) * (b.1 - a.1) - (s.1 - a.1) * (b.0 - a.0)
}

/// `words`: three vertices of ten Q16 words (x, y, z, 1/w, r, g, b, a, u, v).
/// `texel(x, y)` returns the RGBA4444 texel.
pub fn rasterize(words: &[i32; 30], cfg: &Config, texel: &dyn Fn(u32, u32) -> u16) -> Raster {
    let mut out = Raster::default();
    let textured = cfg.textured;
    let bad = (textured
        && (cfg.tex_width == 0 || cfg.tex_width > 1024 || cfg.tex_height == 0 || cfg.tex_height > 1024))
        || (textured && cfg.shading_mode > 2)
        || (!textured && cfg.shading_mode > 1);
    if bad {
        out.error = true;
        return out;
    }
    let gouraud = if textured { cfg.shading_mode == 2 } else { cfg.shading_mode == 1 };
    let persp = gouraud && !textured;
    let texture_mode = if textured { cfg.shading_mode } else { 0 };

    let vx: [i64; 3] = std::array::from_fn(|i| s20(words[i * 10]));
    let vy: [i64; 3] = std::array::from_fn(|i| s20(words[i * 10 + 1]));
    let v = |i: usize| (vx[i], vy[i]);
    let (min_x, max_x) = (*vx.iter().min().unwrap(), *vx.iter().max().unwrap());
    let (min_y, max_y) = (*vy.iter().min().unwrap(), *vy.iter().max().unwrap());
    let setup = edge(v(0), v(1), v(2));
    let (sw, sh) = (cfg.screen_width, cfg.screen_height);
    if setup == 0 || max_x < 0 || max_y < 0 || min_x >= sw << 8 || min_y >= sh << 8 {
        return out;
    }
    let left = if min_x < 0 { 0 } else { min_x >> 8 };
    let top = if min_y < 0 { 0 } else { min_y >> 8 };
    let right = if max_x > (sw - 1) << 8 { sw - 1 } else { max_x >> 8 };
    let bottom = if max_y > (sh - 1) << 8 { sh - 1 } else { max_y >> 8 };
    out.bbox = ((right - left + 1) * (bottom - top + 1)) as u64;
    let negative = setup < 0;
    let area = setup.unsigned_abs() as i128;
    let sign = |x: i64| if negative { -x } else { x };

    // Barycentric start values and gradients (Q32), truncating division.
    let sample = (left * 256 + 128, top * 256 + 128);
    let w0 = sign(edge(v(1), v(2), sample)) as i128;
    let w1 = sign(edge(v(2), v(0), sample)) as i128;
    let gx0 = sign((vy[2] - vy[1]) << 8) as i128;
    let gx1 = sign((vy[0] - vy[2]) << 8) as i128;
    let gy0 = sign((vx[1] - vx[2]) << 8) as i128;
    let gy1 = sign((vx[2] - vx[0]) << 8) as i128;
    let mut bs = [0i128; 6];
    for (pair, (a, b)) in [(w0, w1), (gx0, gx1), (gy0, gy1)].into_iter().enumerate() {
        let qa = (a.abs() << 32) / area;
        let qb = (b.abs() << 32) / area;
        if qa >= 1 << 47 || qb >= 1 << 47 {
            out.error = true;
            return out;
        }
        bs[pair * 2] = if a < 0 { -qa } else { qa };
        bs[pair * 2 + 1] = if b < 0 { -qb } else { qb };
    }

    // Plane vertex values: depth, u, v, colour (r,g,b,a), sum(1/w).
    let need = [true, textured, textured, gouraud, gouraud, gouraud, gouraud, persp];
    let mut av = [[0i128; 3]; 8];
    for i in 0..3 {
        let word = |k: usize| words[i * 10 + k] as i128;
        av[0][i] = word(2);
        av[1][i] = word(8);
        av[2][i] = word(9);
        for c in 0..4 {
            av[3 + c][i] = if persp { (word(3) * word(4 + c)) >> 16 } else { word(4 + c) };
        }
        av[7][i] = word(3);
    }
    let mut p0 = [0i128; 8];
    let mut gxp = [0i128; 8];
    let mut gyp = [0i128; 8];
    for k in 0..8 {
        if !need[k] {
            continue;
        }
        let ga0 = av[k][0] - av[k][2];
        let ga1 = av[k][1] - av[k][2];
        p0[k] = wrap_plane((av[k][2] << 32) + bs[0] * ga0 + bs[1] * ga1);
        gxp[k] = wrap_plane(bs[2] * ga0 + bs[3] * ga1);
        gyp[k] = wrap_plane(bs[4] * ga0 + bs[5] * ga1);
    }

    let raw32 = |p: i128| ((p >> 32) & 0xffff_ffff) as u32 as i32;
    let fits32 = |p: i128| (p >> 63) == 0 || (p >> 63) == -1;
    for y in top..=bottom {
        for x in left..=right {
            let s = (x * 256 + 128, y * 256 + 128);
            let e = [edge(v(1), v(2), s), edge(v(2), v(0), s), edge(v(0), v(1), s)];
            let covered = if negative { e.iter().all(|&e| e <= 0) } else { e.iter().all(|&e| e >= 0) };
            if !covered {
                continue;
            }
            let (dx, dy) = ((x - left) as i128, (y - top) as i128);
            let plane = |k: usize| wrap_plane(p0[k] + dx * gxp[k] + dy * gyp[k]);
            let depth = raw32(plane(0));
            let mut attrs = [0i32; 4];
            if persp {
                let den = plane(7);
                let den32 = raw32(den);
                let den_mag = (den32 as i64).unsigned_abs() as u128;
                let mut fail = !fits32(den);
                for c in 0..4 {
                    let nc = plane(3 + c);
                    let nc32 = raw32(nc);
                    fail |= !fits32(nc);
                    let mag = (nc32 as i64).unsigned_abs() as u128;
                    // The RTL keeps the sign of bit 63 of the plane, not of the 32-bit value.
                    let neg = ((nc >> 63) & 1) != ((den >> 63) & 1);
                    if den_mag == 0 || (mag >> 16) >= den_mag {
                        fail = true;
                        continue;
                    }
                    let q = ((mag << 16) / den_mag) as i128;
                    let sq = if neg { -q } else { q };
                    if sq != sq as i32 as i128 {
                        fail = true;
                    }
                    attrs[c] = sq as i32;
                }
                if fail {
                    out.error = true;
                    return out;
                }
            } else if gouraud {
                for c in 0..4 {
                    attrs[c] = raw32(plane(3 + c));
                }
            } else {
                for c in 0..4 {
                    attrs[c] = words[c + 4];
                }
            }
            let nibbles = if textured {
                let tex = |p: i128, dim: u32| -> u32 {
                    if p <= 0 {
                        0
                    } else if p >= ONE_PLANE {
                        (dim - 1) & 0x3ff
                    } else {
                        ((((p >> 16) & 0xffff_ffff) as u64 * dim as u64) >> 32) as u32 & 0x3ff
                    }
                };
                texel(tex(plane(1), cfg.tex_width), tex(plane(2), cfg.tex_height))
            } else {
                0
            };
            let mut rgba8 = [0u8; 4];
            for c in 0..4 {
                let a = attrs[c];
                let clamped = if a < 0 { 0u64 } else if a > 65536 { 65536 } else { a as u64 };
                let t = if textured { let n = ((nibbles >> (12 - 4 * c)) & 0xf) as u64; n * 17 } else { 255 };
                let selected = if textured && texture_mode == 0 { 65536 } else { clamped };
                rgba8[c] = (((selected * t + 32768) >> 16) & 0xff) as u8;
            }
            let rgb = rgb555_dither([rgba8[0], rgba8[1], rgba8[2]], x as usize, y as usize);
            out.pixels.push(Pixel { x: x as u32, y: y as u32, rgba: [rgb[0], rgb[1], rgb[2], rgba8[3]], depth });
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Vectors recorded from the RTL (`tools/rtl-timing/results/plane_vectors.txt`):
    /// `C idx mode textured dims words..`, `E error`, then `P x y rgba depth` lines.
    const VECTORS: &str = include_str!("../../../tools/rtl-timing/results/plane_vectors.txt");

    #[test]
    fn model_matches_the_rtl_pixel_for_pixel() {
        let mut cases = 0;
        let mut pixels = 0usize;
        let mut lines = VECTORS.lines().peekable();
        while let Some(line) = lines.next() {
            let f: Vec<&str> = line.split_whitespace().collect();
            assert_eq!(f[0], "C");
            let hex = |s: &str| u32::from_str_radix(s, 16).unwrap();
            let idx: u32 = f[1].parse().unwrap();
            let (mode, textured, dims) = (f[2].parse::<u32>().unwrap(), f[3] == "1", f[4].parse::<u32>().unwrap());
            let words: [i32; 30] = std::array::from_fn(|i| hex(f[5 + i]) as i32);
            let cfg = Config {
                shading_mode: mode,
                textured,
                tex_width: dims >> 16 & 0x7ff,
                tex_height: dims & 0x7ff,
                screen_width: 320,
                screen_height: 240,
            };
            let texel = |x: u32, y: u32| {
                let a = y * cfg.tex_width + x;
                (((a & 0xf) << 12 | (a >> 4 & 0xf) << 8 | (a >> 8 & 0xf) << 4 | (a >> 12 & 0xf)) as u16) ^ 0x5a3c
            };
            let result = rasterize(&words, &cfg, &texel);
            let error: Vec<&str> = lines.next().unwrap().split_whitespace().collect();
            assert_eq!(result.error, error[1] == "1", "case {idx}: error flag");
            let mut got = result.pixels.iter();
            while lines.peek().is_some_and(|l| l.starts_with('P')) {
                let p: Vec<&str> = lines.next().unwrap().split_whitespace().collect();
                let want = Pixel {
                    x: p[1].parse().unwrap(),
                    y: p[2].parse().unwrap(),
                    rgba: hex(p[3]).to_be_bytes(),
                    depth: hex(p[4]) as i32,
                };
                assert_eq!(got.next(), Some(&want), "case {idx}");
                pixels += 1;
            }
            assert_eq!(got.next(), None, "case {idx}: extra pixels");
            cases += 1;
        }
        assert!(cases > 50 && pixels > 1000, "{cases} cases, {pixels} pixels");
    }
}
