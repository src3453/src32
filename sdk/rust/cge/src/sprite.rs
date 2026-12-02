//! スプライト（doc/spec_CGE.md §8.3、§12.3）。SGC の SAT のエントリと、RAM 上の影。
//! ハードウェアに触らない。変わったエントリだけを、まとめた区間で書き出す。
use alloc::vec::Vec;

pub const MAX_SPRITES: usize = 256;
pub const ENTRY_BYTES: usize = 16;
pub const FLAG_ENABLE: u8 = 1;
pub const FLAG_FLIP_H: u8 = 2;
pub const FLAG_FLIP_V: u8 = 4;
/// 区間を作るとき、この数までの未変更エントリは挟んでまとめる。呼び出し 1 回の費用が 16 byte の転送より重いため。
const MERGE_GAP: usize = 2;

/// SAT のエントリ 1 つ（`doc/spec_SGC.md` §4）。`pattern` はパターン領域の先頭からのオフセット（§12.3）。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Sprite {
    pub x: i16,
    pub y: i16,
    pub width: u8,
    pub height: u8,
    pub pattern: u32,
    pub palette: u8,
    pub priority: u8,
    pub scale_x: u8,
    pub scale_y: u8,
    pub flags: u8,
}

impl Sprite {
    /// 無効なエントリ（scale 0、enable なし）。
    pub const DISABLED: Sprite = Sprite {
        x: 0,
        y: 0,
        width: 0,
        height: 0,
        pattern: 0,
        palette: 0,
        priority: 0,
        scale_x: 0,
        scale_y: 0,
        flags: 0,
    };

    pub const fn new(x: i16, y: i16, width: u8, height: u8, pattern: u32) -> Sprite {
        Sprite { x, y, width, height, pattern, palette: 0, priority: 0, scale_x: 1, scale_y: 1, flags: FLAG_ENABLE }
    }

    /// パターンの大きさ（byte）。全画素を行の区切りなしに連続して詰める（`ceil(w*h/2)`）。
    pub const fn pattern_bytes(&self) -> u32 {
        (self.width as u32 * self.height as u32 + 1) / 2
    }

    pub fn encode(&self) -> [u8; ENTRY_BYTES] {
        let mut e = [0u8; ENTRY_BYTES];
        e[0..2].copy_from_slice(&self.x.to_be_bytes());
        e[2..4].copy_from_slice(&self.y.to_be_bytes());
        e[4] = self.width;
        e[5] = self.height;
        e[6..10].copy_from_slice(&self.pattern.to_be_bytes());
        e[10] = self.palette & 0x3F;
        e[11] = self.priority;
        e[12] = self.scale_x;
        e[13] = self.scale_y;
        e[14] = self.flags;
        e
    }

    pub fn decode(e: &[u8; ENTRY_BYTES]) -> Sprite {
        Sprite {
            x: i16::from_be_bytes([e[0], e[1]]),
            y: i16::from_be_bytes([e[2], e[3]]),
            width: e[4],
            height: e[5],
            pattern: u32::from_be_bytes([e[6], e[7], e[8], e[9]]),
            palette: e[10],
            priority: e[11],
            scale_x: e[12],
            scale_y: e[13],
            flags: e[14],
        }
    }
}

/// Y 座標から決める優先度（下にあるものを手前に）。0〜479 を 0〜255 へ縮める。
pub fn priority_from_y(y: i32) -> u8 {
    (y.clamp(0, 479) as u32 * 255 / 479) as u8
}

/// インデックス（1 byte に 1 画素、下位 4 bit）を 4bpp に詰める。左の画素が上位 nibble。奇数個なら最後の下位 nibble は 0。
pub fn pack_4bpp(indices: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(indices.len().div_ceil(2));
    for pair in indices.chunks(2) {
        let hi = pair[0] & 0xF;
        let lo = pair.get(1).map_or(0, |v| v & 0xF);
        out.push(hi << 4 | lo);
    }
    out
}

/// SAT の影。`set` が変わりを記録し、`flush` が変わった区間だけを書き出す。
pub struct SpriteTable {
    entries: Vec<Sprite>,
    dirty: Vec<bool>,
}

