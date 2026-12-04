//! シーンから作る実行時の状態と、描画に渡す値の組み立て（doc/spec_CGE.md §7、§13）。
//! ハードウェアに触らない。デバイスへの転送はプラットフォーム層（`cge-fnd::player`）が行う。
use alloc::vec::Vec;

use crate::scene::{ENTITY_NONE, FLAG_FLIP_H, FLAG_FLIP_V, Scene};
use crate::sprite::{self, Sprite};
use crate::tilemap::{TileFormat, Tilemap, Tileset};
use crate::{Fx, camera::Camera, mat::Mat4, trig, vec::Vec3};

pub const SCREEN_W: i32 = 320;
pub const SCREEN_H: i32 = 240;

/// 3D の 1 単位は画面の 16 画素（z = 0 の面）。エディタの 2D 表示と同じ位置にモデルが出る。
pub const PIXELS_PER_UNIT: i32 = 16;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Actor {
    /// `scene::ENTITY_*`
    pub kind: u32,
    pub asset: u32,
    pub tag: u32,
    pub position: [Fx; 3],
    pub rotation: [u16; 3],
    pub flags: u16,
    pub scale: Fx,
    pub palette: u8,
    pub priority: u8,
    pub frame: u16,
    pub visible: bool,
}

/// ゲームのロジックが読み書きする状態。
pub struct World {
    pub actors: Vec<Actor>,
    /// 画面の左上のワールド座標（画素）。
    pub camera: [Fx; 2],
}

impl World {
    pub fn from_scene(scene: &Scene<'_>) -> World {
        let mut actors = Vec::with_capacity(scene.len());
        for r in scene.iter() {
            actors.push(Actor {
                kind: r.kind,
                asset: r.asset,
                tag: r.tag,
                position: r.position,
                rotation: r.rotation,
                flags: r.flags,
                scale: r.scale,
                palette: r.palette,
                priority: r.priority,
                frame: r.frame,
                visible: r.kind != ENTITY_NONE,
            });
        }
        World { actors, camera: [Fx::ZERO; 2] }
    }

    pub fn tagged(&mut self, tag: u32) -> impl Iterator<Item = &mut Actor> {
        self.actors.iter_mut().filter(move |a| a.tag == tag)
    }
}

/// `SPR` の読み取り。フレームは 4 byte 境界に並ぶ 4bpp のパターン。
#[derive(Clone, Copy, Debug)]
pub struct SpriteSheet<'a> {
    pub width: u8,
    pub height: u8,
    pub frames: u16,
    pub patterns: &'a [u8],
}

impl<'a> SpriteSheet<'a> {
    pub fn parse(data: &'a [u8]) -> Option<SpriteSheet<'a>> {
        let be16 = |at: usize| Some(u16::from_be_bytes([*data.get(at)?, *data.get(at + 1)?]));
        let (w, h, frames) = (be16(0)?, be16(2)?, be16(4)?);
        if !(1..=255).contains(&w) || !(1..=255).contains(&h) || frames == 0 {
            return None;
        }
        let stride = Self::stride_of(w as u8, h as u8);
        let patterns = data.get(16..16 + stride * frames as usize)?;
        Some(SpriteSheet { width: w as u8, height: h as u8, frames, patterns })
    }

    fn stride_of(w: u8, h: u8) -> usize {
        (w as usize * h as usize).div_ceil(2).div_ceil(4) * 4
    }

    /// 1 フレームのパターンの byte 数。
    pub fn stride(&self) -> usize {
        Self::stride_of(self.width, self.height)
    }

    /// `actor` をこのシートで描く SAT エントリ。`base` はシートを置いたパターン領域のオフセット。
    /// フレーム番号は枚数で wrap し、拡大は整数 1〜4 倍に丸める。
    pub fn sprite(&self, actor: &Actor, camera: [Fx; 2], base: u32) -> Sprite {
        if !actor.visible {
            return Sprite::DISABLED;
        }
        let x = (actor.position[0] - camera[0]).to_pixel();
        let y = (actor.position[1] - camera[1]).to_pixel();
        let frame = (actor.frame % self.frames) as u32;
        let mut s = Sprite::new(
            x.clamp(-32768, 32767) as i16,
            y.clamp(-32768, 32767) as i16,
            self.width,
            self.height,
            base + frame * self.stride() as u32,
        );
        let scale = actor.scale.to_pixel().clamp(1, 4) as u8;
        (s.scale_x, s.scale_y) = (scale, scale);
        s.palette = actor.palette;
        s.priority = actor.priority;
        if actor.flags & FLAG_FLIP_H != 0 {
            s.flags |= sprite::FLAG_FLIP_H;
        }
        if actor.flags & FLAG_FLIP_V != 0 {
            s.flags |= sprite::FLAG_FLIP_V;
        }
        s
    }
}

/// `MODEL`: 境界球（binary32 × 4）、三角形数、三角形（`MODEL_UPLOAD` の形式のまま、1 つ 28 語）。
#[derive(Clone, Copy, Debug)]
pub struct Model<'a> {
    pub triangles: u32,
    records: &'a [u8],
}

