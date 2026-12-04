//! 2D/3D の衝突判定（§7.4）。2D は一様グリッドで粗く絞る。
use crate::{Fx, vec::{Vec2, Vec3}};
use alloc::vec::Vec;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(C)]
pub struct Aabb2 { pub min: Vec2, pub max: Vec2 }

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Circle { pub center: Vec2, pub radius: Fx }

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(C)]
pub struct Aabb3 { pub min: Vec3, pub max: Vec3 }

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Sphere { pub center: Vec3, pub radius: Fx }

impl Aabb2 {
    pub fn overlaps(&self, o: &Aabb2) -> bool {
        self.min.x < o.max.x && o.min.x < self.max.x && self.min.y < o.max.y && o.min.y < self.max.y
    }
}

impl Circle {
    pub fn overlaps(&self, o: &Circle) -> bool {
        let r = (self.radius.0 as i64) + (o.radius.0 as i64);
        (self.center - o.center).len_sq_raw() < r * r
    }
    pub fn overlaps_aabb(&self, b: &Aabb2) -> bool {
        let cx = self.center.x.clamp(b.min.x, b.max.x);
        let cy = self.center.y.clamp(b.min.y, b.max.y);
        let r = self.radius.0 as i64;
        Vec2::new(self.center.x - cx, self.center.y - cy).len_sq_raw() < r * r
    }
}

impl Aabb3 {
    pub fn overlaps(&self, o: &Aabb3) -> bool {
        self.min.x < o.max.x && o.min.x < self.max.x
            && self.min.y < o.max.y && o.min.y < self.max.y
            && self.min.z < o.max.z && o.min.z < self.max.z
    }
}

impl Sphere {
    pub fn overlaps(&self, o: &Sphere) -> bool {
        let r = (self.radius.0 as i64) + (o.radius.0 as i64);
        (self.center - o.center).len_sq_raw() < r * r
    }
}

/// 一様グリッドの粗判定。`build` で作り直し、`pairs` で重なる候補（添字の組、a < b）を返す。
pub struct Grid {
    cell: i32, // ピクセル
    cols: i32,
    rows: i32,
    cells: Vec<Vec<u16>>,
}

impl Grid {
    pub fn new(width: i32, height: i32, cell: i32) -> Grid {
        let cols = (width + cell - 1) / cell;
        let rows = (height + cell - 1) / cell;
        Grid { cell, cols, rows, cells: (0..cols * rows).map(|_| Vec::new()).collect() }
    }

    fn range(&self, lo: Fx, hi: Fx, n: i32) -> (i32, i32) {
        ((lo.floor() / self.cell).clamp(0, n - 1), (hi.floor() / self.cell).clamp(0, n - 1))
    }

    pub fn cell_count(&self) -> usize { self.cells.len() }

    pub fn clear(&mut self) { for c in &mut self.cells { c.clear(); } }

    pub fn insert(&mut self, index: u16, b: &Aabb2) {
        let (x0, x1) = self.range(b.min.x, b.max.x, self.cols);
        let (y0, y1) = self.range(b.min.y, b.max.y, self.rows);
        for y in y0..=y1 {
            for x in x0..=x1 {
                self.cells[(y * self.cols + x) as usize].push(index);
            }
        }
    }

    /// `bounds[i]` の AABB が重なる組を `out` へ。同じ組は 1 回だけ。
    pub fn pairs(&self, bounds: &[Aabb2], out: &mut Vec<(u16, u16)>) {
        let start = out.len();
        for c in &self.cells {
            for (i, &a) in c.iter().enumerate() {
                for &b in &c[i + 1..] {
                    let (a, b) = if a < b { (a, b) } else { (b, a) };
                    if bounds[a as usize].overlaps(&bounds[b as usize]) {
                        out.push((a, b));
                    }
                }
            }
        }
        out[start..].sort_unstable();
        // 重複の除去（複数セルにまたがるペア）
        let mut w = start;
        for r in start..out.len() {
            if w == start || out[r] != out[w - 1] {
                out[w] = out[r];
                w += 1;
            }
        }
        out.truncate(w);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn bx(x: i32, y: i32, w: i32, h: i32) -> Aabb2 {
        Aabb2 { min: Vec2::new(Fx::from_int(x), Fx::from_int(y)), max: Vec2::new(Fx::from_int(x + w), Fx::from_int(y + h)) }
    }

    #[test]
    fn primitives() {
        assert!(bx(0, 0, 10, 10).overlaps(&bx(9, 9, 10, 10)));
        assert!(!bx(0, 0, 10, 10).overlaps(&bx(10, 0, 5, 5))); // 接するだけは重ならない
        let c = Circle { center: Vec2::new(Fx::from_int(15), Fx::from_int(5)), radius: Fx::from_int(6) };
        assert!(c.overlaps_aabb(&bx(0, 0, 10, 10)));
        assert!(!Circle { radius: Fx::from_int(4), ..c }.overlaps_aabb(&bx(0, 0, 10, 10)));
    }

    #[test]
    fn grid_matches_brute_force() {
        let mut s: u32 = 99;
        let mut rnd = |m: u32| { s = s.wrapping_mul(1664525).wrapping_add(1013904223); (s >> 8) % m };
        let bounds: Vec<Aabb2> = (0..256).map(|_| bx(rnd(300) as i32, rnd(220) as i32, 4 + rnd(30) as i32, 4 + rnd(30) as i32)).collect();
        let mut g = Grid::new(320, 240, 32);
        for (i, b) in bounds.iter().enumerate() { g.insert(i as u16, b); }
        let mut got = Vec::new();
        g.pairs(&bounds, &mut got);
        let mut want = Vec::new();
        for a in 0..bounds.len() {
            for b in a + 1..bounds.len() {
                if bounds[a].overlaps(&bounds[b]) { want.push((a as u16, b as u16)); }
            }
        }
        assert_eq!(got, want);
    }
}
