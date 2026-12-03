//! アセットの変換（§11.2）。入力はホストのファイル、出力はパックの中の形式（すべて big-endian）。
//!
//! | 種類 | 形式 |
//! |---|---|
//! | `PAL` | RGB888 × 色数（最大 64 色） |
//! | `SPR` | 16 byte のヘッダー（`frame_w` `frame_h` `frames` `flags`=0 の `u16` ×4、コライダー `x` `y` `w` `h` の `i16` ×4）の後に、フレームごとの 4bpp パターン（SGC の形式、`ceil(w*h/2)` byte を 4 byte 境界へ切り上げ） |
//! | `TEX` | `width` `height`（`u32`）の後に RGBA4444 の texel（1 ワードに 2 texel）。`TEXTURE_UPLOAD` の ID の後ろのペイロードそのまま |
//! | `TILESET` | 16 byte のヘッダー（`tile_w` `tile_h` `u16`、タイル数 `u32`、形式 `u16`（0 = RGB555、1 = INDEX8）、予約 `u16`、予約 `u32`）の後にタイル（行優先の画素。RGB555 は `u16`、INDEX8 は 1 byte でパレット番号 + 64） |
//! | `MODEL` | 境界球（中心 xyz と半径の binary32 ×4）、三角形数 `u32`、三角形ごとに texture `u32` と 27 語（`MODEL_UPLOAD` の三角形そのまま） |

use super::png::Image;

pub const MAX_PALETTE: usize = 64;

/// `.pal`: 1 行に 1 色の `#RRGGBB`（`#` は省略可）。空行と `;`／`//` で始まる行は無視する。
pub fn parse_pal_text(text: &str) -> Result<Vec<[u8; 3]>, String> {
    let mut out = Vec::new();
    for (n, line) in text.lines().enumerate() {
        let l = line.trim();
        if l.is_empty() || l.starts_with(';') || l.starts_with("//") {
            continue;
        }
        let hex = l.trim_start_matches('#');
        if hex.len() != 6 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(format!("palette line {}: expected #RRGGBB, got {l:?}", n + 1));
        }
        let v = u32::from_str_radix(hex, 16).unwrap();
        out.push([(v >> 16) as u8, (v >> 8) as u8, v as u8]);
    }
    check_palette(out)
}

fn check_palette(p: Vec<[u8; 3]>) -> Result<Vec<[u8; 3]>, String> {
    if p.is_empty() {
        return Err("palette is empty".into());
    }
    if p.len() > MAX_PALETTE {
        return Err(format!("palette has {} colors; the sprite CLUT holds {MAX_PALETTE} (spec §8.4)", p.len()));
    }
    Ok(p)
}

/// PNG のパレット（PLTE）、なければ現れる順の一意な不透明色。
pub fn palette_from_image(img: &Image) -> Result<Vec<[u8; 3]>, String> {
    if let Some(p) = &img.palette {
        return check_palette(p.clone());
    }
    let mut out: Vec<[u8; 3]> = Vec::new();
    for px in img.rgba.chunks_exact(4) {
        let c = [px[0], px[1], px[2]];
        if px[3] >= 128 && !out.contains(&c) {
            out.push(c);
            if out.len() > MAX_PALETTE {
                return Err(format!("image has more than {MAX_PALETTE} colors; reduce it before importing (spec §8.4)"));
            }
        }
    }
    check_palette(out)
}

