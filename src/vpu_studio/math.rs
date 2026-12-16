//! Column-major 4x4 matrices (`m[column][row]`), as GLSL stores them.

pub type Vec3 = [f32; 3];
pub type Mat4 = [[f32; 4]; 4];

pub fn sub(a: Vec3, b: Vec3) -> Vec3 {
    std::array::from_fn(|i| a[i] - b[i])
}

pub fn add(a: Vec3, b: Vec3) -> Vec3 {
    std::array::from_fn(|i| a[i] + b[i])
}

pub fn scale(a: Vec3, s: f32) -> Vec3 {
    a.map(|x| x * s)
}

pub fn dot(a: Vec3, b: Vec3) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

pub fn cross(a: Vec3, b: Vec3) -> Vec3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

/// Unit vector, or `fallback` when `a` has no direction.
pub fn normalize_or(a: Vec3, fallback: Vec3) -> Vec3 {
    let length = dot(a, a).sqrt();
    if length > 1e-12 { scale(a, 1.0 / length) } else { fallback }
}

/// The direction of a yaw and pitch in degrees; (0, 0) is +Z.
pub fn direction(yaw: f32, pitch: f32) -> Vec3 {
    let ((sy, cy), (sp, cp)) = (yaw.to_radians().sin_cos(), pitch.to_radians().sin_cos());
    [sy * cp, sp, cy * cp]
}

pub const IDENTITY: Mat4 = [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [0.0, 0.0, 0.0, 1.0]];

pub fn mul(a: &Mat4, b: &Mat4) -> Mat4 {
    std::array::from_fn(|c| std::array::from_fn(|r| (0..4).map(|k| a[k][r] * b[c][k]).sum()))
}

pub fn transpose(m: &Mat4) -> Mat4 {
    std::array::from_fn(|c| std::array::from_fn(|r| m[r][c]))
}

pub fn rotation_y(degrees: f32) -> Mat4 {
    let (s, c) = degrees.to_radians().sin_cos();
    let mut m = IDENTITY;
    (m[0][0], m[0][2], m[2][0], m[2][2]) = (c, -s, s, c);
    m
}

pub fn rotation_x(degrees: f32) -> Mat4 {
    let (s, c) = degrees.to_radians().sin_cos();
    let mut m = IDENTITY;
    (m[1][1], m[1][2], m[2][1], m[2][2]) = (c, s, -s, c);
    m
}

pub fn look_at(eye: Vec3, target: Vec3) -> Mat4 {
    let z = normalize_or(sub(eye, target), [0.0, 0.0, 1.0]);
    let x = normalize_or(cross([0.0, 1.0, 0.0], z), [1.0, 0.0, 0.0]);
    let y = cross(z, x);
    let mut m = IDENTITY;
    for c in 0..3 {
        m[c] = [x[c], y[c], z[c], 0.0];
    }
    m[3] = [-dot(x, eye), -dot(y, eye), -dot(z, eye), 1.0];
    m
}

/// A perspective projection. `gl_depth` gives OpenGL's clip range `-w <= z <= w`,
/// otherwise the VPU's `0 <= z <= w`.
pub fn perspective(fov_y: f32, aspect: f32, near: f32, far: f32, gl_depth: bool) -> Mat4 {
    let f = 1.0 / (fov_y.to_radians() * 0.5).tan();
    let mut m = [[0.0; 4]; 4];
    m[0][0] = f / aspect;
    m[1][1] = f;
    m[2][3] = -1.0;
    (m[2][2], m[3][2]) = if gl_depth {
        ((far + near) / (near - far), 2.0 * far * near / (near - far))
    } else {
        (far / (near - far), far * near / (near - far))
    };
    m
}

#[cfg(test)]
mod tests {
    use super::*;

    fn project(m: &Mat4, p: Vec3) -> [f32; 4] {
        std::array::from_fn(|r| m[0][r] * p[0] + m[1][r] * p[1] + m[2][r] * p[2] + m[3][r])
    }

    #[test]
    fn the_camera_sees_its_target_in_the_centre() {
        let view = look_at([3.0, 2.0, 5.0], [1.0, 0.0, -1.0]);
        let p = project(&view, [1.0, 0.0, -1.0]);
        assert!(p[0].abs() < 1e-5 && p[1].abs() < 1e-5 && p[2] < -1.0);
        // +X of the world is to the right when looking down -Z.
        let front = look_at([0.0, 0.0, 5.0], [0.0; 3]);
        assert!(project(&front, [1.0, 0.0, 0.0])[0] > 0.9);
    }

    #[test]
    fn depth_ranges_of_the_two_clip_conventions() {
        for (gl, near_z) in [(true, -1.0), (false, 0.0)] {
            let m = perspective(60.0, 1.0, 0.5, 20.0, gl);
            let z = |d: f32| {
                let p = project(&m, [0.0, 0.0, -d]);
                p[2] / p[3]
            };
            assert!((z(0.5) - near_z).abs() < 1e-5);
            assert!((z(20.0) - 1.0).abs() < 1e-5);
        }
    }
}
