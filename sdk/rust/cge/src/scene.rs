//! パックの `SCENE` エントリの読み込み（doc/spec_CGE.md §11.2、書き出しは `src/cge/scene.rs`）。
//! big-endian。ヘッダー 8 byte（capacity、count）の後に 40 byte のレコード × count。
use crate::Fx;

pub const HEADER_LEN: usize = 8;
pub const RECORD_LEN: usize = 40;

pub const ENTITY_NONE: u32 = 0;
pub const ENTITY_SPRITE: u32 = 1;
pub const ENTITY_MODEL: u32 = 2;

pub const FLAG_FLIP_H: u16 = 1;
pub const FLAG_FLIP_V: u16 = 2;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum SceneError {
    Truncated,
    /// count が capacity を超える、または capacity が 0／65535 超。
    BadHeader,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Record {
    pub kind: u32,
    /// 名前の FNV-1a（`pack::name_id`）。
    pub asset: u32,
    pub tag: u32,
    pub position: [Fx; 3],
    /// 65536 = 360°。
    pub rotation: [u16; 3],
    pub flags: u16,
    pub scale: Fx,
    /// 8 色単位の base（0、8、…、56）。
    pub palette: u8,
    pub priority: u8,
    pub frame: u16,
}

fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

fn be16(b: &[u8]) -> u16 {
    u16::from_be_bytes([b[0], b[1]])
}

#[derive(Clone, Copy, Debug)]
pub struct Scene<'a> {
    pub capacity: u16,
    /// 背景にするタイルマップの ID（レコードの後ろの任意の 4 byte）。
    pub map: Option<u32>,
    records: &'a [u8],
    count: usize,
}

impl<'a> Scene<'a> {
    pub fn parse(data: &'a [u8]) -> Result<Scene<'a>, SceneError> {
        if data.len() < HEADER_LEN {
            return Err(SceneError::Truncated);
        }
        let (capacity, count) = (be32(data), be32(&data[4..]) as usize);
        if capacity == 0 || capacity > 0xFFFF || count > capacity as usize {
            return Err(SceneError::BadHeader);
        }
        let end = count.checked_mul(RECORD_LEN).and_then(|n| n.checked_add(HEADER_LEN)).ok_or(SceneError::Truncated)?;
        let records = data.get(HEADER_LEN..end).ok_or(SceneError::Truncated)?;
        let map = data.get(end..end + 4).map(be32);
        Ok(Scene { capacity: capacity as u16, map, records, count })
    }

    pub fn len(&self) -> usize {
        self.count
    }

    pub fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn record(&self, i: usize) -> Option<Record> {
        let r = self.records.get(i * RECORD_LEN..(i + 1) * RECORD_LEN)?;
        Some(Record {
            kind: be32(r),
            asset: be32(&r[4..]),
            tag: be32(&r[8..]),
            position: [Fx(be32(&r[12..]) as i32), Fx(be32(&r[16..]) as i32), Fx(be32(&r[20..]) as i32)],
            rotation: [be16(&r[24..]), be16(&r[26..]), be16(&r[28..])],
            flags: be16(&r[30..]),
            scale: Fx(be32(&r[32..]) as i32),
            palette: r[36],
            priority: r[37],
            frame: be16(&r[38..]),
        })
    }

    pub fn iter(&self) -> impl Iterator<Item = Record> + '_ {
        (0..self.count).filter_map(move |i| self.record(i))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::pack::name_id;

    /// `src/cge/scene.rs` の `record_layout` テストと同じ入力をホストが書いたバイト列（golden）。
    /// ホスト側の書式を変えたら両方を更新する。
    const GOLDEN: [u8; 48] = [
        0, 0, 0, 16, 0, 0, 0, 1, // capacity 16, count 1
        0, 0, 0, 1, // sprite
        0x00, 0x00, 0x00, 0x00, // asset id (patched below)
        0, 0, 0, 7, // tag
        0x00, 0x01, 0x80, 0x00, // x = 1.5
        0xFF, 0xFE, 0x00, 0x00, // y = -2.0
        0, 0, 0, 0, // z = 0
        0x40, 0x00, 0xC0, 0x00, 0, 0, // rot 90°, -90°, 0°
        0, 1, // flip_h
        0x00, 0x02, 0x00, 0x00, // scale 2.0
        24, 9, 0, 4, // palette base 24, priority 9, frame 4
    ];

    #[test]
    fn parses_golden_record() {
        let mut g = GOLDEN;
        g[12..16].copy_from_slice(&name_id("ship").to_be_bytes());
        let s = Scene::parse(&g).unwrap();
        assert_eq!((s.capacity, s.len(), s.map), (16, 1, None));
        let mut with_map = [0u8; 52];
        with_map[..48].copy_from_slice(&g);
        with_map[48..].copy_from_slice(&name_id("level1").to_be_bytes());
        assert_eq!(Scene::parse(&with_map).unwrap().map, Some(name_id("level1")));
        let r = s.record(0).unwrap();
        assert_eq!((r.kind, r.asset, r.tag), (ENTITY_SPRITE, name_id("ship"), 7));
        assert_eq!(r.position, [Fx(0x18000), Fx(-0x20000), Fx(0)]);
        assert_eq!(r.rotation, [0x4000, 0xC000, 0]);
        assert_eq!(r.flags, FLAG_FLIP_H);
        assert_eq!(r.scale, Fx::from_int(2));
        assert_eq!((r.palette, r.priority, r.frame), (24, 9, 4));
        assert!(s.record(1).is_none());
        assert_eq!(s.iter().count(), 1);
    }

    #[test]
    fn rejects_bad_input() {
        assert_eq!(Scene::parse(&GOLDEN[..7]).err(), Some(SceneError::Truncated));
        assert_eq!(Scene::parse(&GOLDEN[..47]).err(), Some(SceneError::Truncated));
        let mut g = GOLDEN;
        g[7] = 17; // count > capacity
        assert_eq!(Scene::parse(&g).err(), Some(SceneError::BadHeader));
        let mut z = GOLDEN;
        z[3] = 0;
        assert_eq!(Scene::parse(&z).err(), Some(SceneError::BadHeader));
    }
}
