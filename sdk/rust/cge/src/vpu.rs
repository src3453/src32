//! VPU のコマンド列（doc/spec_VPU.md §6、doc/spec_CGE.md §9）。`f32` を作らず、
//! `Fx` を `float::fx_to_f32_bits` で binary32 にする。アドレスを含むコマンド
//! （`SET_TARGET`、`DRAW_TRIANGLES`、`DRAW_INDEXED`）は作らない。
use alloc::vec::Vec;
use crate::{Fx, float::fx_to_f32_bits, mat::Mat4, vec::Vec3};

pub const OP_END: u32 = 0x00;
pub const OP_SET_STATE: u32 = 0x01;
pub const OP_SET_MATRIX: u32 = 0x02;
pub const OP_CLEAR: u32 = 0x04;
pub const OP_DRAW_FLAT_TRIANGLE: u32 = 0x12;
pub const OP_SET_LIGHT: u32 = 0x15;
pub const OP_TEXTURE_UPLOAD: u32 = 0x17;
pub const OP_MODEL_UPLOAD: u32 = 0x1A;
pub const OP_DRAW_MODEL: u32 = 0x1B;
pub const OP_NOP: u32 = 0x7F;

pub const MATRIX_MODEL: u32 = 0;
pub const MATRIX_VIEW: u32 = 1;
pub const MATRIX_PROJECTION: u32 = 2;