pub fn palette_bytes(p: &[[u8; 3]]) -> Vec<u8> {
    p.iter().flatten().copied().collect()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct Collider {
    pub x: i16,
    pub y: i16,
    pub w: i16,
    pub h: i16,
}

fn nearest(pal: &[[u8; 3]], c: [u8; 3]) -> usize {
    let d = |p: &[u8; 3]| (0..3).map(|i| (i32::from(p[i]) - i32::from(c[i])).pow(2)).sum::<i32>();
    (0..pal.len()).min_by_key(|&i| d(&pal[i])).unwrap_or(0)
}

/// スプライトシートを SPR にする。フレームは `frame_w` × `frame_h` で左から右、上から下の順。
///
/// 色の決め方: インデックスカラー PNG は画素の番号をそのまま使う（0 が透明、1〜7）。
/// それ以外は alpha < 128 を 0 とし、不透明の画素は `palette` の `group` 番目の 8 色（1〜7 番）のうち最も近い色にする。
pub fn sprite_sheet(
    img: &Image,
    frame_w: usize,
    frame_h: usize,
    palette: &[[u8; 3]],
    group: usize,
    collider: Collider,
) -> Result<Vec<u8>, String> {
    if !(1..=255).contains(&frame_w) || !(1..=255).contains(&frame_h) {
        return Err(format!("frame size {frame_w}x{frame_h} must be 1..=255 (SAT width/height are 8-bit)"));
    }
    if img.width % frame_w != 0 || img.height % frame_h != 0 {
        return Err(format!(
            "sheet {}x{} is not a multiple of the frame size {frame_w}x{frame_h}",
            img.width, img.height
        ));
    }
    let (cols, rows) = (img.width / frame_w, img.height / frame_h);
    let frames = cols * rows;
    if frames > 0xFFFF {
        return Err("too many frames".into());
    }
    let group_colors: Vec<[u8; 3]> = (1..8).filter_map(|i| palette.get(group * 8 + i).copied()).collect();
    if img.indices.is_none() && group_colors.is_empty() {
        return Err(format!("palette has no colors in group {group} (indices {}..{})", group * 8 + 1, group * 8 + 7));
    }
    let mut out = Vec::new();
    for v in [frame_w as u16, frame_h as u16, frames as u16, 0] {
        out.extend_from_slice(&v.to_be_bytes());
    }
    for v in [collider.x, collider.y, collider.w, collider.h] {
        out.extend_from_slice(&v.to_be_bytes());
    }
    for f in 0..frames {
        let (fx, fy) = ((f % cols) * frame_w, (f / cols) * frame_h);
        let mut ix = Vec::with_capacity(frame_w * frame_h);
        for y in 0..frame_h {
            for x in 0..frame_w {
                let p = (fy + y) * img.width + fx + x;
                let v = if let Some(indices) = &img.indices {
                    let i = indices[p];
                    if i >= 8 {
                        return Err(format!("indexed sprite uses color {i} at ({}, {}); sprites use 0..=7", fx + x, fy + y));
                    }
                    i
                } else {
                    let px = &img.rgba[p * 4..p * 4 + 4];
                    if px[3] < 128 { 0 } else { 1 + nearest(&group_colors, [px[0], px[1], px[2]]) as u8 }
                };
                ix.push(v);
            }
        }
        let mut packed = pack_4bpp(&ix);
        while packed.len() % 4 != 0 {
            packed.push(0);
        }
        out.extend_from_slice(&packed);
    }
    Ok(out)
}

/// 左の画素が上位 nibble（`cge::sprite::pack_4bpp` と同じ）。
pub fn pack_4bpp(indices: &[u8]) -> Vec<u8> {
    indices.chunks(2).map(|p| (p[0] & 0xF) << 4 | p.get(1).map_or(0, |v| v & 0xF)).collect()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize, Default)]
#[serde(rename_all = "lowercase")]
pub enum TileFormat {
    #[default]
    Rgb555,
    Index8,
}

/// INDEX8 の BG が使える最初のパレット番号（先頭 64 色はスプライトと文字、§8.4）。
pub const BG_INDEX_BASE: u8 = 64;

