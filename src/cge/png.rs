//! 最小限の PNG デコーダ（非インターレース、ビット深度 1/2/4/8/16、色型 0/2/3/4/6）。
//! CRC は検証しない（アセット取り込み用で、壊れたファイルは zlib か行長で失敗する）。

use miniz_oxide::inflate::decompress_to_vec_zlib;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Image {
    pub width: usize,
    pub height: usize,
    /// 行優先の RGBA8。
    pub rgba: Vec<u8>,
    /// インデックスカラー PNG のときだけ: 画素ごとのパレット番号。
    pub indices: Option<Vec<u8>>,
    /// インデックスカラー PNG のときだけ: PLTE。
    pub palette: Option<Vec<[u8; 3]>>,
}

fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

pub fn decode(data: &[u8]) -> Result<Image, String> {
    const SIG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    if data.len() < 8 || data[..8] != SIG {
        return Err("not a PNG".into());
    }
    let (mut w, mut h, mut depth, mut ctype, mut interlace) = (0usize, 0usize, 0u8, 0u8, 0u8);
    let mut plte: Vec<[u8; 3]> = Vec::new();
    let mut trns: Vec<u8> = Vec::new();
    let mut idat: Vec<u8> = Vec::new();
    let mut at = 8;
    let mut seen_ihdr = false;
    while at + 8 <= data.len() {
        let len = be32(&data[at..]) as usize;
        let tag = &data[at + 4..at + 8];
        let body = data.get(at + 8..at + 8 + len).ok_or("truncated PNG chunk")?;
        match tag {
            b"IHDR" => {
                if len < 13 {
                    return Err("bad IHDR".into());
                }
                w = be32(body) as usize;
                h = be32(&body[4..]) as usize;
                depth = body[8];
                ctype = body[9];
                interlace = body[12];
                seen_ihdr = true;
            }
            b"PLTE" => plte = body.chunks_exact(3).map(|c| [c[0], c[1], c[2]]).collect(),
            b"tRNS" => trns = body.to_vec(),
            b"IDAT" => idat.extend_from_slice(body),
            b"IEND" => break,
            _ => {}
        }
        at += 12 + len;
    }
    if !seen_ihdr || w == 0 || h == 0 {
        return Err("missing IHDR".into());
    }
    if w > 16384 || h > 16384 {
        return Err("PNG too large".into());
    }
    if interlace != 0 {
        return Err("interlaced PNG is not supported".into());
    }
    let channels = match ctype {
        0 | 3 => 1,
        2 => 3,
        4 => 2,
        6 => 4,
        _ => return Err(format!("bad PNG color type {ctype}")),
    };
    let ok_depth = match ctype {
        0 => matches!(depth, 1 | 2 | 4 | 8 | 16),
        3 => matches!(depth, 1 | 2 | 4 | 8),
        _ => matches!(depth, 8 | 16),
    };
    if !ok_depth {
        return Err(format!("unsupported PNG bit depth {depth} for color type {ctype}"));
    }
    let bits_pp = channels * depth as usize;
    let stride = (w * bits_pp).div_ceil(8);
    let bpp = bits_pp.div_ceil(8).max(1);
    let raw = decompress_to_vec_zlib(&idat).map_err(|e| format!("PNG zlib error: {e:?}"))?;
    if raw.len() < (stride + 1) * h {
        return Err("PNG data too short".into());
    }
    // unfilter
    let mut img = vec![0u8; stride * h];
    for y in 0..h {
        let ft = raw[y * (stride + 1)];
        let src = &raw[y * (stride + 1) + 1..(y + 1) * (stride + 1)];
        for x in 0..stride {
            let a = if x >= bpp { img[y * stride + x - bpp] } else { 0 };
            let b = if y > 0 { img[(y - 1) * stride + x] } else { 0 };
            let c = if x >= bpp && y > 0 { img[(y - 1) * stride + x - bpp] } else { 0 };
            let add = match ft {
                0 => 0,
                1 => a,
                2 => b,
                3 => ((u16::from(a) + u16::from(b)) / 2) as u8,
                4 => {
                    let (pa, pb, pc) = (i16::from(a), i16::from(b), i16::from(c));
                    let p = pa + pb - pc;
                    let (da, db, dc) = ((p - pa).abs(), (p - pb).abs(), (p - pc).abs());
                    if da <= db && da <= dc { a } else if db <= dc { b } else { c }
                }
                _ => return Err(format!("bad PNG filter {ft}")),
            };
            img[y * stride + x] = src[x].wrapping_add(add);
        }
    }
    // sample reader: the n-th sample of row y, scaled to 8 bits unless `raw_value`
    let sample = |y: usize, n: usize, raw_value: bool| -> u8 {
        let row = &img[y * stride..(y + 1) * stride];
        match depth {
            8 => row[n],
            16 => row[n * 2],
            d => {
                let per = 8 / d as usize;
                let byte = row[n / per];
                let shift = 8 - d as usize * (n % per + 1);
                let v = (byte >> shift) & ((1u8 << d) - 1);
                if raw_value { v } else { v * (255 / ((1u8 << d) - 1)) }
            }
        }
    };
    let mut rgba = vec![0u8; w * h * 4];
    let mut indices = (ctype == 3).then(|| vec![0u8; w * h]);
    let trns_gray = (ctype == 0 && trns.len() >= 2).then(|| u16::from_be_bytes([trns[0], trns[1]]));
    for y in 0..h {
        for x in 0..w {
            let o = (y * w + x) * 4;
            let px = match ctype {
                0 => {
                    let g = sample(y, x, false);
                    let a = match trns_gray {
                        Some(t) if u16::from(sample(y, x, true)) == t || (depth == 16 && u16::from(g) == t >> 8) => 0,
                        _ => 255,
                    };
                    [g, g, g, a]
                }
                2 => [sample(y, x * 3, false), sample(y, x * 3 + 1, false), sample(y, x * 3 + 2, false), 255],
                3 => {
                    let i = sample(y, x, true);
                    if let Some(ix) = indices.as_mut() {
                        ix[y * w + x] = i;
                    }
                    let c = *plte.get(i as usize).ok_or("PNG index out of palette")?;
                    [c[0], c[1], c[2], trns.get(i as usize).copied().unwrap_or(255)]
                }
                4 => {
                    let g = sample(y, x * 2, false);
                    [g, g, g, sample(y, x * 2 + 1, false)]
                }
                _ => [
                    sample(y, x * 4, false),
                    sample(y, x * 4 + 1, false),
                    sample(y, x * 4 + 2, false),
                    sample(y, x * 4 + 3, false),
                ],
            };
            rgba[o..o + 4].copy_from_slice(&px);
        }
    }
    Ok(Image { width: w, height: h, rgba, indices, palette: (ctype == 3).then_some(plte) })
}

