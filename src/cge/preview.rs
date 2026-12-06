//! シーンのモデルを、エミュレータの VPU で描くプレビュー（doc/spec_CGE.md §13.2）。
//! カメラと MODEL 行列はゲスト（`sdk/rust/cge/src/world.rs` の `scene_camera`、`model_matrix`）と同じ式です。
//! ゲストは固定小数点、ここは浮動小数点なので、画素の端が 1 ずれることはあります。

use std::path::Path;

use crate::devices::vpu::vpu::Vpu;

use super::project::{self, AssetDef, AssetKind, Project};
use super::scene::EntityDef;
use super::{convert, png};

pub const WIDTH: usize = 320;
pub const HEIGHT: usize = 240;
const PIXELS_PER_UNIT: f64 = 16.0;
const NEAR: f64 = 1.0;
const FAR: f64 = 200.0;

type Mat = [[f64; 4]; 4];

fn identity() -> Mat {
    std::array::from_fn(|r| std::array::from_fn(|c| f64::from(u8::from(r == c))))
}

fn mul(a: Mat, b: Mat) -> Mat {
    std::array::from_fn(|r| std::array::from_fn(|c| (0..4).map(|k| a[r][k] * b[k][c]).sum()))
}

fn translation(x: f64, y: f64, z: f64) -> Mat {
    let mut m = identity();
    (m[0][3], m[1][3], m[2][3]) = (x, y, z);
    m
}

/// `axis` 0 = X、1 = Y、2 = Z。
fn rotation(axis: usize, degrees: f64) -> Mat {
    let (s, c) = degrees.to_radians().sin_cos();
    let (i, j) = [(1, 2), (2, 0), (0, 1)][axis];
    let mut m = identity();
    (m[i][i], m[i][j], m[j][i], m[j][j]) = (c, -s, s, c);
    m
}

fn distance() -> f64 {
    HEIGHT as f64 / 2.0 / PIXELS_PER_UNIT / 30f64.to_radians().tan()
}

fn projection() -> Mat {
    let f = 1.0 / 30f64.to_radians().tan();
    let mut m = identity();
    m[0][0] = f / (WIDTH as f64 / HEIGHT as f64);
    m[1][1] = f;
    m[2][2] = (FAR + NEAR) / (NEAR - FAR);
    m[2][3] = 2.0 * FAR * NEAR / (NEAR - FAR);
    m[3][2] = -1.0;
    m[3][3] = 0.0;
    m
}

fn model_matrix(e: &EntityDef) -> Mat {
    let t = translation((e.x - WIDTH as f64 / 2.0) / PIXELS_PER_UNIT, (HEIGHT as f64 / 2.0 - e.y) / PIXELS_PER_UNIT, e.z);
    let mut scale = identity();
    (scale[0][0], scale[1][1], scale[2][2]) = (e.scale, e.scale, e.scale);
    mul(mul(mul(mul(t, rotation(1, e.rot[1])), rotation(0, e.rot[0])), rotation(2, e.rot[2])), scale)
}

/// エンティティの位置が画面に映る場所と、その深さでの 1 単位の画素数。カメラの後ろなら `None`。
pub fn screen_position(e: &EntityDef) -> Option<(f64, f64, f64)> {
    let depth = distance() - e.z;
    if depth < NEAR {
        return None;
    }
    let k = distance() / depth;
    let (cx, cy) = (WIDTH as f64 / 2.0, HEIGHT as f64 / 2.0);
    Some((cx + (e.x - cx) * k, cy + (e.y - cy) * k, PIXELS_PER_UNIT * k))
}

struct Model {
    name: String,
    /// `convert::obj_model` の出力。
    blob: Vec<u8>,
}

/// プロジェクトのモデルとテクスチャ。アセットが変わったら作り直す。
pub struct ModelSet {
    models: Vec<Model>,
    /// pack の順の TEX（texture 番号 n >= 1 は n 番目）。
    textures: Vec<Vec<u8>>,
}

fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

impl ModelSet {
    pub fn load(project: &Project, dir: &Path) -> Result<ModelSet, String> {
        let (mut models, mut textures) = (Vec::new(), Vec::new());
        for a in &project.assets {
            let ctx = |e: String| format!("asset {:?}: {e}", a.name);
            let source = || std::fs::read(dir.join(&a.source)).map_err(|e| ctx(e.to_string()));
            match a.kind {
                AssetKind::Model => models.push(Model { name: a.name.clone(), blob: model_blob(a, source()?).map_err(ctx)? }),
                AssetKind::Tex => textures.push(convert::texture(&png::decode(&source()?).map_err(ctx)?).map_err(ctx)?),
                _ => {}
            }
        }
        Ok(ModelSet { models, textures })
    }

    /// 境界球の半径（モデルの単位）。
    pub fn radius(&self, name: &str) -> f64 {
        self.models.iter().find(|m| m.name == name).map_or(1.0, |m| f64::from(f32::from_bits(be32(&m.blob[12..]))))
    }