/// タイルシート（`tile_w` × `tile_h` のタイルを左から右、上から下）を TILESET にする。戻り値はタイル数も返す。
pub fn tileset(img: &Image, tile_w: usize, tile_h: usize, format: TileFormat) -> Result<(Vec<u8>, usize), String> {
    if !(1..=255).contains(&tile_w) || !(1..=255).contains(&tile_h) {
        return Err(format!("tile size {tile_w}x{tile_h} must be 1..=255"));
    }
    if img.width % tile_w != 0 || img.height % tile_h != 0 {
        return Err(format!("sheet {}x{} is not a multiple of the tile size {tile_w}x{tile_h}", img.width, img.height));
    }
    let (cols, rows) = (img.width / tile_w, img.height / tile_h);
    let count = cols * rows;
    if count > 0xFFFF {
        return Err(format!("{count} tiles exceed the 16-bit tile number"));
    }
    if format == TileFormat::Index8 && img.indices.is_none() {
        return Err("an INDEX8 tileset needs an indexed (palette) PNG".into());
    }
    let mut out = Vec::new();
    out.extend_from_slice(&(tile_w as u16).to_be_bytes());
    out.extend_from_slice(&(tile_h as u16).to_be_bytes());
    out.extend_from_slice(&(count as u32).to_be_bytes());
    out.extend_from_slice(&(format as u16).to_be_bytes());
    out.extend_from_slice(&[0; 6]);
    for t in 0..count {
        let (ox, oy) = ((t % cols) * tile_w, (t / cols) * tile_h);
        for y in 0..tile_h {
            for x in 0..tile_w {
                let p = (oy + y) * img.width + ox + x;
                match format {
                    TileFormat::Rgb555 => {
                        let px = &img.rgba[p * 4..p * 4 + 3];
                        let v = u16::from(px[0] >> 3) << 10 | u16::from(px[1] >> 3) << 5 | u16::from(px[2] >> 3);
                        out.extend_from_slice(&v.to_be_bytes());
                    }
                    TileFormat::Index8 => {
                        let i = img.indices.as_ref().unwrap()[p];
                        let v = u16::from(i) + u16::from(BG_INDEX_BASE);
                        if v > 255 {
                            return Err(format!("INDEX8 tile uses palette index {i}; at most {} (192 BG colors)", 255 - BG_INDEX_BASE));
                        }
                        out.push(v as u8);
                    }
                }
            }
        }
    }
    while out.len() % 4 != 0 {
        out.push(0);
    }
    Ok((out, count))
}

/// RGBA8 を TEX（RGBA4444）にする。幅・高さは 1〜1024（VPU の制約）。
pub fn texture(img: &Image) -> Result<Vec<u8>, String> {
    if !(1..=1024).contains(&img.width) || !(1..=1024).contains(&img.height) {
        return Err(format!("texture {}x{} must be 1..=1024 per side", img.width, img.height));
    }
    let mut out = Vec::new();
    out.extend_from_slice(&(img.width as u32).to_be_bytes());
    out.extend_from_slice(&(img.height as u32).to_be_bytes());
    for px in img.rgba.chunks_exact(4) {
        // byte0 = R<<4 | G, byte1 = B<<4 | A (spec_VPU.md)
        out.push(px[0] & 0xF0 | px[1] >> 4);
        out.push(px[2] & 0xF0 | px[3] >> 4);
    }
    while out.len() % 4 != 0 {
        out.push(0);
    }
    Ok(out)
}

type V3 = [f32; 3];

fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

fn normalize(a: V3) -> V3 {
    let l = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt();
    if l > 0.0 { [a[0] / l, a[1] / l, a[2] / l] } else { [0.0, 0.0, 1.0] }
}

