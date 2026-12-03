//! アセットパック `data.cgp` の読み込み（§11.1）。すべて big-endian。
//! `Pack` はバイト列に対する見方で、実機ではヘッダー＋エントリ表だけを読んで使う（`parse`）。

pub const MAGIC: [u8; 4] = *b"CGP1";
pub const HEADER_LEN: usize = 16;
pub const ENTRY_LEN: usize = 16;

/// エントリの種類（`src/cge/mod.rs` の `kind` と同じ値）。
pub const KIND_PAL: u32 = 1;
pub const KIND_SPR: u32 = 2;
pub const KIND_TILESET: u32 = 3;
pub const KIND_TILEMAP: u32 = 4;
pub const KIND_MODEL: u32 = 5;
pub const KIND_TEX: u32 = 6;
pub const KIND_MUSIC: u32 = 7;
pub const KIND_SFX: u32 = 8;
pub const KIND_SCENE: u32 = 9;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PackError {
    Truncated,
    BadMagic,
    OutOfRange,
    Unaligned,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Entry {
    pub kind: u32,
    pub id: u32,
    pub offset: u32,
    pub size: u32,
}

/// 名前から ID（FNV-1a 32 bit）。
pub const fn name_id(name: &str) -> u32 {
    let b = name.as_bytes();
    let mut h: u32 = 0x811C_9DC5;
    let mut i = 0;
    while i < b.len() {
        h ^= b[i] as u32;
        h = h.wrapping_mul(0x0100_0193);
        i += 1;
    }
    h
}

fn be32(b: &[u8], at: usize) -> Result<u32, PackError> {
    let s = b.get(at..at + 4).ok_or(PackError::Truncated)?;
    Ok(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

pub struct Pack<'a> {
    table: &'a [u8],
    count: u32,
    strings: u32,
}

impl<'a> Pack<'a> {
    /// `head` はファイルの先頭から少なくともエントリ表の末尾まで。
    pub fn parse(head: &'a [u8]) -> Result<Pack<'a>, PackError> {
        if head.len() < HEADER_LEN { return Err(PackError::Truncated); }
        if head[0..4] != MAGIC { return Err(PackError::BadMagic); }
        let count = be32(head, 4)?;
        let strings = be32(head, 8)?;
        let end = (count as usize).checked_mul(ENTRY_LEN).and_then(|n| n.checked_add(HEADER_LEN)).ok_or(PackError::OutOfRange)?;
        let table = head.get(HEADER_LEN..end).ok_or(PackError::Truncated)?;
        Ok(Pack { table, count, strings })
    }

    pub fn len(&self) -> u32 { self.count }
    pub fn is_empty(&self) -> bool { self.count == 0 }
    pub fn strings_offset(&self) -> u32 { self.strings }
    /// ヘッダーとエントリ表を足した大きさ（`parse` に渡す最小の長さ）。
    pub fn table_end(count: u32) -> usize { HEADER_LEN + count as usize * ENTRY_LEN }

    pub fn entry(&self, i: u32) -> Option<Entry> {
        if i >= self.count { return None; }
        let at = i as usize * ENTRY_LEN;
        Some(Entry {
            kind: be32(self.table, at).ok()?,
            id: be32(self.table, at + 4).ok()?,
            offset: be32(self.table, at + 8).ok()?,
            size: be32(self.table, at + 12).ok()?,
        })
    }

    pub fn find(&self, kind: u32, id: u32) -> Option<Entry> {
        (0..self.count).filter_map(|i| self.entry(i)).find(|e| e.kind == kind && e.id == id)
    }

    /// 読み込み済みのパック全体から、エントリのデータを切り出す（ホストとテスト用）。
    pub fn slice<'b>(&self, whole: &'b [u8], e: &Entry) -> Result<&'b [u8], PackError> {
        if e.offset % 4 != 0 { return Err(PackError::Unaligned); }
        let end = (e.offset as usize).checked_add(e.size as usize).ok_or(PackError::OutOfRange)?;
        whole.get(e.offset as usize..end).ok_or(PackError::OutOfRange)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec::Vec;

    fn build(entries: &[(u32, &str, &[u8])]) -> Vec<u8> {
        let n = entries.len();
        let mut data_at = HEADER_LEN + n * ENTRY_LEN;
        let mut out = Vec::new();
        out.extend_from_slice(&MAGIC);
        out.extend_from_slice(&(n as u32).to_be_bytes());
        out.extend_from_slice(&0u32.to_be_bytes());
        out.extend_from_slice(&0u32.to_be_bytes());
        let mut body = Vec::new();
        for (kind, name, d) in entries {
            out.extend_from_slice(&kind.to_be_bytes());
            out.extend_from_slice(&name_id(name).to_be_bytes());
            out.extend_from_slice(&(data_at as u32).to_be_bytes());
            out.extend_from_slice(&(d.len() as u32).to_be_bytes());
            body.extend_from_slice(d);
            while body.len() % 4 != 0 { body.push(0); }
            data_at = HEADER_LEN + n * ENTRY_LEN + body.len();
        }
        out.extend_from_slice(&body);
        out
    }

    #[test]
    fn roundtrip() {
        assert_eq!(name_id(""), 0x811C_9DC5);
        assert_eq!(name_id("a"), 0xE40C_292C);
        let file = build(&[(1, "hero", b"abcde"), (2, "tiles", b"xyz")]);
        let p = Pack::parse(&file).unwrap();
        assert_eq!(p.len(), 2);
        let e = p.find(1, name_id("hero")).unwrap();
        assert_eq!(p.slice(&file, &e).unwrap(), b"abcde");
        let e = p.find(2, name_id("tiles")).unwrap();
        assert_eq!(p.slice(&file, &e).unwrap(), b"xyz");
        assert!(p.find(1, name_id("tiles")).is_none());
    }

    #[test]
    fn rejects_bad_input() {
        assert_eq!(Pack::parse(b"CGP").err(), Some(PackError::Truncated));
        assert_eq!(Pack::parse(&[0u8; 16]).err(), Some(PackError::BadMagic));
        let mut f = build(&[(1, "a", b"1234")]);
        f[4..8].copy_from_slice(&0xFFFF_FFFFu32.to_be_bytes());
        assert!(Pack::parse(&f).is_err());
        let mut f = build(&[(1, "a", b"1234")]);
        let p = Pack::parse(&f).unwrap();
        let mut e = p.entry(0).unwrap();
        e.size = 1000;
        assert_eq!(p.slice(&f, &e).err(), Some(PackError::OutOfRange));
        e.size = 4;
        e.offset = 33;
        assert_eq!(p.slice(&f, &e).err(), Some(PackError::Unaligned));
        f.truncate(20);
        assert_eq!(Pack::parse(&f).err(), Some(PackError::Truncated));
    }
}