impl SpriteTable {
    /// `count` は 1〜256。すべて無効で、すべて未送信（最初の `flush` で全部書く）。
    pub fn new(count: usize) -> SpriteTable {
        let count = count.clamp(1, MAX_SPRITES);
        SpriteTable { entries: alloc::vec![Sprite::DISABLED; count], dirty: alloc::vec![true; count] }
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn get(&self, i: usize) -> Option<&Sprite> {
        self.entries.get(i)
    }

    /// 範囲外は false。同じ値なら何もしない。
    pub fn set(&mut self, i: usize, sprite: Sprite) -> bool {
        match self.entries.get_mut(i) {
            None => false,
            Some(slot) => {
                if *slot != sprite {
                    *slot = sprite;
                    self.dirty[i] = true;
                }
                true
            }
        }
    }

    pub fn disable(&mut self, i: usize) -> bool {
        self.set(i, Sprite::DISABLED)
    }

    pub fn dirty_count(&self) -> usize {
        self.dirty.iter().filter(|d| **d).count()
    }

    /// 変わったエントリを、近いもの同士まとめた区間で `write(先頭, バイト列)` へ渡す。
    /// 失敗したらそこで止まり、書けていない区間は変更ありのまま残る。
    pub fn flush<E>(&mut self, mut write: impl FnMut(usize, &[u8]) -> Result<(), E>) -> Result<(), E> {
        let n = self.entries.len();
        let mut buf: Vec<u8> = Vec::new();
        let mut i = 0;
        while i < n {
            if !self.dirty[i] {
                i += 1;
                continue;
            }
            let first = i;
            let mut last = i;
            let mut j = i + 1;
            while j < n && j <= last + 1 + MERGE_GAP {
                if self.dirty[j] {
                    last = j;
                }
                j += 1;
            }
            buf.clear();
            for k in first..=last {
                buf.extend_from_slice(&self.entries[k].encode());
            }
            write(first, &buf)?;
            for k in first..=last {
                self.dirty[k] = false;
            }
            i = last + 1;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn entry_round_trips_and_is_big_endian() {
        let s = Sprite { x: -3, y: 300, width: 16, height: 8, pattern: 0x1234, palette: 0x45, priority: 9, scale_x: 2, scale_y: 3, flags: 3 };
        let e = s.encode();
        assert_eq!(&e[..], &[0xFF, 0xFD, 0x01, 0x2C, 16, 8, 0, 0, 0x12, 0x34, 0x05, 9, 2, 3, 3, 0]);
        assert_eq!(Sprite::decode(&e), Sprite { palette: 5, ..s });
        assert_eq!(Sprite::DISABLED.encode(), [0; 16]);
    }

    #[test]
    fn pattern_size_is_continuous_packing() {
        assert_eq!(Sprite::new(0, 0, 8, 8, 0).pattern_bytes(), 32);
        assert_eq!(Sprite::new(0, 0, 3, 3, 0).pattern_bytes(), 5);
        assert_eq!(Sprite::new(0, 0, 1, 1, 0).pattern_bytes(), 1);
    }

    #[test]
    fn packing_puts_the_left_pixel_in_the_high_nibble() {
        assert_eq!(pack_4bpp(&[1, 2, 3]), alloc::vec![0x12, 0x30]);
        assert_eq!(pack_4bpp(&[0x1F, 0]), alloc::vec![0xF0]);
        assert!(pack_4bpp(&[]).is_empty());
    }

    #[test]
    fn priority_follows_y() {
        assert_eq!(priority_from_y(-5), 0);
        assert!(priority_from_y(100) < priority_from_y(200));
        assert_eq!(priority_from_y(10_000), priority_from_y(479));
        assert_eq!(priority_from_y(479), 255);
    }

    fn collect(t: &mut SpriteTable) -> Vec<(usize, usize)> {
        let mut runs = Vec::new();
        t.flush::<()>(|first, bytes| {
            runs.push((first, bytes.len() / ENTRY_BYTES));
            Ok(())
        })
        .unwrap();
        runs
    }

    #[test]
    fn first_flush_writes_everything_then_only_changes() {
        let mut t = SpriteTable::new(8);
        assert_eq!(collect(&mut t), alloc::vec![(0, 8)]);
        assert_eq!(collect(&mut t), alloc::vec![]);
        assert!(t.set(1, Sprite::new(1, 2, 8, 8, 0)));
        assert!(t.set(7, Sprite::new(1, 2, 8, 8, 0)));
        // 間が 5 個なので別々の区間になる。
        assert_eq!(collect(&mut t), alloc::vec![(1, 1), (7, 1)]);
        // 同じ値は変更にならない。
        assert!(t.set(1, Sprite::new(1, 2, 8, 8, 0)));
        assert_eq!(t.dirty_count(), 0);
        assert!(!t.set(8, Sprite::DISABLED));
    }

    #[test]
    fn nearby_changes_share_one_run() {
        let mut t = SpriteTable::new(16);
        collect(&mut t);
        t.set(2, Sprite::new(1, 1, 8, 8, 0));
        t.set(5, Sprite::new(2, 2, 8, 8, 0)); // 間が 2 個: まとめる
        assert_eq!(collect(&mut t), alloc::vec![(2, 4)]);
        t.set(2, Sprite::new(3, 3, 8, 8, 0));
        t.set(6, Sprite::new(3, 3, 8, 8, 0)); // 間が 3 個: 分ける
        assert_eq!(collect(&mut t), alloc::vec![(2, 1), (6, 1)]);
    }

    #[test]
    fn failed_write_keeps_the_run_dirty() {
        let mut t = SpriteTable::new(8);
        collect(&mut t);
        t.set(0, Sprite::new(1, 1, 8, 8, 0));
        t.set(7, Sprite::new(1, 1, 8, 8, 0));
        let r = t.flush(|first, _| if first == 0 { Ok(()) } else { Err(first) });
        assert_eq!(r, Err(7));
        assert_eq!(t.dirty_count(), 1); // 0 は書けた。7 は残る
        assert_eq!(collect(&mut t), alloc::vec![(7, 1)]);
    }

    #[test]
    fn count_is_clamped() {
        assert_eq!(SpriteTable::new(0).len(), 1);
        assert_eq!(SpriteTable::new(1000).len(), 256);
    }
}