/// Wavefront OBJ を MODEL にする。多角形は扇状に三角形へ分け、法線がなければ面の法線を使う。
/// `texture` は三角形の texture 番号（0 は色だけ）、`color` は頂点色 0xRRGGBBAA。
pub fn obj_model(text: &str, texture: u32, color: u32) -> Result<Vec<u8>, String> {
    let (mut vs, mut vts, mut vns): (Vec<V3>, Vec<[f32; 2]>, Vec<V3>) = (vec![], vec![], vec![]);
    struct Corner {
        p: V3,
        n: Option<V3>,
        uv: [f32; 2],
    }
    let mut tris: Vec<[Corner; 3]> = Vec::new();
    let num = |s: &str, line: usize| s.parse::<f32>().map_err(|_| format!("OBJ line {line}: bad number {s:?}"));
    for (ln, line) in text.lines().enumerate() {
        let ln = ln + 1;
        let mut t = line.split_whitespace();
        match t.next() {
            Some("v") => {
                let c: Vec<&str> = t.collect();
                if c.len() < 3 {
                    return Err(format!("OBJ line {ln}: v needs 3 numbers"));
                }
                vs.push([num(c[0], ln)?, num(c[1], ln)?, num(c[2], ln)?]);
            }
            Some("vt") => {
                let c: Vec<&str> = t.collect();
                if c.len() < 2 {
                    return Err(format!("OBJ line {ln}: vt needs 2 numbers"));
                }
                vts.push([num(c[0], ln)?, 1.0 - num(c[1], ln)?]);
            }
            Some("vn") => {
                let c: Vec<&str> = t.collect();
                if c.len() < 3 {
                    return Err(format!("OBJ line {ln}: vn needs 3 numbers"));
                }
                vns.push(normalize([num(c[0], ln)?, num(c[1], ln)?, num(c[2], ln)?]));
            }
            Some("f") => {
                let mut face = Vec::new();
                for ref_ in t {
                    let mut parts = ref_.split('/');
                    let idx = |s: Option<&str>, len: usize| -> Result<Option<usize>, String> {
                        match s {
                            None | Some("") => Ok(None),
                            Some(s) => {
                                let i: i64 = s.parse().map_err(|_| format!("OBJ line {ln}: bad index {s:?}"))?;
                                let r = if i < 0 { len as i64 + i } else { i - 1 };
                                if r < 0 || r as usize >= len {
                                    return Err(format!("OBJ line {ln}: index {i} out of range"));
                                }
                                Ok(Some(r as usize))
                            }
                        }
                    };
                    let p = idx(parts.next(), vs.len())?.ok_or(format!("OBJ line {ln}: face without position"))?;
                    let uv = idx(parts.next(), vts.len())?;
                    let n = idx(parts.next(), vns.len())?;
                    face.push(Corner { p: vs[p], n: n.map(|i| vns[i]), uv: uv.map_or([0.0, 0.0], |i| vts[i]) });
                }
                if face.len() < 3 {
                    return Err(format!("OBJ line {ln}: face needs at least 3 vertices"));
                }
                let mut it = face.into_iter();
                let first = it.next().unwrap();
                let mut prev = it.next().unwrap();
                for next in it {
                    let c = |k: &Corner| Corner { p: k.p, n: k.n, uv: k.uv };
                    tris.push([c(&first), c(&prev), c(&next)]);
                    prev = next;
                }
            }
            _ => {}
        }
    }
    if tris.is_empty() {
        return Err("OBJ has no faces".into());
    }
    if tris.len() * 28 + 2 > 1024 {
        return Err(format!(
            "model has {} triangles; one MODEL_UPLOAD command must fit one IPC message (1024 words, up to 36 triangles)",
            tris.len()
        ));
    }
    let mut lo = [f32::MAX; 3];
    let mut hi = [f32::MIN; 3];
    for t in &tris {
        for c in t {
            for i in 0..3 {
                lo[i] = lo[i].min(c.p[i]);
                hi[i] = hi[i].max(c.p[i]);
            }
        }
    }
    let center = [(lo[0] + hi[0]) / 2.0, (lo[1] + hi[1]) / 2.0, (lo[2] + hi[2]) / 2.0];
    let radius = tris
        .iter()
        .flatten()
        .map(|c| {
            let d = sub(c.p, center);
            (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt()
        })
        .fold(0.0f32, f32::max);
    let mut out = Vec::new();
    for v in [center[0], center[1], center[2], radius] {
        out.extend_from_slice(&v.to_bits().to_be_bytes());
    }
    out.extend_from_slice(&(tris.len() as u32).to_be_bytes());
    for t in &tris {
        let face_n = normalize(cross(sub(t[1].p, t[0].p), sub(t[2].p, t[0].p)));
        out.extend_from_slice(&texture.to_be_bytes());
        for c in t {
            let n = c.n.unwrap_or(face_n);
            for v in [c.p[0], c.p[1], c.p[2], n[0], n[1], n[2], c.uv[0], c.uv[1]] {
                out.extend_from_slice(&v.to_bits().to_be_bytes());
            }
            out.extend_from_slice(&color.to_be_bytes());
        }
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cge::png;

    fn rgba_image(w: usize, h: usize, f: impl Fn(usize, usize) -> [u8; 4]) -> Image {
        let mut px = Vec::new();
        for y in 0..h {
            for x in 0..w {
                px.extend_from_slice(&f(x, y));
            }
        }
        png::decode(&png::encode_rgba(w, h, &px)).unwrap()
    }

    #[test]
    fn pal_text() {
        let p = parse_pal_text("; c\n#000000\nFF8000\n\n// x\n#0000ff\n").unwrap();
        assert_eq!(p, vec![[0, 0, 0], [255, 128, 0], [0, 0, 255]]);
        assert!(parse_pal_text("#12345").is_err());
        assert!(parse_pal_text("").is_err());
        let many = "#000000\n".repeat(65);
        assert!(parse_pal_text(&many).unwrap_err().contains("64"));
    }

    #[test]
    fn palette_from_rgba_image_skips_transparent() {
        let img = rgba_image(2, 2, |x, y| if x == 0 && y == 0 { [9, 9, 9, 0] } else { [x as u8 * 100, 0, 0, 255] });
        assert_eq!(palette_from_image(&img).unwrap(), vec![[100, 0, 0], [0, 0, 0]]);
    }

    #[test]
    fn sprite_sheet_packs_frames_and_maps_group() {
        // palette group 1 = indices 8..15; colors 9 (red) and 10 (green)
        let mut pal = vec![[0u8; 3]; 16];
        pal[9] = [255, 0, 0];
        pal[10] = [0, 255, 0];
        // two 2x2 frames side by side: frame0 = red,green / transparent,red; frame1 = all green
        let img = rgba_image(4, 2, |x, y| match (x, y) {
            (0, 0) | (1, 1) => [250, 10, 10, 255],
            (1, 0) => [10, 240, 10, 255],
            (0, 1) => [0, 0, 0, 0],
            _ => [0, 250, 0, 255],
        });
        let s = sprite_sheet(&img, 2, 2, &pal, 1, Collider { x: 0, y: 0, w: 2, h: 2 }).unwrap();
        assert_eq!(&s[0..8], &[0, 2, 0, 2, 0, 2, 0, 0]);
        assert_eq!(&s[8..16], &[0, 0, 0, 0, 0, 2, 0, 2]); // collider x y w h
        // frame 0: indices 1,2,0,1 -> 0x12, 0x01, padded to 4 bytes
        assert_eq!(&s[16..20], &[0x12, 0x01, 0, 0]);
        // frame 1: all green = index 2
        assert_eq!(&s[20..24], &[0x22, 0x22, 0, 0]);
        assert_eq!(s.len(), 24);
    }

    #[test]
    fn sprite_sheet_rejects_bad_sizes_and_missing_group() {
        let img = rgba_image(4, 4, |_, _| [1, 2, 3, 255]);
        let pal = vec![[0u8; 3]; 8];
        assert!(sprite_sheet(&img, 3, 4, &pal, 0, Collider::default()).is_err());
        assert!(sprite_sheet(&img, 4, 4, &pal, 1, Collider::default()).is_err()); // group 1 has no colors
        assert!(sprite_sheet(&img, 0, 4, &pal, 0, Collider::default()).is_err());
    }

    #[test]
    fn tileset_rgb555_and_index8() {
        // two 2x1 tiles side by side: (white, black) and (red, green)
        let img = rgba_image(4, 1, |x, _| [[255, 255, 255, 255], [0, 0, 0, 255], [255, 0, 0, 255], [0, 255, 0, 255]][x]);
        let (t, n) = tileset(&img, 2, 1, TileFormat::Rgb555).unwrap();
        assert_eq!(n, 2);
        assert_eq!(&t[0..8], &[0, 2, 0, 1, 0, 0, 0, 2]);
        assert_eq!(&t[16..24], &[0x7F, 0xFF, 0, 0, 0x7C, 0, 0x03, 0xE0]);
        assert!(tileset(&img, 3, 1, TileFormat::Rgb555).is_err());
        assert!(tileset(&img, 2, 1, TileFormat::Index8).unwrap_err().contains("indexed"));
    }

    #[test]
    fn tileset_index8_adds_the_bg_base() {
        let img = Image { width: 2, height: 1, rgba: vec![0; 8], indices: Some(vec![0, 5]), palette: Some(vec![[0; 3]; 6]) };
        let (t, n) = tileset(&img, 1, 1, TileFormat::Index8).unwrap();
        assert_eq!((n, &t[16..18]), (2, &[64u8, 69][..]));
        let big = Image { indices: Some(vec![0, 200]), ..img };
        assert!(tileset(&big, 1, 1, TileFormat::Index8).unwrap_err().contains("192"));
    }

    #[test]
    fn texture_is_rgba4444_big_endian() {
        let img = rgba_image(2, 1, |x, _| if x == 0 { [0xFF, 0x80, 0x40, 0x20] } else { [0, 0, 0, 0xFF] });
        let t = texture(&img).unwrap();
        assert_eq!(&t[0..8], &[0, 0, 0, 2, 0, 0, 0, 1]);
        assert_eq!(&t[8..12], &[0xF8, 0x42, 0x00, 0x0F]);
    }

    const CUBE_QUAD: &str = "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nf 1/1 2/2 3/3 4/4\n";

    #[test]
    fn obj_quad_becomes_two_triangles_with_face_normals() {
        let m = obj_model(CUBE_QUAD, 0, 0xFFFF_FFFF).unwrap();
        let w = |i: usize| u32::from_be_bytes(m[i * 4..i * 4 + 4].try_into().unwrap());
        let f = |i: usize| f32::from_bits(w(i));
        assert_eq!((f(0), f(1), f(2)), (1.0, 1.0, 0.0)); // bounding sphere center
        assert!((f(3) - 2f32.sqrt()).abs() < 1e-6);
        assert_eq!(w(4), 2);
        assert_eq!(m.len(), (5 + 2 * 28) * 4);
        assert_eq!(w(5), 0); // texture
        assert_eq!((f(6 + 3), f(6 + 4), f(6 + 5)), (0.0, 0.0, 1.0)); // normal of vertex 0
        assert_eq!(f(6 + 7), 1.0); // v flipped: vt 0 0 -> v = 1
        assert_eq!(w(6 + 8), 0xFFFF_FFFF);
    }

    #[test]
    fn obj_errors() {
        assert!(obj_model("v 0 0 0\n", 0, 0).unwrap_err().contains("no faces"));
        assert!(obj_model("v 0 0 0\nf 1 2 3\n", 0, 0).unwrap_err().contains("out of range"));
        assert!(obj_model("v 0 0 x\n", 0, 0).is_err());
        let mut big = String::from("v 0 0 0\nv 1 0 0\nv 0 1 0\n");
        for _ in 0..40 {
            big.push_str("f 1 2 3\n");
        }
        assert!(obj_model(&big, 0, 0).unwrap_err().contains("36"));
    }
}