    /// `entities` のモデルを描いた 320×240 の RGBA（背景は透明）。
    pub fn render(&self, entities: &[EntityDef]) -> Vec<u8> {
        let vram = std::rc::Rc::new(std::cell::RefCell::new(vec![
            0;
            crate::devices::vdp::vdp::DEFAULT_VDP_VRAM_SIZE as usize
        ]));
        let mut vpu = Vpu::new(vram);
        let mut send = |words: &[u32]| words.iter().for_each(|&w| vpu.push(w));
        let mut textures: Vec<u32> = Vec::new();
        for (id, model) in self.models.iter().enumerate() {
            let count = be32(&model.blob[16..]);
            for t in model.blob[20..].chunks_exact(28 * 4) {
                let texture = be32(t);
                if !textures.contains(&texture) {
                    textures.push(texture);
                    send(&texture_command(texture, (texture as usize).checked_sub(1).and_then(|n| self.textures.get(n))));
                }
            }
            let mut words = vec![(0x1A << 24) | (2 + count * 28), id as u32, count];
            words.extend(model.blob[20..].chunks_exact(4).map(be32));
            send(&words);
        }
        let matrix = |which: u32, m: Mat| {
            let mut words = vec![(0x02 << 24) | 17, which];
            words.extend(m.iter().flatten().map(|&v| (v as f32).to_bits()));
            words
        };
        send(&[(0x04 << 24) | 3, 3, 0, 1.0f32.to_bits()]);
        send(&matrix(1, translation(0.0, 0.0, -distance())));
        send(&matrix(2, projection()));
        for e in entities {
            let Some(id) = e.model.as_ref().and_then(|n| self.models.iter().position(|m| &m.name == n)) else { continue };
            send(&matrix(0, model_matrix(e)));
            send(&[(0x1B << 24) | 2, id as u32, 1]);
        }
        let mut rgba = Vec::with_capacity(WIDTH * HEIGHT * 4);
        for y in 0..HEIGHT {
            for x in 0..WIDTH {
                let (r, g, b, a) = vpu.pixel(x, y);
                rgba.extend_from_slice(&[r, g, b, a]);
            }
        }
        rgba
    }
}

fn model_blob(a: &AssetDef, source: Vec<u8>) -> Result<Vec<u8>, String> {
    let text = String::from_utf8(source).map_err(|e| e.to_string())?;
    convert::obj_model(&text, a.texture, project::parse_color(&a.color)?)
}

/// `TEXTURE_UPLOAD`。`tex` がなければ 1×1 の白。
fn texture_command(id: u32, tex: Option<&Vec<u8>>) -> Vec<u32> {
    let Some(tex) = tex else { return vec![(0x17 << 24) | 4, id, 1, 1, 0xFFFF_0000] };
    let (w, h) = (be32(tex), be32(&tex[4..]));
    let texels = (w * h) as usize;
    let mut words = vec![(0x17 << 24) | (3 + texels.div_ceil(2)) as u32, id, w, h];
    for pair in tex[8..8 + texels * 2].chunks(4) {
        let mut word = [0u8; 4];
        word[..pair.len()].copy_from_slice(pair);
        words.push(u32::from_be_bytes(word));
    }
    words
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cube() -> ModelSet {
        let obj = "v -1 -1 1\nv 1 -1 1\nv 1 1 1\nv -1 1 1\nf 1 2 3 4\n";
        let blob = convert::obj_model(obj, 0, 0xFFFF_FFFF).unwrap();
        ModelSet { models: vec![Model { name: "quad".into(), blob }], textures: vec![] }
    }

    #[test]
    fn a_model_appears_where_the_guest_draws_it() {
        let set = cube();
        let e = EntityDef { model: Some("quad".into()), x: 80.0, y: 60.0, ..Default::default() };
        let rgba = set.render(std::slice::from_ref(&e));
        let alpha = |x: usize, y: usize| rgba[(y * WIDTH + x) * 4 + 3];
        // The quad's face is 1 unit in front of z = 0, so it is a little larger than 32x32.
        let (sx, sy, _) = screen_position(&EntityDef { z: 1.0, ..e.clone() }).unwrap();
        assert!(alpha(sx as usize, sy as usize) > 0, "no pixel at {sx},{sy}");
        assert_eq!(alpha(WIDTH - 1, HEIGHT - 1), 0);
        let lit = rgba.chunks_exact(4).filter(|p| p[3] > 0).count();
        assert!((900..1600).contains(&lit), "{lit} pixels");
        assert!(set.render(&[]).iter().all(|&b| b == 0));
        assert!((set.radius("quad") - 2f64.sqrt()).abs() < 1e-3);
    }

    #[test]
    fn behind_the_camera_has_no_screen_position() {
        assert!(screen_position(&EntityDef { z: 100.0, ..Default::default() }).is_none());
    }
}
