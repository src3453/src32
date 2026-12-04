//! `Vec2` / `Vec3`（§6.2）。
use crate::{Fx, fx::isqrt};
use core::ops::{Add, Neg, Sub};

#[derive(Clone, Copy, PartialEq, Eq, Default, Debug)]
#[repr(C)]
pub struct Vec2 { pub x: Fx, pub y: Fx }

#[derive(Clone, Copy, PartialEq, Eq, Default, Debug)]
#[repr(C)]
pub struct Vec3 { pub x: Fx, pub y: Fx, pub z: Fx }

impl Vec2 {
    pub const ZERO: Vec2 = Vec2 { x: Fx::ZERO, y: Fx::ZERO };
    pub const fn new(x: Fx, y: Fx) -> Vec2 { Vec2 { x, y } }
    pub fn scale(self, k: Fx) -> Vec2 { Vec2::new(self.x * k, self.y * k) }
    pub fn dot(self, o: Vec2) -> Fx { Fx(((self.x.0 as i64 * o.x.0 as i64 + self.y.0 as i64 * o.y.0 as i64) >> 16) as i32) }
    /// 長さの 2 乗を `i64`（32.32）で返す。比較用でオーバーフローしない。
    pub fn len_sq_raw(self) -> i64 { self.x.0 as i64 * self.x.0 as i64 + self.y.0 as i64 * self.y.0 as i64 }
    pub fn length(self) -> Fx { Fx(isqrt(self.len_sq_raw() as u64) as i32) }
}
impl Add for Vec2 { type Output = Vec2; fn add(self, o: Vec2) -> Vec2 { Vec2::new(self.x + o.x, self.y + o.y) } }
impl Sub for Vec2 { type Output = Vec2; fn sub(self, o: Vec2) -> Vec2 { Vec2::new(self.x - o.x, self.y - o.y) } }
impl Neg for Vec2 { type Output = Vec2; fn neg(self) -> Vec2 { Vec2::new(-self.x, -self.y) } }

impl Vec3 {
    pub const ZERO: Vec3 = Vec3 { x: Fx::ZERO, y: Fx::ZERO, z: Fx::ZERO };
    pub const fn new(x: Fx, y: Fx, z: Fx) -> Vec3 { Vec3 { x, y, z } }
    pub fn scale(self, k: Fx) -> Vec3 { Vec3::new(self.x * k, self.y * k, self.z * k) }
    pub fn dot(self, o: Vec3) -> Fx {
        Fx(((self.x.0 as i64 * o.x.0 as i64 + self.y.0 as i64 * o.y.0 as i64 + self.z.0 as i64 * o.z.0 as i64) >> 16) as i32)
    }
    pub fn cross(self, o: Vec3) -> Vec3 {
        Vec3::new(self.y * o.z - self.z * o.y, self.z * o.x - self.x * o.z, self.x * o.y - self.y * o.x)
    }
    pub fn len_sq_raw(self) -> i64 {
        self.x.0 as i64 * self.x.0 as i64 + self.y.0 as i64 * self.y.0 as i64 + self.z.0 as i64 * self.z.0 as i64
    }
    pub fn length(self) -> Fx { Fx(isqrt(self.len_sq_raw() as u64) as i32) }
}
impl Add for Vec3 { type Output = Vec3; fn add(self, o: Vec3) -> Vec3 { Vec3::new(self.x + o.x, self.y + o.y, self.z + o.z) } }
impl Sub for Vec3 { type Output = Vec3; fn sub(self, o: Vec3) -> Vec3 { Vec3::new(self.x - o.x, self.y - o.y, self.z - o.z) } }
impl Neg for Vec3 { type Output = Vec3; fn neg(self) -> Vec3 { Vec3::new(-self.x, -self.y, -self.z) } }

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn length_and_cross() {
        assert_eq!(Vec2::new(Fx::from_int(3), Fx::from_int(4)).length(), Fx::from_int(5));
        let x = Vec3::new(Fx::ONE, Fx::ZERO, Fx::ZERO);
        let y = Vec3::new(Fx::ZERO, Fx::ONE, Fx::ZERO);
        assert_eq!(x.cross(y), Vec3::new(Fx::ZERO, Fx::ZERO, Fx::ONE));
        assert_eq!(x.dot(y), Fx::ZERO);
    }
}
