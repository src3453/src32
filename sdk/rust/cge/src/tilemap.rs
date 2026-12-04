//! パックの `TILESET`／`TILEMAP` の読み込み（doc/spec_CGE.md §8.2、§11.2、書き出しは `src/cge/convert.rs`、`src/cge/tilemap.rs`）。
//! big-endian。
use crate::Fx;

pub const SET_HEADER_LEN: usize = 16;
pub const MAP_HEADER_LEN: usize = 16;

pub const ATTR_SOLID: u8 = 1;
pub const ATTR_PLATFORM: u8 = 2;
pub const ATTR_SLOPE_L: u8 = 4;
pub const ATTR_SLOPE_R: u8 = 8;
pub const ATTR_HAZARD: u8 = 16;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TileError {
    Truncated,
    BadHeader,
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TileFormat {
    Rgb555,
    Index8,
}

#[derive(Clone, Copy, Debug)]
pub struct Tileset<'a> {
    pub tile_w: u16,
    pub tile_h: u16,
    pub count: u32,
    pub format: TileFormat,
    pixels: &'a [u8],
}

impl<'a> Tileset<'a> {
    pub fn parse(data: &'a [u8]) -> Result<Tileset<'a>, TileError> {
        if data.len() < SET_HEADER_LEN {
            return Err(TileError::Truncated);
        }
        let (tile_w, tile_h, count) = (be16(data, 0), be16(data, 2), be32(data, 4));
        let format = match be16(data, 8) {
            0 => TileFormat::Rgb555,
            1 => TileFormat::Index8,
            _ => return Err(TileError::BadHeader),
        };
        if tile_w == 0 || tile_h == 0 {
            return Err(TileError::BadHeader);
        }
        let per = tile_w as usize * tile_h as usize * if format == TileFormat::Rgb555 { 2 } else { 1 };
        let end = per.checked_mul(count as usize).and_then(|n| n.checked_add(SET_HEADER_LEN)).ok_or(TileError::Truncated)?;
        let pixels = data.get(SET_HEADER_LEN..end).ok_or(TileError::Truncated)?;
        Ok(Tileset { tile_w, tile_h, count, format, pixels })
    }

    /// 1 タイルの画素（RGB555 は 2 byte ずつ、INDEX8 は 1 byte ずつ。行優先）。DMA の source にそのまま使える。
    pub fn tile(&self, n: u32) -> Option<&'a [u8]> {
        if n >= self.count {
            return None;
        }
        let per = self.pixels.len() / self.count as usize;
        self.pixels.get(n as usize * per..(n as usize + 1) * per)
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Tilemap<'a> {
    pub width: u16,
    pub height: u16,
    /// 名前の FNV-1a（`pack::name_id`）。
    pub tileset: u32,
    pub tile_count: u32,
    cells: &'a [u8],
    attrs: &'a [u8],
}

impl<'a> Tilemap<'a> {
    pub fn parse(data: &'a [u8]) -> Result<Tilemap<'a>, TileError> {
        if data.len() < MAP_HEADER_LEN {
            return Err(TileError::Truncated);
        }
        let (width, height, tileset, tile_count) = (be16(data, 0), be16(data, 2), be32(data, 4), be32(data, 8));
        if width == 0 || height == 0 {
            return Err(TileError::BadHeader);
        }
        let n = width as usize * height as usize;
        let cells_end = MAP_HEADER_LEN + n * 2;
        let cells = data.get(MAP_HEADER_LEN..cells_end).ok_or(TileError::Truncated)?;
        let attrs_at = cells_end.div_ceil(4) * 4;
        let attrs = data.get(attrs_at..attrs_at + tile_count as usize).ok_or(TileError::Truncated)?;
        Ok(Tilemap { width, height, tileset, tile_count, cells, attrs })
    }

    pub fn tile_at(&self, x: u16, y: u16) -> Option<u16> {
        if x >= self.width || y >= self.height {
            return None;
        }
        let i = (y as usize * self.width as usize + x as usize) * 2;
        Some(be16(self.cells, i))
    }

    pub fn attr(&self, tile: u16) -> u8 {
        self.attrs.get(tile as usize).copied().unwrap_or(0)
    }

    /// セル `(x, y)` の属性。範囲外は 0。
    pub fn attr_at(&self, x: u16, y: u16) -> u8 {
        self.tile_at(x, y).map_or(0, |t| self.attr(t))
    }

    /// ワールド座標（画素、`Fx`）にあるセルの属性。負や範囲外は 0（壁にしたいなら呼び出し側で扱う）。
    pub fn attr_at_point(&self, x: Fx, y: Fx, tile_w: u16, tile_h: u16) -> u8 {
        if x.0 < 0 || y.0 < 0 || tile_w == 0 || tile_h == 0 {
            return 0;
        }
        let (px, py) = ((x.0 >> 16) as u32, (y.0 >> 16) as u32);
        let (cx, cy) = (px / tile_w as u32, py / tile_h as u32);
        if cx > u16::MAX as u32 || cy > u16::MAX as u32 {
            return 0;
        }
        self.attr_at(cx as u16, cy as u16)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// `src/cge/convert.rs` の `tileset_rgb555_and_index8` と同じ入力のホストの出力。
    const SET: [u8; 32] = [
        0, 2, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, // 2x1 tiles, count 2, RGB555
        0x7F, 0xFF, 0, 0, 0x7C, 0, 0x03, 0xE0,
        0, 0, 0, 0, 0, 0, 0, 0, // padding (ignored)
    ];

    /// `src/cge/tilemap.rs` の `encode_layout` と同じ入力のホストの出力（tileset の ID は 0xAABBCCDD に置換）。
    const MAP: [u8; 28] = [
        0, 3, 0, 1, 0xAA, 0xBB, 0xCC, 0xDD, 0, 0, 0, 3, 0, 0, 0, 0, // 3x1, 3 tiles
        0, 0, 0, 1, 0, 2, 0, 0, // cells 0 1 2
        0, 1, 18, 0, // attrs
    ];

    #[test]
    fn tileset_tiles() {
        let t = Tileset::parse(&SET[..24]).unwrap();
        assert_eq!((t.tile_w, t.tile_h, t.count, t.format), (2, 1, 2, TileFormat::Rgb555));
        assert_eq!(t.tile(0), Some(&[0x7F, 0xFF, 0, 0][..]));
        assert_eq!(t.tile(1), Some(&[0x7C, 0, 0x03, 0xE0][..]));
        assert_eq!(t.tile(2), None);
        assert_eq!(Tileset::parse(&SET[..23]).err(), Some(TileError::Truncated));
        let mut bad = SET;
        bad[9] = 7;
        assert_eq!(Tileset::parse(&bad).err(), Some(TileError::BadHeader));
    }

    #[test]
    fn tilemap_cells_and_attrs() {
        let m = Tilemap::parse(&MAP).unwrap();
        assert_eq!((m.width, m.height, m.tileset, m.tile_count), (3, 1, 0xAABBCCDD, 3));
        assert_eq!((m.tile_at(0, 0), m.tile_at(2, 0), m.tile_at(3, 0), m.tile_at(0, 1)), (Some(0), Some(2), None, None));
        assert_eq!((m.attr(1), m.attr(2), m.attr(9)), (ATTR_SOLID, ATTR_PLATFORM | ATTR_HAZARD, 0));
        assert_eq!(m.attr_at(1, 0), ATTR_SOLID);
        assert_eq!(m.attr_at(5, 5), 0);
        // 16x16 tiles: x = 17.5 -> cell 1
        assert_eq!(m.attr_at_point(Fx(17 * 65536 + 32768), Fx(3 << 16), 16, 16), ATTR_SOLID);
        assert_eq!(m.attr_at_point(Fx(-1), Fx(0), 16, 16), 0);
        assert_eq!(Tilemap::parse(&MAP[..26]).err(), Some(TileError::Truncated));
    }
}
