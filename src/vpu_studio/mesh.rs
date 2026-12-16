//! The meshes a shader is applied to: built-in shapes and Wavefront OBJ files.
//! Front faces are counter-clockwise, texture coordinates have (0, 0) at the top
//! left of the image, and everything fits a sphere of about radius 1.

use std::collections::HashMap;
use std::f32::consts::{PI, TAU};

use serde::{Deserialize, Serialize};

use super::math::{Vec3, add, cross, dot, normalize_or, scale, sub};
use super::program::Semantic;

/// `DRAW_V2` limits (spec_VPU.md §11.5).
pub const MAX_VERTICES: usize = 65536;
pub const MAX_INDICES: usize = 1 << 20;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Vertex {
    pub position: Vec3,
    pub normal: Vec3,
    pub uv: [f32; 2],
    pub color: [f32; 4],
    /// `w` is the sign of the bitangent `cross(normal, tangent) * w`.
    pub tangent: [f32; 4],
}

impl Vertex {
    /// Bytes of one vertex in VRAM.
    pub const STRIDE: usize = 64;

    fn new(position: Vec3, normal: Vec3, uv: [f32; 2]) -> Self {
        let p = position.map(|x| x.clamp(-1.0, 1.0) * 0.5 + 0.5);
        Self { position, normal, uv, color: [p[0], p[1], p[2], 1.0], tangent: [1.0, 0.0, 0.0, 1.0] }
    }

    /// The words as the VPU reads them, in the order `attribute_format` gives.
    pub fn words(&self) -> impl Iterator<Item = f32> {
        self.position.into_iter().chain(self.normal).chain(self.uv).chain(self.color).chain(self.tangent)
    }