pub const TRIANGLE_BYTES: usize = 28 * 4;

impl<'a> Model<'a> {
    pub fn parse(data: &'a [u8]) -> Option<Model<'a>> {
        let n = u32::from_be_bytes(data.get(16..20)?.try_into().ok()?);
        let len = (n as usize).checked_mul(TRIANGLE_BYTES)?;
        let records = data.get(20..20usize.checked_add(len)?)?;
        Some(Model { triangles: n, records })
    }

    /// 三角形が使う texture 番号。
    pub fn texture_ids(&self) -> impl Iterator<Item = u32> + '_ {
        self.records.chunks_exact(TRIANGLE_BYTES).map(|t| u32::from_be_bytes([t[0], t[1], t[2], t[3]]))
    }

    /// `MODEL_UPLOAD` のコマンド語を足す。
    pub fn upload(&self, id: u32, out: &mut Vec<u32>) {
        out.push((crate::vpu::OP_MODEL_UPLOAD << 24) | (2 + self.records.len() / 4) as u32);
        out.push(id);
        out.push(self.triangles);
        out.extend(self.records.chunks_exact(4).map(|w| u32::from_be_bytes([w[0], w[1], w[2], w[3]])));
    }
}

/// モデルの MODEL 行列（平行移動 × Y × X × Z × 拡大）。画素座標は画面の中央を原点にした 3D の単位へ直す。
pub fn model_matrix(actor: &Actor, camera: [Fx; 2]) -> Mat4 {
    let unit = Fx::ratio(1, PIXELS_PER_UNIT);
    let position = Vec3::new(
        (actor.position[0] - camera[0] - Fx::from_int(SCREEN_W / 2)) * unit,
        (Fx::from_int(SCREEN_H / 2) - (actor.position[1] - camera[1])) * unit,
        actor.position[2],
    );
    Mat4::translation(position)
        .mul(&Mat4::rotation_y(actor.rotation[1]))
        .mul(&Mat4::rotation_x(actor.rotation[0]))
        .mul(&Mat4::rotation_z(actor.rotation[2]))
        .mul(&Mat4::scaling(actor.scale))
}

/// z = 0 の面で画面全体がちょうど入る固定カメラ（縦の画角 60 度、-z を向く）。
pub fn scene_camera() -> Camera {
    const FOV: trig::Angle = (60u32 * 65536 / 360) as u16;
    // 画面の高さの半分（単位）/ tan(30°) = 7.5 * 1.7320508
    let distance = Fx::ratio(SCREEN_H / 2, PIXELS_PER_UNIT) * Fx::ratio(17321, 10000);
    let view = Mat4::translation(Vec3::new(Fx::ZERO, Fx::ZERO, -distance));
    Camera::new(view, Camera::perspective(FOV, Fx::ratio(4, 3), Fx::ONE, Fx::from_int(200)))
}