fn crc32(data: &[u8]) -> u32 {
    !data.iter().fold(!0u32, |crc, &byte| {
        (0..8).fold(crc ^ u32::from(byte), |c, _| if c & 1 != 0 { c >> 1 ^ 0xEDB8_8320 } else { c >> 1 })
    })
}

/// テストとエディタの書き出し用の最小エンコーダ（RGBA8、フィルタなし）。
pub fn encode_rgba(width: usize, height: usize, rgba: &[u8]) -> Vec<u8> {
    let mut raw = Vec::with_capacity((width * 4 + 1) * height);
    for y in 0..height {
        raw.push(0);
        raw.extend_from_slice(&rgba[y * width * 4..(y + 1) * width * 4]);
    }
    let mut out = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    let chunk = |out: &mut Vec<u8>, tag: &[u8; 4], body: &[u8]| {
        out.extend_from_slice(&(body.len() as u32).to_be_bytes());
        let start = out.len();
        out.extend_from_slice(tag);
        out.extend_from_slice(body);
        let crc = crc32(&out[start..]);
        out.extend_from_slice(&crc.to_be_bytes());
    };
    let mut ihdr = Vec::new();
    ihdr.extend_from_slice(&(width as u32).to_be_bytes());
    ihdr.extend_from_slice(&(height as u32).to_be_bytes());
    ihdr.extend_from_slice(&[8, 6, 0, 0, 0]);
    chunk(&mut out, b"IHDR", &ihdr);
    chunk(&mut out, b"IDAT", &miniz_oxide::deflate::compress_to_vec_zlib(&raw, 6));
    chunk(&mut out, b"IEND", &[]);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chunks_have_their_crc() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
        assert!(encode_rgba(1, 1, &[0; 4]).ends_with(b"IEND\xAE\x42\x60\x82"));
    }

    #[test]
    fn rgba_round_trip() {
        let px: Vec<u8> = (0..4 * 3 * 4).map(|i| (i * 7) as u8).collect();
        let png = encode_rgba(4, 3, &px);
        let img = decode(&png).unwrap();
        assert_eq!((img.width, img.height), (4, 3));
        assert_eq!(img.rgba, px);
        assert!(img.indices.is_none());
    }

    /// 2 bpp indexed, with PLTE and tRNS, and a Sub filter on the second row.
    #[test]
    fn indexed_with_transparency_and_filter() {
        let mut out = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
        let chunk = |out: &mut Vec<u8>, tag: &[u8; 4], body: &[u8]| {
            out.extend_from_slice(&(body.len() as u32).to_be_bytes());
            out.extend_from_slice(tag);
            out.extend_from_slice(body);
            out.extend_from_slice(&[0; 4]);
        };
        let mut ihdr = Vec::new();
        ihdr.extend_from_slice(&4u32.to_be_bytes());
        ihdr.extend_from_slice(&2u32.to_be_bytes());
        ihdr.extend_from_slice(&[2, 3, 0, 0, 0]);
        chunk(&mut out, b"IHDR", &ihdr);
        chunk(&mut out, b"PLTE", &[0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255]);
        chunk(&mut out, b"tRNS", &[0]);
        // row 0: indices 0,1,2,3 -> 0b00_01_10_11; row 1 (Sub): stored byte = 0b00_01_10_11 - 0 = same
        let raw = [0u8, 0b0001_1011, 1, 0b0001_1011];
        chunk(&mut out, b"IDAT", &miniz_oxide::deflate::compress_to_vec_zlib(&raw, 6));
        chunk(&mut out, b"IEND", &[]);
        let img = decode(&out).unwrap();
        assert_eq!(img.indices.as_deref(), Some(&[0, 1, 2, 3, 0, 1, 2, 3][..]));
        assert_eq!(&img.rgba[0..4], &[0, 0, 0, 0]); // index 0 is transparent via tRNS
        assert_eq!(&img.rgba[4..8], &[255, 0, 0, 255]);
        assert_eq!(img.palette.as_ref().unwrap().len(), 4);
    }

    #[test]
    fn rejects_garbage() {
        assert!(decode(b"nope").is_err());
        let mut png = encode_rgba(1, 1, &[1, 2, 3, 4]);
        png.truncate(png.len() - 30);
        assert!(decode(&png).is_err());
    }
}
