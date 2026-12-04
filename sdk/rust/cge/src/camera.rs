//! 3D カメラと視錐台カリング（doc/spec_CGE.md §9.1、§6.2）。すべて `Fx`。
use crate::{Fx, mat::Mat4, trig, vec::Vec3};

fn normalize(v: Vec3) -> Vec3 {
    let len = v.length();
    if len.0 <= 0 { return Vec3::ZERO; }
    v.scale(Fx::ONE.div(len))
}

/// 視錐台の 1 面。`dot(normal, p) + d >= 0` が内側。
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Plane {
    pub normal: Vec3,
    pub d: Fx,
}

impl Plane {
    pub fn new(normal: Vec3, d: Fx) -> Plane {
        let len = normal.length();
        if len.0 <= 0 { return Plane { normal, d }; }
        let inv = Fx::ONE.div(len);
        Plane { normal: normal.scale(inv), d: d * inv }
    }

    pub fn distance(&self, p: Vec3) -> Fx {
        self.normal.dot(p) + self.d
    }
}

/// カメラの VIEW・PROJECTION と、そこから作る視錐台。
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Camera {
    pub view: Mat4,
    pub projection: Mat4,
}

impl Camera {
    pub fn new(view: Mat4, projection: Mat4) -> Camera {
        Camera { view, projection }
    }

    pub fn view_projection(&self) -> Mat4 {
        self.projection.mul(&self.view)
    }

    pub fn frustum(&self) -> Frustum {
        Frustum::from_mvp(&self.view_projection())
    }

    /// 標準の透視射影（列ベクトル、NDC の z は 0〜1）。`fov_y` は縦の画角。
    pub fn perspective(fov_y: trig::Angle, aspect: Fx, near: Fx, far: Fx) -> Mat4 {
        let half = fov_y / 2;
        let (s, c) = (trig::sin(half), trig::cos(half));
        let f = c.div(s); // 1/tan(fov/2)
        let mut m = Mat4::IDENTITY;
        m.0[0][0] = f.div(aspect);
        m.0[1][1] = f;
        m.0[2][2] = (far + near).div(near - far);
        m.0[2][3] = (Fx::from_int(2) * far * near).div(near - far);
        m.0[3][2] = -Fx::ONE;
        m.0[3][3] = Fx::ZERO;
        m
    }

    /// 右手系の look-at。視線は `eye` から `target` へ向かう。
    pub fn look_at(eye: Vec3, target: Vec3, up: Vec3) -> Mat4 {
        let forward = normalize(target - eye);
        let right = normalize(forward.cross(up));
        let up = right.cross(forward);
        Mat4([
            [right.x, right.y, right.z, -right.dot(eye)],
            [up.x, up.y, up.z, -up.dot(eye)],
            [-forward.x, -forward.y, -forward.z, forward.dot(eye)],
            [Fx::ZERO, Fx::ZERO, Fx::ZERO, Fx::ONE],
        ])
    }
}

/// 6 面。球の粗判定に使う（§9.1 の視錐台カリング）。
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Frustum {
    pub planes: [Plane; 6],
}

impl Frustum {
    /// `clip = Projection × View × Model × p` の行から、ワールド空間の 6 面を作る。
    pub fn from_mvp(m: &Mat4) -> Frustum {
        let rows = &m.0;
        let add = |a: &[Fx; 4], b: &[Fx; 4]| {
            Plane::new(Vec3::new(a[0] + b[0], a[1] + b[1], a[2] + b[2]), a[3] + b[3])
        };
        let sub = |a: &[Fx; 4], b: &[Fx; 4]| {
            Plane::new(Vec3::new(a[0] - b[0], a[1] - b[1], a[2] - b[2]), a[3] - b[3])
        };
        Frustum {
            planes: [
                add(&rows[3], &rows[0]), // left
                sub(&rows[3], &rows[0]), // right
                add(&rows[3], &rows[1]), // bottom
                sub(&rows[3], &rows[1]), // top
                Plane::new(Vec3::new(rows[2][0], rows[2][1], rows[2][2]), rows[2][3]), // near
                sub(&rows[3], &rows[2]), // far
            ],
        }
    }

    pub fn visible(&self, center: Vec3, radius: Fx) -> bool {
        self.planes.iter().all(|plane| plane.distance(center) >= -radius)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const DEG60: trig::Angle = (60u32 * 65536 / 360) as u16;

    #[test]
    fn perspective_maps_the_view_frustum_to_ndc_depth() {
        let projection = Camera::perspective(DEG60, Fx::ratio(4, 3), Fx::ONE, Fx::from_int(100));
        let view = Mat4::translation(Vec3::new(Fx::ZERO, Fx::ZERO, -Fx::from_int(10)));
        let clip = projection.mul(&view).transform4([Fx::ZERO, Fx::ZERO, Fx::ZERO, Fx::ONE]);
        // 原点はカメラの 10 単位前で、w = 10、0 < z < w。
        assert!(clip[3] > Fx::from_int(9) && clip[3] < Fx::from_int(11));
        assert!(clip[2] > Fx::ZERO && clip[2] < clip[3]);
    }

    #[test]
    fn look_at_puts_the_eye_at_the_origin_and_the_target_ahead() {
        let view = Camera::look_at(
            Vec3::new(Fx::from_int(0), Fx::from_int(0), Fx::from_int(10)),
            Vec3::ZERO,
            Vec3::new(Fx::ZERO, Fx::ONE, Fx::ZERO),
        );
        let eye = view.transform_point(Vec3::new(Fx::ZERO, Fx::ZERO, Fx::from_int(10)));
        assert_eq!(eye, Vec3::ZERO);
        let target = view.transform_point(Vec3::ZERO);
        assert!(target.z < Fx::from_int(-9)); // 視線方向は -z
    }

    #[test]
    fn frustum_keeps_front_spheres_and_rejects_behind_and_sideways() {
        let view = Camera::look_at(Vec3::ZERO, Vec3::new(Fx::ZERO, Fx::ZERO, -Fx::ONE),
                                   Vec3::new(Fx::ZERO, Fx::ONE, Fx::ZERO));
        let camera = Camera::new(view, Camera::perspective(DEG60, Fx::ratio(4, 3), Fx::ONE, Fx::from_int(100)));
        let frustum = camera.frustum();
        assert!(frustum.visible(Vec3::new(Fx::ZERO, Fx::ZERO, -Fx::from_int(10)), Fx::ONE));
        assert!(!frustum.visible(Vec3::new(Fx::ZERO, Fx::ZERO, Fx::from_int(10)), Fx::ONE));
        assert!(!frustum.visible(Vec3::new(Fx::from_int(50), Fx::ZERO, -Fx::from_int(10)), Fx::ONE));
    }
}