/// `DRAW_MODEL` のシェーディング方式。
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Shading {
    None = 0,
    Flat = 1,
    Gouraud = 2,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Vertex {
    pub position: Vec3,
    pub normal: Vec3,
    pub uv: (Fx, Fx),
    /// 0xRRGGBBAA（big-endian のワード）。
    pub color: u32,
}

impl Vertex {
    pub const fn new(position: Vec3, normal: Vec3, color: u32) -> Vertex {
        Vertex { position, normal, uv: (Fx::ZERO, Fx::ZERO), color }
    }

    pub const fn with_uv(position: Vec3, normal: Vec3, uv: (Fx, Fx), color: u32) -> Vertex {
        Vertex { position, normal, uv, color }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Triangle {
    pub texture: u32,
    pub vertices: [Vertex; 3],
}

/// フレームごとのコマンドを積む固定容量のバッファ。確保は `new` のときだけ。
pub struct CommandBuffer {
    words: Vec<u32>,
}

impl CommandBuffer {
    pub fn with_capacity(words: usize) -> CommandBuffer {
        CommandBuffer { words: Vec::with_capacity(words) }
    }

    pub fn clear(&mut self) {
        self.words.clear();
    }

    pub fn len(&self) -> usize {
        self.words.len()
    }

    pub fn is_empty(&self) -> bool {
        self.words.is_empty()
    }

    pub fn as_slice(&self) -> &[u32] {
        &self.words
    }

    fn header(&mut self, opcode: u32, payload: usize) {
        self.words.push((opcode << 24) | payload as u32);
    }

    pub fn set_state(&mut self, state: u32, value: u32) {
        self.header(OP_SET_STATE, 2);
        self.words.push(state);
        self.words.push(value);
    }

    pub fn set_matrix(&mut self, id: u32, matrix: &Mat4) {
        self.header(OP_SET_MATRIX, 17);
        self.words.push(id);
        self.words.extend_from_slice(&matrix.to_f32_bits());
    }

    /// `flags` の bit0 が色、bit1 が深度。`depth` は binary32 のビット列。
    pub fn clear_target(&mut self, flags: u32, rgba: u32, depth: u32) {
        self.header(OP_CLEAR, 3);
        self.words.push(flags);
        self.words.push(rgba);
        self.words.push(depth);
    }

    pub fn draw_model(&mut self, model: u32, shading: Shading) {
        self.header(OP_DRAW_MODEL, 2);
        self.words.push(model);
        self.words.push(shading as u32);
    }

    /// 画面座標へ変換済みの三角形。`z` は画面深度（小さいほど手前）。
    pub fn draw_flat_triangle(&mut self, vertices: [[i32; 3]; 3], rgb: u32, intensity: u8) {
        self.header(OP_DRAW_FLAT_TRIANGLE, 11);
        for v in vertices {
            self.words.push(v[0] as u32);
            self.words.push(v[1] as u32);
            self.words.push(v[2] as u32);
        }
        self.words.push(rgb & 0x00FF_FFFF);
        self.words.push(u32::from(intensity));
    }

}

/// `TEXTURE_UPLOAD`（RGBA4444、1 ワードに 2 texel、先の texel が上位 16-bit）。
pub fn texture_upload(out: &mut Vec<u32>, id: u32, width: u32, height: u32, texels: &[u16]) {
    let pixels = width as usize * height as usize;
    out.push((OP_TEXTURE_UPLOAD << 24) | (3 + (pixels + 1) / 2) as u32);
    out.push(id);
    out.push(width);
    out.push(height);
    for pair in texels[..pixels].chunks(2) {
        let high = pair[0] as u32;
        let low = if pair.len() == 2 { pair[1] as u32 } else { 0 };
        out.push((high << 16) | low);
    }
}

/// `MODEL_UPLOAD`。1 三角形 = texture ID + 27 語（3 頂点 × 9 語）。
pub fn model_upload(out: &mut Vec<u32>, id: u32, triangles: &[Triangle]) {
    out.push((OP_MODEL_UPLOAD << 24) | (2 + triangles.len() * 28) as u32);
    out.push(id);
    out.push(triangles.len() as u32);
    for tri in triangles {
        out.push(tri.texture);
        for v in tri.vertices {
            for c in [v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z, v.uv.0, v.uv.1] {
                out.push(fx_to_f32_bits(c));
            }
            out.push(v.color);
        }
    }
}

/// 0xRRGGBBAA を作る。VPU の RGBA8 ワードは上位バイトから R,G,B,A。
pub const fn rgba(r: u8, g: u8, b: u8, a: u8) -> u32 {
    ((r as u32) << 24) | ((g as u32) << 16) | ((b as u32) << 8) | a as u32
}

/// 1x1 の白テクスチャなど、色だけを使うモデル用。
pub const WHITE_RGBA4444: u16 = 0xFFFF;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn model_upload_matches_the_vpu_record_layout() {
        let v = Vertex::new(Vec3::new(Fx::ONE, Fx::ZERO, Fx::ZERO), Vec3::ZERO, rgba(255, 0, 0, 255));
        let mut words = Vec::new();
        model_upload(&mut words, 3, &[Triangle { texture: 1, vertices: [v; 3] }]);
        assert_eq!(words.len(), 31);
        assert_eq!(words[0], (OP_MODEL_UPLOAD << 24) | 30);
        assert_eq!(words[1], 3);
        assert_eq!(words[2], 1);
        assert_eq!(words[3], 1); // texture ID
        assert_eq!(words[4], 0x3F80_0000); // position.x = 1.0
        assert_eq!(words[12], 0xFF00_00FF); // RGBA
    }

    #[test]
    fn texture_upload_packs_two_texels_per_word() {
        let mut words = Vec::new();
        texture_upload(&mut words, 7, 3, 1, &[0x1234, 0x5678, 0x9ABC]);
        assert_eq!(words[0], (OP_TEXTURE_UPLOAD << 24) | 5);
        assert_eq!(&words[1..4], &[7, 3, 1]);
        assert_eq!(words[4], 0x1234_5678);
        assert_eq!(words[5], 0x9ABC_0000);
    }

    #[test]
    fn frame_commands_are_well_formed() {
        let mut buf = CommandBuffer::with_capacity(64);
        buf.set_matrix(MATRIX_MODEL, &Mat4::IDENTITY);
        buf.draw_model(1, Shading::Flat);
        assert_eq!(buf.len(), 18 + 3);
        assert_eq!(buf.as_slice()[0], (OP_SET_MATRIX << 24) | 17);
        assert_eq!(buf.as_slice()[1], MATRIX_MODEL);
        assert_eq!(buf.as_slice()[18], (OP_DRAW_MODEL << 24) | 2);
        assert_eq!(buf.as_slice()[20], Shading::Flat as u32);
        buf.clear();
        assert!(buf.is_empty());
    }
}
