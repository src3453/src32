//! `Mat4`（行優先、列ベクトル規約。VPU と同じ、doc/spec_VPU.md）。
use crate::{Fx, float::fx_to_f32_bits, trig, vec::Vec3};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(transparent)]
pub struct Mat4(pub [[Fx; 4]; 4]);

impl Mat4 {
    pub const IDENTITY: Mat4 = Mat4([
        [Fx::ONE, Fx::ZERO, Fx::ZERO, Fx::ZERO],
        [Fx::ZERO, Fx::ONE, Fx::ZERO, Fx::ZERO],
        [Fx::ZERO, Fx::ZERO, Fx::ONE, Fx::ZERO],
        [Fx::ZERO, Fx::ZERO, Fx::ZERO, Fx::ONE],
    ]);

    pub fn translation(t: Vec3) -> Mat4 {
        let mut m = Mat4::IDENTITY;
        m.0[0][3] = t.x;
        m.0[1][3] = t.y;
        m.0[2][3] = t.z;
        m
    }
    pub fn scaling(s: Fx) -> Mat4 {
        let mut m = Mat4::IDENTITY;
        m.0[0][0] = s;
        m.0[1][1] = s;
        m.0[2][2] = s;
        m
    }
    pub fn rotation_y(a: trig::Angle) -> Mat4 {
        let (s, c) = (trig::sin(a), trig::cos(a));
        let mut m = Mat4::IDENTITY;
        m.0[0][0] = c;
        m.0[0][2] = s;
        m.0[2][0] = -s;
        m.0[2][2] = c;
        m
    }
    pub fn rotation_x(a: trig::Angle) -> Mat4 {
        let (s, c) = (trig::sin(a), trig::cos(a));
        let mut m = Mat4::IDENTITY;
        m.0[1][1] = c;
        m.0[1][2] = -s;
        m.0[2][1] = s;
        m.0[2][2] = c;
        m
    }
    pub fn rotation_z(a: trig::Angle) -> Mat4 {
        let (s, c) = (trig::sin(a), trig::cos(a));
        let mut m = Mat4::IDENTITY;
        m.0[0][0] = c;
        m.0[0][1] = -s;
        m.0[1][0] = s;
        m.0[1][1] = c;
        m
    }

    pub fn mul(&self, o: &Mat4) -> Mat4 {
        let mut r = [[Fx::ZERO; 4]; 4];
        for (i, row) in r.iter_mut().enumerate() {
            for (j, cell) in row.iter_mut().enumerate() {
                let mut acc: i64 = 0;
                for k in 0..4 {
                    acc += self.0[i][k].0 as i64 * o.0[k][j].0 as i64;
                }
                *cell = Fx((acc >> 16) as i32);
            }
        }
        Mat4(r)
    }

    /// 同次座標 `(x, y, z, w)` を変換する。射影行列の `w` を保つ。
    pub fn transform4(&self, p: [Fx; 4]) -> [Fx; 4] {
        let mut out = [Fx::ZERO; 4];
        for (r, cell) in out.iter_mut().enumerate() {
            let mut acc: i64 = 0;
            for k in 0..4 {
                acc += self.0[r][k].0 as i64 * p[k].0 as i64;
            }
            *cell = Fx((acc >> 16) as i32);
        }
        out
    }

    pub fn transform_point(&self, p: Vec3) -> Vec3 {
        let row = |r: usize| {
            let m = &self.0[r];
            Fx(((m[0].0 as i64 * p.x.0 as i64 + m[1].0 as i64 * p.y.0 as i64 + m[2].0 as i64 * p.z.0 as i64) >> 16) as i32) + m[3]
        };
        Vec3::new(row(0), row(1), row(2))
    }

    /// `SET_MATRIX` のペイロード（16 要素、行優先）。
    pub fn to_f32_bits(&self) -> [u32; 16] {
        let mut out = [0u32; 16];
        for (i, v) in self.0.iter().flatten().enumerate() {
            out[i] = fx_to_f32_bits(*v);
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn compose() {
        let m = Mat4::translation(Vec3::new(Fx::ONE, Fx::ZERO, Fx::ZERO)).mul(&Mat4::rotation_z(16384));
        let p = m.transform_point(Vec3::new(Fx::ONE, Fx::ZERO, Fx::ZERO));
        // 90 度回転で (0,1,0)、その後 +1 で (1,1,0)
        assert!((p.x - Fx::ONE).abs().0 < 4 && (p.y - Fx::ONE).abs().0 < 4);
        assert_eq!(Mat4::IDENTITY.to_f32_bits()[0], 0x3F80_0000);
    }
}