    /// Format and offset of one attribute for `SET_ATTR_LAYOUT` (F32 components).
    pub fn attribute_format(semantic: Semantic) -> (u32, u32) {
        let (components, offset) = match semantic {
            Semantic::Position => (3, 0),
            Semantic::Normal => (3, 12),
            Semantic::Uv => (2, 24),
            Semantic::Color => (4, 32),
            Semantic::Tangent => (4, 48),
        };
        (components << 4, offset)
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Mesh {
    pub vertices: Vec<Vertex>,
    /// A triangle list.
    pub indices: Vec<u32>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum MeshKind {
    #[default]
    Sphere,
    Cube,
    Torus,
    TorusKnot,
    Cylinder,
    /// A finely divided floor, for vertex displacement.
    Plane,
    /// Two triangles over the clip space square, for full-screen effects.
    Quad,
    /// A Wavefront OBJ file.
    File,
}

impl MeshKind {
    pub const ALL: [(MeshKind, &'static str); 8] = [
        (MeshKind::Sphere, "Sphere"),
        (MeshKind::Cube, "Cube"),
        (MeshKind::Torus, "Torus"),
        (MeshKind::TorusKnot, "Torus knot"),
        (MeshKind::Cylinder, "Cylinder"),
        (MeshKind::Plane, "Plane (48 x 48)"),
        (MeshKind::Quad, "Full-screen quad"),
        (MeshKind::File, "OBJ file"),
    ];

    pub fn label(self) -> &'static str {
        Self::ALL.iter().find(|(k, _)| *k == self).map_or("", |(_, l)| l)
    }

    /// A built-in shape; empty for `File`.
    pub fn build(self) -> Mesh {
        let mut mesh = Mesh::default();
        match self {
            Self::Sphere => mesh.surface(48, 24, |u, v| {
                let ((st, ct), (sp, cp)) = ((v * PI).sin_cos(), (u * TAU).sin_cos());
                let n = [st * sp, ct, st * cp];
                (n, n)
            }),
            Self::Torus => mesh.surface(64, 24, |u, v| {
                let ((sp, cp), (ss, cs)) = ((u * TAU).sin_cos(), (PI * (1.0 - 2.0 * v)).sin_cos());
                let r = 0.7 + 0.3 * cs;
                ([r * sp, 0.3 * ss, r * cp], [cs * sp, ss, cs * cp])
            }),
            Self::TorusKnot => {
                let curve = |t: f32| {
                    let ((s2, c2), (s3, c3)) = ((2.0 * t).sin_cos(), (3.0 * t).sin_cos());
                    let r = 0.36 * (2.0 + c3);
                    [r * s2 * 0.75, r * c2 * 0.75, 0.36 * s3]
                };
                mesh.surface(192, 16, |u, v| {
                    let (p, q) = (curve(u * TAU), curve(u * TAU + 0.01));
                    let t = normalize_or(sub(q, p), [1.0, 0.0, 0.0]);
                    let b = normalize_or(cross(t, add(p, q)), [0.0, 0.0, 1.0]);
                    let n = cross(b, t);
                    let (s, c) = (v * TAU).sin_cos();
                    let out = add(scale(n, c), scale(b, s));
                    (add(p, scale(out, 0.17)), out)
                });
            }
            Self::Cylinder => {
                let (radius, half) = (0.6, 0.8);
                mesh.surface(48, 1, |u, v| {
                    let (s, c) = (u * TAU).sin_cos();
                    ([radius * s, half * (1.0 - 2.0 * v), radius * c], [s, 0.0, c])
                });
                for y in [1.0f32, -1.0] {
                    let first = mesh.vertices.len() as u32;
                    mesh.vertices.push(Vertex::new([0.0, y * half, 0.0], [0.0, y, 0.0], [0.5; 2]));
                    for i in 0..48 {
                        let (s, c) = (i as f32 / 48.0 * TAU).sin_cos();
                        let uv = [0.5 + 0.5 * s, 0.5 + 0.5 * c * y];
                        mesh.vertices.push(Vertex::new([radius * s, y * half, radius * c], [0.0, y, 0.0], uv));
                        let (a, b) = (first + 1 + i, first + 1 + (i + 1) % 48);
                        mesh.indices.extend(if y > 0.0 { [first, a, b] } else { [first, b, a] });
                    }
                }
            }
            Self::Cube => {
                for (n, right) in [
                    ([0.0, 0.0, 1.0], [1.0, 0.0, 0.0]),
                    ([0.0, 0.0, -1.0], [-1.0, 0.0, 0.0]),
                    ([1.0, 0.0, 0.0], [0.0, 0.0, -1.0]),
                    ([-1.0, 0.0, 0.0], [0.0, 0.0, 1.0]),
                    ([0.0, 1.0, 0.0], [1.0, 0.0, 0.0]),
                    ([0.0, -1.0, 0.0], [1.0, 0.0, 0.0]),
                ] {
                    let up = cross(n, right);
                    mesh.surface(1, 1, |u, v| {
                        let p = add(n, add(scale(right, 2.0 * u - 1.0), scale(up, 1.0 - 2.0 * v)));
                        (scale(p, 0.65), n)
                    });
                }
            }
            Self::Plane => mesh.surface(48, 48, |u, v| ([2.0 * u - 1.0, 0.0, 2.0 * v - 1.0], [0.0, 1.0, 0.0])),
            Self::Quad => mesh.surface(1, 1, |u, v| ([2.0 * u - 1.0, 1.0 - 2.0 * v, 0.0], [0.0, 0.0, 1.0])),
            Self::File => {}
        }
        mesh.compute_tangents();
        mesh
    }
}

impl Mesh {
    /// Adds a grid over a surface seen from outside: `u` runs to the right, `v` down.
    fn surface(&mut self, nu: u32, nv: u32, f: impl Fn(f32, f32) -> (Vec3, Vec3)) {
        let first = self.vertices.len() as u32;
        for j in 0..=nv {
            for i in 0..=nu {
                let (u, v) = (i as f32 / nu as f32, j as f32 / nv as f32);
                let (p, n) = f(u, v);
                self.vertices.push(Vertex::new(p, n, [u, v]));
            }
        }
        for j in 0..nv {
            for i in 0..nu {
                let a = first + j * (nu + 1) + i;
                let b = a + nu + 1;
                self.indices.extend([a, b, b + 1, a, b + 1, a + 1]);
            }
        }
    }

    /// Tangents along `u` from the triangles' texture coordinates.
    fn compute_tangents(&mut self) {
        let mut sums = vec![([0.0f32; 3], [0.0f32; 3]); self.vertices.len()];
        for t in self.indices.chunks_exact(3) {
            let [a, b, c] = [t[0], t[1], t[2]].map(|i| self.vertices[i as usize]);
            let (e1, e2) = (sub(b.position, a.position), sub(c.position, a.position));
            let (d1, d2) = ([b.uv[0] - a.uv[0], b.uv[1] - a.uv[1]], [c.uv[0] - a.uv[0], c.uv[1] - a.uv[1]]);
            let det = d1[0] * d2[1] - d2[0] * d1[1];
            // Triangles without area, such as those at a sphere's poles, have no direction.
            let area = cross(e1, e2);
            if det.abs() < 1e-12 || dot(area, area) < 1e-12 {
                continue;
            }
            let along_u = scale(sub(scale(e1, d2[1]), scale(e2, d1[1])), 1.0 / det);
            let along_v = scale(sub(scale(e2, d1[0]), scale(e1, d2[0])), 1.0 / det);
            for &i in t {
                let s = &mut sums[i as usize];
                *s = (add(s.0, along_u), add(s.1, along_v));
            }
        }
        for (v, (along_u, along_v)) in self.vertices.iter_mut().zip(sums) {
            let n = v.normal;
            let side = if n[0].abs() < 0.9 { [1.0, 0.0, 0.0] } else { [0.0, 1.0, 0.0] };
            let any = normalize_or(cross(cross(n, side), n), [1.0, 0.0, 0.0]);
            let t = normalize_or(sub(along_u, scale(n, dot(n, along_u))), any);
            // `v` runs down the image, so an unmirrored bitangent points against it.
            let w = if dot(cross(n, t), along_v) > 0.0 { -1.0 } else { 1.0 };
            v.tangent = [t[0], t[1], t[2], w];
        }
    }

    /// Centres the mesh and scales it into the unit sphere.
    fn fit(&mut self) {
        let (mut low, mut high) = ([f32::INFINITY; 3], [f32::NEG_INFINITY; 3]);
        for v in &self.vertices {
            for c in 0..3 {
                low[c] = low[c].min(v.position[c]);
                high[c] = high[c].max(v.position[c]);
            }
        }
        let centre = scale(add(low, high), 0.5);
        let radius = self.vertices.iter().map(|v| sub(v.position, centre)).map(|p| dot(p, p).sqrt()).fold(0.0, f32::max);
        let factor = if radius > 0.0 { 1.0 / radius } else { 1.0 };
        for v in &mut self.vertices {
            v.position = scale(sub(v.position, centre), factor);
        }
    }

    /// Reads the geometry of an OBJ file. Missing normals become smooth ones;
    /// vertex colors (`v x y z r g b`) are kept, materials are ignored.
    pub fn from_obj(text: &str) -> Result<Self, String> {
        let mut positions: Vec<(Vec3, [f32; 4])> = Vec::new();
        let mut uvs: Vec<[f32; 2]> = Vec::new();
        let mut normals: Vec<Vec3> = Vec::new();
        let mut mesh = Mesh::default();
        let mut known: HashMap<[Option<usize>; 3], u32> = HashMap::new();
        // The position every vertex without a normal came from.
        let mut unlit: Vec<(u32, usize)> = Vec::new();
        for (n, line) in text.lines().enumerate() {
            let at = |message: &str| format!("line {}: {message}", n + 1);
            let mut words = line.split('#').next().unwrap_or("").split_whitespace();
            let Some(key) = words.next() else { continue };
            if matches!(key, "v" | "vt" | "vn") {
                let values = words.map(str::parse).collect::<Result<Vec<f32>, _>>().map_err(|_| at("bad number"))?;
                if values.len() < if key == "vt" { 1 } else { 3 } || values.iter().any(|v| !v.is_finite()) {
                    return Err(at("bad coordinates"));
                }
                match key {
                    "v" => {
                        let color = if values.len() >= 6 { [values[3], values[4], values[5], 1.0] } else { [1.0; 4] };
                        positions.push(([values[0], values[1], values[2]], color));
                    }
                    // OBJ counts v upwards.
                    "vt" => uvs.push([values[0], 1.0 - values.get(1).copied().unwrap_or(0.0)]),
                    _ => normals.push(normalize_or([values[0], values[1], values[2]], [0.0, 1.0, 0.0])),
                }
                continue;
            }
            if key != "f" {
                continue;
            }
            let mut face = Vec::new();
            for corner in words {
                let mut key = [None; 3];
                for (k, part) in corner.split('/').enumerate() {
                    let count = *[positions.len(), uvs.len(), normals.len()].get(k).ok_or_else(|| at("bad face"))?;
                    if part.is_empty() {
                        continue;
                    }
                    let i: i64 = part.parse().map_err(|_| at("bad face"))?;
                    // Negative indices count back from the last element.
                    let i = if i < 0 { count as i64 + i } else { i - 1 };
                    key[k] = Some(usize::try_from(i).ok().filter(|i| *i < count).ok_or_else(|| at("index out of range"))?);
                }
                let position = key[0].ok_or_else(|| at("bad face"))?;
                let index = *known.entry(key).or_insert_with(|| {
                    let index = mesh.vertices.len() as u32;
                    let (p, color) = positions[position];
                    let normal = key[2].map_or([0.0; 3], |i| normals[i]);
                    if key[2].is_none() {
                        unlit.push((index, position));
                    }
                    let uv = key[1].map_or([0.0; 2], |i| uvs[i]);
                    mesh.vertices.push(Vertex { position: p, normal, uv, color, tangent: [1.0, 0.0, 0.0, 1.0] });
                    index
                });
                face.push(index);
            }
            if face.len() < 3 {
                return Err(at("a face needs 3 vertices"));
            }
            for k in 1..face.len() - 1 {
                mesh.indices.extend([face[0], face[k], face[k + 1]]);
            }
        }
        if mesh.indices.is_empty() {
            return Err("no faces".into());
        }
        if mesh.vertices.len() > MAX_VERTICES || mesh.indices.len() > MAX_INDICES {
            return Err(format!(
                "{} vertices and {} triangles; one DRAW_V2 takes {MAX_VERTICES} and {}",
                mesh.vertices.len(),
                mesh.indices.len() / 3,
                MAX_INDICES / 3
            ));
        }
        mesh.fit();
        if !unlit.is_empty() {
            let mut sums = vec![[0.0f32; 3]; positions.len()];
            let from: HashMap<u32, usize> = unlit.iter().copied().collect();
            for t in mesh.indices.chunks_exact(3) {
                let [a, b, c] = [t[0], t[1], t[2]].map(|i| mesh.vertices[i as usize].position);
                let n = cross(sub(b, a), sub(c, a));
                for p in t.iter().filter_map(|i| from.get(i)) {
                    sums[*p] = add(sums[*p], n);
                }
            }
            for (index, position) in unlit {
                mesh.vertices[index as usize].normal = normalize_or(sums[position], [0.0, 1.0, 0.0]);
            }
        }
        mesh.compute_tangents();
        Ok(mesh)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn check(mesh: &Mesh, name: &str) {
        assert!(mesh.vertices.len() <= MAX_VERTICES && mesh.indices.len() <= MAX_INDICES, "{name}");
        for t in mesh.indices.chunks_exact(3) {
            let [a, b, c] = [t[0], t[1], t[2]].map(|i| mesh.vertices[i as usize]);
            let face = cross(sub(b.position, a.position), sub(c.position, a.position));
            let average = add(a.normal, add(b.normal, c.normal));
            // Degenerate triangles at the poles have no side.
            assert!(dot(face, face) < 1e-9 || dot(face, average) > 0.0, "{name}: a triangle faces inwards");
        }
        for v in &mesh.vertices {
            let t = [v.tangent[0], v.tangent[1], v.tangent[2]];
            assert!((dot(v.normal, v.normal) - 1.0).abs() < 1e-3, "{name}: normal {:?}", v.normal);
            assert!((dot(t, t) - 1.0).abs() < 1e-3 && dot(t, v.normal).abs() < 1e-3, "{name}: tangent {t:?}");
            assert!(dot(v.position, v.position) < 2.1, "{name}: {:?}", v.position);
            assert_eq!(v.words().count() * 4, Vertex::STRIDE);
        }
    }

    #[test]
    fn built_in_shapes_face_outwards() {
        for (kind, name) in MeshKind::ALL {
            let mesh = kind.build();
            assert_eq!(mesh.indices.is_empty(), kind == MeshKind::File);
            check(&mesh, name);
            // No built-in has mirrored texture coordinates, except where a cap's fan has its centre.
            if kind != MeshKind::Cylinder {
                let mirrored: Vec<_> = mesh.vertices.iter().filter(|v| v.tangent[3] != 1.0).collect();
                assert!(mirrored.is_empty(), "{name}: {mirrored:?}");
            }
        }
    }

    #[test]
    fn obj_files() {
        // A cube with quads, no normals, and one face with relative indices.
        let cube = "v 0 0 0\nv 4 0 0\nv 4 4 0\nv 0 4 0\nv 0 0 4\nv 4 0 4\nv 4 4 4\nv 0 4 4\nvt 0 0\n\
                    f 4 3 2 1\nf 5 6 7 8\nf 1 2 6 5\nf 3 4 8 7\nf 2 3 7 6\nf -4 -1 -5 -8 # x = 0\n";
        let m = Mesh::from_obj(cube).unwrap();
        assert_eq!((m.vertices.len(), m.indices.len()), (8, 36));
        check(&m, "cube");
        let corner = m.vertices[0];
        assert!((dot(corner.position, corner.position) - 1.0).abs() < 1e-5);
        assert_eq!(corner.color, [1.0; 4]);

        let m = Mesh::from_obj("v 0 0 0 1 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0.25\nvn 0 0 2\nf 1/1/1 2//1 3/1\n").unwrap();
        assert_eq!((m.vertices[0].uv, m.vertices[0].color), ([0.0, 0.75], [1.0, 0.0, 0.0, 1.0]));
        assert_eq!(m.vertices[1].normal, [0.0, 0.0, 1.0]);

        for bad in ["", "v 0 0\n", "v 0 0 0\nf 1 1 2\n", "v 0 0 0\nf 1 1\n", "v 0 0 0\nf 1/2/3/4 1 1\n", "v 0 0 0\nf 0 1 1\n", "v 0 nan 0"] {
            assert!(Mesh::from_obj(bad).is_err(), "{bad:?}");
        }
    }
}