/// 背景の 1 ラインを RGB555（big-endian）で `out` に作る。マップの外と範囲外のタイルは黒。
/// `y` は画面のライン番号、`out` の長さは 2 × 画面の幅。
pub fn background_line(set: &Tileset<'_>, map: &Tilemap<'_>, camera: [Fx; 2], y: i32, out: &mut [u8]) {
    out.fill(0);
    if set.format != TileFormat::Rgb555 {
        return;
    }
    let (tw, th) = (set.tile_w as i32, set.tile_h as i32);
    let wy = y + camera[1].to_pixel();
    if wy < 0 || wy >= map.height as i32 * th {
        return;
    }
    let (row, ty) = ((wy / th) as u16, (wy % th) as usize);
    let cam_x = camera[0].to_pixel();
    let width = (out.len() / 2) as i32;
    let mut x = 0;
    while x < width {
        let wx = x + cam_x;
        if wx < 0 {
            x += -wx;
            continue;
        }
        if wx >= map.width as i32 * tw {
            break;
        }
        let tx = wx % tw;
        let run = (tw - tx).min(width - x);
        let tile = map.tile_at((wx / tw) as u16, row).and_then(|t| set.tile(t as u32));
        if let Some(tile) = tile {
            let from = (ty * tw as usize + tx as usize) * 2;
            let bytes = run as usize * 2;
            out[x as usize * 2..x as usize * 2 + bytes].copy_from_slice(&tile[from..from + bytes]);
        }
        x += run;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec;

    fn actor() -> Actor {
        Actor {
            kind: crate::scene::ENTITY_SPRITE,
            asset: 1,
            tag: 0,
            position: [Fx::from_int(40), Fx::from_int(60), Fx::ZERO],
            rotation: [0; 3],
            flags: FLAG_FLIP_V,
            scale: Fx::from_int(9),
            palette: 8,
            priority: 3,
            frame: 3,
            visible: true,
        }
    }

    #[test]
    fn sprite_applies_camera_frame_wrap_scale_and_flip() {
        let mut data = vec![0u8; 16 + 2 * 4];
        data[..6].copy_from_slice(&[0, 4, 0, 2, 0, 2]); // 4x2, 2 frames
        let sheet = SpriteSheet::parse(&data).unwrap();
        assert_eq!(sheet.stride(), 4);
        let s = sheet.sprite(&actor(), [Fx::from_int(10), Fx::ZERO], 100);
        assert_eq!((s.x, s.y, s.pattern), (30, 60, 104)); // frame 3 % 2 = 1
        assert_eq!((s.scale_x, s.palette, s.priority), (4, 8, 3));
        assert_eq!(s.flags, sprite::FLAG_ENABLE | sprite::FLAG_FLIP_V);
        let hidden = Actor { visible: false, ..actor() };
        assert_eq!(sheet.sprite(&hidden, [Fx::ZERO; 2], 0), Sprite::DISABLED);
        assert!(SpriteSheet::parse(&data[..20]).is_none());
    }

    #[test]
    fn model_upload_round_trips_the_record() {
        let mut data = vec![0u8; 20 + TRIANGLE_BYTES];
        data[19] = 1;
        data[23] = 5; // texture id 5
        let m = Model::parse(&data).unwrap();
        assert_eq!(m.texture_ids().next(), Some(5));
        let mut words = vec![];
        m.upload(7, &mut words);
        assert_eq!(words.len(), 31);
        assert_eq!(words[0], (crate::vpu::OP_MODEL_UPLOAD << 24) | 30);
        assert_eq!((words[1], words[2], words[3]), (7, 1, 5));
        assert!(Model::parse(&data[..40]).is_none());
    }

    #[test]
    fn screen_center_maps_to_the_origin_and_corners_fill_the_view() {
        let mut a = actor();
        a.position = [Fx::from_int(160), Fx::from_int(120), Fx::ZERO];
        a.scale = Fx::ONE;
        assert_eq!(model_matrix(&a, [Fx::ZERO; 2]).transform_point(Vec3::ZERO), Vec3::ZERO);
        let c = scene_camera();
        // The screen corner (0, 0) is (-10, 7.5) at z = 0 and lands on the NDC corner.
        let clip = c.view_projection().transform4([Fx::from_int(-10), Fx::ratio(15, 2), Fx::ZERO, Fx::ONE]);
        let (x, y) = (clip[0].div(clip[3]), clip[1].div(clip[3]));
        let near_one = |v: Fx| (v.0.abs() - Fx::ONE.0).abs() < 700; // within about 1%
        assert!(near_one(x) && near_one(y) && x < Fx::ZERO && y > Fx::ZERO, "{x:?} {y:?}");
    }

    #[test]
    fn background_line_clips_and_scrolls() {
        // 2x1 tiles of 2 pixels: tile 0 = (1, 2), tile 1 = (3, 4); map 2x1 = [1, 0]
        let mut set = vec![0u8; 16 + 8];
        set[..8].copy_from_slice(&[0, 2, 0, 1, 0, 0, 0, 2]);
        set[16..24].copy_from_slice(&[0, 1, 0, 2, 0, 3, 0, 4]);
        let mut map = vec![0u8; 16 + 4 + 2];
        map[..4].copy_from_slice(&[0, 2, 0, 1]);
        map[11] = 2;
        map[17] = 1;
        let set = Tileset::parse(&set).unwrap();
        let map = Tilemap::parse(&map).unwrap();
        let mut out = [0xAAu8; 12];
        background_line(&set, &map, [Fx::ZERO; 2], 0, &mut out);
        assert_eq!(out, [0, 3, 0, 4, 0, 1, 0, 2, 0, 0, 0, 0]);
        background_line(&set, &map, [Fx::from_int(-1), Fx::ZERO], 0, &mut out);
        assert_eq!(out, [0, 0, 0, 3, 0, 4, 0, 1, 0, 2, 0, 0]);
        background_line(&set, &map, [Fx::from_int(3), Fx::ZERO], 0, &mut out);
        assert_eq!(out[..4], [0, 2, 0, 0]);
        background_line(&set, &map, [Fx::ZERO; 2], 1, &mut out);
        assert_eq!(out, [0; 12]);
    }
}
