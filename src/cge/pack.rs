//! パック `data.cgp` の書き出し（§11.1）。読み込みは `sdk/rust/cge/src/pack.rs`。

use std::collections::HashMap;

pub const MAGIC: [u8; 4] = *b"CGP1";
pub const HEADER_LEN: usize = 16;
pub const ENTRY_LEN: usize = 16;

/// 名前から ID（FNV-1a 32 bit）。`cge::pack::name_id` と同じ。
pub fn name_id(name: &str) -> u32 {
    let mut h: u32 = 0x811C_9DC5;
    for b in name.bytes() {
        h ^= u32::from(b);
        h = h.wrapping_mul(0x0100_0193);
    }
    h
}

#[derive(Default)]
pub struct PackBuilder {
    entries: Vec<(u32, String, Vec<u8>)>,
    ids: HashMap<(u32, u32), usize>,
}

impl PackBuilder {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn contains(&self, kind: u32, name: &str) -> bool {
        self.ids.get(&(kind, name_id(name))).is_some_and(|&i| self.entries[i].1 == name)
    }

    /// 同じ種類で同じ名前、または名前が違うのに ID が衝突するものはエラー。
    pub fn add(&mut self, kind: u32, name: &str, data: Vec<u8>) -> Result<(), String> {
        if name.is_empty() || name.bytes().any(|b| b == 0) {
            return Err(format!("invalid asset name {name:?}"));
        }
        let id = name_id(name);
        if let Some(&at) = self.ids.get(&(kind, id)) {
            let other = &self.entries[at].1;
            return Err(if other == name {
                format!("duplicate asset {name:?} (kind {kind})")
            } else {
                format!("asset id collision (kind {kind}): {name:?} and {other:?}")
            });
        }
        self.ids.insert((kind, id), self.entries.len());
        self.entries.push((kind, name.to_string(), data));
        Ok(())
    }

    /// ヘッダー、エントリ表、データ（4 byte 境界）、文字列表（NUL 終端、エントリ順）の順に並べる。
    pub fn build(&self) -> Vec<u8> {
        let n = self.entries.len();
        let mut offsets = Vec::with_capacity(n);
        let mut at = HEADER_LEN + n * ENTRY_LEN;
        for (_, _, d) in &self.entries {
            offsets.push(at as u32);
            at += d.len().div_ceil(4) * 4;
        }
        let strings_at = at as u32;
        let mut out = Vec::with_capacity(at);
        out.extend_from_slice(&MAGIC);
        out.extend_from_slice(&(n as u32).to_be_bytes());
        out.extend_from_slice(&strings_at.to_be_bytes());
        out.extend_from_slice(&0u32.to_be_bytes());
        for (i, (kind, name, d)) in self.entries.iter().enumerate() {
            out.extend_from_slice(&kind.to_be_bytes());
            out.extend_from_slice(&name_id(name).to_be_bytes());
            out.extend_from_slice(&offsets[i].to_be_bytes());
            out.extend_from_slice(&(d.len() as u32).to_be_bytes());
        }
        for (_, _, d) in &self.entries {
            out.extend_from_slice(d);
            while out.len() % 4 != 0 {
                out.push(0);
            }
        }
        for (_, name, _) in &self.entries {
            out.extend_from_slice(name.as_bytes());
            out.push(0);
        }
        out
    }
}

/// 読み込み側（テストとエディタの確認用）。全体をメモリに持つ。
pub struct PackView<'a> {
    whole: &'a [u8],
}

impl<'a> PackView<'a> {
    pub fn parse(whole: &'a [u8]) -> Result<Self, String> {
        if whole.len() < HEADER_LEN || whole[0..4] != MAGIC {
            return Err("not a CGP1 pack".into());
        }
        let v = PackView { whole };
        let end = HEADER_LEN + v.count() * ENTRY_LEN;
        if whole.len() < end {
            return Err("truncated pack table".into());
        }
        Ok(v)
    }

    fn be32(&self, at: usize) -> u32 {
        u32::from_be_bytes(self.whole[at..at + 4].try_into().unwrap())
    }

    pub fn count(&self) -> usize {
        self.be32(4) as usize
    }

    /// `(kind, name, data)`。名前は文字列表から引く。
    pub fn entries(&self) -> Result<Vec<(u32, String, &'a [u8])>, String> {
        let mut names = Vec::new();
        let mut s = self.be32(8) as usize;
        for _ in 0..self.count() {
            let rest = self.whole.get(s..).ok_or("bad string table")?;
            let len = rest.iter().position(|&b| b == 0).ok_or("unterminated name")?;
            names.push(String::from_utf8_lossy(&rest[..len]).into_owned());
            s += len + 1;
        }
        let mut out = Vec::new();
        for (i, name) in names.into_iter().enumerate() {
            let e = HEADER_LEN + i * ENTRY_LEN;
            let (kind, off, size) = (self.be32(e), self.be32(e + 8) as usize, self.be32(e + 12) as usize);
            let d = self.whole.get(off..off + size).ok_or("entry out of range")?;
            out.push((kind, name, d));
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn name_id_is_fnv1a() {
        assert_eq!(name_id(""), 0x811C_9DC5);
        assert_eq!(name_id("a"), 0xE40C_292C);
        assert_eq!(name_id("foobar"), 0xBF9C_F968);
    }

    #[test]
    fn round_trip_and_alignment() {
        let mut b = PackBuilder::new();
        b.add(1, "pal", vec![1, 2, 3]).unwrap();
        b.add(2, "ship", vec![9; 8]).unwrap();
        let bytes = b.build();
        assert_eq!(&bytes[0..4], b"CGP1");
        let v = PackView::parse(&bytes).unwrap();
        let e = v.entries().unwrap();
        assert_eq!(e.len(), 2);
        assert_eq!((e[0].0, e[0].1.as_str(), e[0].2), (1, "pal", &[1u8, 2, 3][..]));
        assert_eq!(e[1].2, &[9u8; 8][..]);
        // data offsets are 4-byte aligned
        assert_eq!(u32::from_be_bytes(bytes[16 + 8..16 + 12].try_into().unwrap()) % 4, 0);
        assert_eq!(u32::from_be_bytes(bytes[32 + 8..32 + 12].try_into().unwrap()) % 4, 0);
    }

    #[test]
    fn duplicate_is_an_error_but_same_name_other_kind_is_fine() {
        let mut b = PackBuilder::new();
        b.add(2, "x", vec![]).unwrap();
        assert!(b.add(2, "x", vec![]).unwrap_err().contains("duplicate"));
        b.add(5, "x", vec![]).unwrap();
        assert!(b.add(1, "", vec![]).is_err());
    }
}
