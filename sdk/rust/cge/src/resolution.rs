//! 画面の解像度（doc/spec_CGE.md §2.1）。SGC・VPU の `RESOLUTION` に対応する。

#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub enum Resolution {
    /// 320×240（既定）。
    #[default]
    Low,
    /// 640×480。
    High,
}

impl Resolution {
    pub const fn width(self) -> i32 { match self { Resolution::Low => 320, Resolution::High => 640 } }
    pub const fn height(self) -> i32 { match self { Resolution::Low => 240, Resolution::High => 480 } }
    /// SGC／VPU の `RESOLUTION` レジスタ値。
    pub const fn register(self) -> u32 { match self { Resolution::Low => 0, Resolution::High => 1 } }
    /// 背景（GP0 ビットマップ）は常に 320×240。
    pub const fn bitmap_size() -> (i32, i32) { (320, 240) }
    /// VPU のカラー（RGBA8888）またはZ（binary32）ターゲットの大きさ（byte）。
    pub const fn vpu_target_bytes(self) -> u32 { (self.width() * self.height() * 4) as u32 }
    /// VPU カラーターゲットの VRAM オフセット（spec §10.1）。Z はその後ろ。
    pub const fn vpu_color_offset(self) -> u32 { match self { Resolution::Low => 0x30_0000, Resolution::High => 0x13_0000 } }
    pub const fn vpu_z_offset(self) -> u32 { match self { Resolution::Low => 0x34_B000, Resolution::High => 0x25_C000 } }
    /// 衝突判定の一様グリッドを解像度に合わせて作る。
    pub fn grid(self, cell: i32) -> crate::collide::Grid { crate::collide::Grid::new(self.width(), self.height(), cell) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vpu_targets_fit_vram_without_overlap() {
        const VRAM: u32 = 0x40_0000;
        for r in [Resolution::Low, Resolution::High] {
            let (c, z, n) = (r.vpu_color_offset(), r.vpu_z_offset(), r.vpu_target_bytes());
            assert!(c + n <= z, "{r:?}: color overlaps Z");
            assert!(z + n <= VRAM, "{r:?}: Z outside VRAM");
            assert!(c >= 0x12_6000, "{r:?}: overlaps the RGB555 bitmap");
        }
        assert_eq!(Resolution::High.vpu_target_bytes(), 1_228_800);
        assert_eq!(Resolution::default().register(), 0);
        let g = Resolution::High.grid(32);
        assert_eq!(g.cell_count(), 20 * 15);
    }
}
