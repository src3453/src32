//! タイルマップ（§8.2、§11.2）。ファイルは YAML、パックの中は `TILEMAP`。
//! 読み込みは `sdk/rust/cge/src/tilemap.rs`。
//!
//! ```yaml
//! tileset: tiles        # TILESET アセットの名前
//! width: 4
//! height: 2
//! rows:                 # 1 行 1 文字列、タイル番号を空白で区切る
//! - "0 0 1 1"
//! - "2 2 2 2"
//! ```
//!
//! `TILEMAP`（big-endian）: ヘッダー 16 byte（幅 `u16`、高さ `u16`、tileset の ID `u32`、タイル数 `u32`、予約 `u32`）、
//! セル `u16` × 幅×高さ（行優先、4 byte 境界へ切り上げ）、タイルの属性 `u8` × タイル数（4 byte 境界へ切り上げ）。
//! 属性はタイルセットの定義（`cge.yaml` の `attrs`）から来る。

use serde::{Deserialize, Serialize};

use super::pack::name_id;

pub const HEADER_LEN: usize = 16;
pub const MAX_SIDE: usize = 1024;

pub const ATTR_SOLID: u8 = 1;
pub const ATTR_PLATFORM: u8 = 2;
pub const ATTR_SLOPE_L: u8 = 4;
pub const ATTR_SLOPE_R: u8 = 8;
pub const ATTR_HAZARD: u8 = 16;

pub fn attr_flag(name: &str) -> Option<u8> {
    Some(match name {
        "solid" => ATTR_SOLID,
        "platform" => ATTR_PLATFORM,
        "slope_l" => ATTR_SLOPE_L,
        "slope_r" => ATTR_SLOPE_R,
        "hazard" => ATTR_HAZARD,
        _ => return None,
    })
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct MapFile {
    pub tileset: String,
    pub width: usize,
    pub height: usize,
    #[serde(default)]
    pub rows: Vec<String>,
}

impl MapFile {
    pub fn new(tileset: &str, width: usize, height: usize) -> MapFile {
        let row = vec!["0"; width].join(" ");
        MapFile { tileset: tileset.into(), width, height, rows: vec![row; height] }
    }

    pub fn from_yaml(text: &str) -> Result<MapFile, String> {
        yaml_serde::from_str(text).map_err(|e| format!("map YAML: {e}"))
    }

    pub fn to_yaml(&self) -> Result<String, String> {
        yaml_serde::to_string(self).map_err(|e| format!("map YAML: {e}"))
    }

    /// 行優先のタイル番号。行数・列数が `width`／`height` と合わなければエラー。
    pub fn cells(&self) -> Result<Vec<u16>, String> {
        if self.width == 0 || self.height == 0 || self.width > MAX_SIDE || self.height > MAX_SIDE {
            return Err(format!("map size {}x{} must be 1..={MAX_SIDE} per side", self.width, self.height));
        }
        if self.rows.len() != self.height {
            return Err(format!("map has {} rows, height is {}", self.rows.len(), self.height));
        }
        let mut out = Vec::with_capacity(self.width * self.height);
        for (y, row) in self.rows.iter().enumerate() {
            let before = out.len();
            for t in row.split_whitespace() {
                out.push(t.parse::<u16>().map_err(|_| format!("row {y}: bad tile number {t:?}"))?);
            }
            if out.len() - before != self.width {
                return Err(format!("row {y} has {} tiles, width is {}", out.len() - before, self.width));
            }
        }
        Ok(out)
    }

    pub fn set_cells(&mut self, cells: &[u16]) {
        self.rows = cells.chunks(self.width.max(1)).map(|r| r.iter().map(u16::to_string).collect::<Vec<_>>().join(" ")).collect();
    }
}

/// `attrs[i]` はタイル `i` の属性（`tile_count` 個）。
pub fn encode(map: &MapFile, tile_count: usize, attrs: &[u8]) -> Result<Vec<u8>, String> {
    let cells = map.cells()?;
    if let Some(bad) = cells.iter().find(|&&c| c as usize >= tile_count) {
        return Err(format!("tile {bad} is out of range: tileset {:?} has {tile_count} tiles", map.tileset));
    }
    let mut out = Vec::new();
    out.extend_from_slice(&(map.width as u16).to_be_bytes());
    out.extend_from_slice(&(map.height as u16).to_be_bytes());
    out.extend_from_slice(&name_id(&map.tileset).to_be_bytes());
    out.extend_from_slice(&(tile_count as u32).to_be_bytes());
    out.extend_from_slice(&0u32.to_be_bytes());
    for c in cells {
        out.extend_from_slice(&c.to_be_bytes());
    }
    while out.len() % 4 != 0 {
        out.push(0);
    }
    for i in 0..tile_count {
        out.push(attrs.get(i).copied().unwrap_or(0));
    }
    while out.len() % 4 != 0 {
        out.push(0);
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rows_parse_and_round_trip() {
        let m = MapFile::from_yaml("tileset: t\nwidth: 3\nheight: 2\nrows:\n- '0 1 2'\n- '2 1 0'\n").unwrap();
        assert_eq!(m.cells().unwrap(), vec![0, 1, 2, 2, 1, 0]);
        let mut n = MapFile::new("t", 3, 2);
        n.set_cells(&[0, 1, 2, 2, 1, 0]);
        assert_eq!(n, m);
        assert_eq!(MapFile::from_yaml(&m.to_yaml().unwrap()).unwrap(), m);
    }

    #[test]
    fn shape_errors() {
        let bad = |w, h, rows: &[&str]| MapFile { tileset: "t".into(), width: w, height: h, rows: rows.iter().map(|s| s.to_string()).collect() }.cells();
        assert!(bad(2, 1, &["0"]).unwrap_err().contains("row 0 has 1"));
        assert!(bad(1, 2, &["0"]).unwrap_err().contains("1 rows"));
        assert!(bad(1, 1, &["x"]).unwrap_err().contains("bad tile"));
        assert!(bad(0, 1, &[""]).is_err());
        assert!(bad(1, 1, &["70000"]).is_err());
    }

    #[test]
    fn encode_layout() {
        let m = MapFile::from_yaml("tileset: t\nwidth: 3\nheight: 1\nrows:\n- '0 1 2'\n").unwrap();
        let b = encode(&m, 3, &[0, ATTR_SOLID, ATTR_PLATFORM | ATTR_HAZARD]).unwrap();
        assert_eq!(&b[0..4], &[0, 3, 0, 1]);
        assert_eq!(u32::from_be_bytes(b[4..8].try_into().unwrap()), name_id("t"));
        assert_eq!(&b[8..12], &[0, 0, 0, 3]);
        assert_eq!(&b[16..24], &[0, 0, 0, 1, 0, 2, 0, 0]); // 3 cells + pad
        assert_eq!(&b[24..28], &[0, 1, 18, 0]); // 3 attrs + pad
        assert_eq!(b.len(), 28);
        assert!(encode(&m, 2, &[]).unwrap_err().contains("out of range"));
    }

    #[test]
    fn attr_names() {
        assert_eq!(attr_flag("solid"), Some(1));
        assert_eq!(attr_flag("lava"), None);
    }
}
