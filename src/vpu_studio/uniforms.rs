//! Filling the constant registers: values the studio provides (matrices, time,
//! camera, light) by the uniform's name, and the user's own values.

use std::collections::BTreeMap;

use serde::{Deserialize, Serialize};

use super::math::{self, Mat4, Vec3};
use super::program::{Compiled, Scalar, Shape, Uniform};
use crate::devices::vpu::shader::CONSTANTS;

/// The scene a frame is drawn with.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Scene {
    pub time: f32,
    pub frame: u32,
    pub resolution: [f32; 2],
    /// Pixels from the lower left corner, as `gl_FragCoord`.
    pub mouse: [f32; 2],
    pub model: Mat4,
    pub eye: Vec3,
    pub target: Vec3,
    pub fov: f32,
    pub light: Vec3,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Source {
    Mvp,
    Model,
    View,
    Projection,
    ViewProjection,
    ModelView,
    NormalMatrix,
    Time,
    Frame,
    Resolution,
    Mouse,
    Eye,
    LightDirection,
    FragOrigin,
}

/// Every source with its label and the uniform names that select it, compared
/// without case, underscores and a `u` prefix.
pub const SOURCES: &[(Source, &str, &[&str])] = &[
    (Source::Mvp, "model-view-projection", &["mvp", "modelviewproj", "modelviewprojection", "mvpmatrix", "modelviewprojectionmatrix"]),
    (Source::Model, "model matrix", &["model", "modelmatrix", "world", "worldmatrix"]),
    (Source::View, "view matrix", &["view", "viewmatrix"]),
    (Source::Projection, "projection matrix", &["proj", "projection", "projmatrix", "projectionmatrix"]),
    (Source::ViewProjection, "view-projection", &["vp", "viewproj", "viewprojection", "viewprojectionmatrix"]),
    (Source::ModelView, "model-view matrix", &["mv", "modelview", "modelviewmatrix"]),
    (Source::NormalMatrix, "normal matrix (world)", &["normalmatrix", "normalmat"]),
    (Source::Time, "time (s)", &["time", "itime", "globaltime"]),
    (Source::Frame, "frame number", &["frame", "iframe"]),
    (Source::Resolution, "resolution", &["resolution", "iresolution", "screen", "viewport", "screensize"]),
    (Source::Mouse, "mouse (pixels)", &["mouse", "imouse"]),
    (Source::Eye, "camera position", &["eye", "eyepos", "eyeposition", "camera", "camerapos", "cameraposition", "viewpos"]),
    (Source::LightDirection, "light direction", &["light", "lightdir", "lightdirection"]),
    (Source::FragOrigin, "gl_FragCoord origin", &["fragorigin"]),
];

impl Source {
    pub fn fits(self, shape: &Shape) -> bool {
        if shape.array > 0 || shape.scalar == Scalar::Bool {
            return false;
        }
        match self {
            Self::Mvp | Self::Model | Self::View | Self::Projection | Self::ViewProjection | Self::ModelView => shape.cols == 4,
            Self::NormalMatrix => shape.cols >= 3,
            Self::Time | Self::Frame => shape.cols == 1 && shape.rows == 1,
            Self::Resolution | Self::Mouse => shape.cols == 1 && shape.rows >= 2,
            Self::Eye | Self::LightDirection => shape.cols == 1 && shape.rows >= 3,
            Self::FragOrigin => shape.cols == 1 && shape.rows == 4,
        }
    }

    pub fn label(self) -> &'static str {
        SOURCES.iter().find(|(s, ..)| *s == self).map_or("", |(_, l, _)| l)
    }

    /// The value as four columns; the uniform takes the part it has.
    fn value(self, s: &Scene, gl_clip: bool) -> Mat4 {
        let view = || math::look_at(s.eye, s.target);
        let projection = || math::perspective(s.fov, s.resolution[0] / s.resolution[1], 0.05, 100.0, gl_clip);
        let vector = |v: [f32; 4]| [v, [0.0; 4], [0.0; 4], [0.0; 4]];
        match self {
            Self::Mvp => math::mul(&projection(), &math::mul(&view(), &s.model)),
            Self::Model => s.model,
            Self::View => view(),
            Self::Projection => projection(),
            Self::ViewProjection => math::mul(&projection(), &view()),
            Self::ModelView => math::mul(&view(), &s.model),
            // The model matrix is a rotation, so it is its own inverse transpose.
            Self::NormalMatrix => s.model,
            Self::Time => vector([s.time, 0.0, 0.0, 0.0]),
            Self::Frame => vector([s.frame as f32, 0.0, 0.0, 0.0]),
            Self::Resolution => vector([s.resolution[0], s.resolution[1], 1.0, 1.0]),
            Self::Mouse => vector([s.mouse[0], s.mouse[1], 0.0, 0.0]),
            Self::Eye => vector([s.eye[0], s.eye[1], s.eye[2], 1.0]),
            Self::LightDirection => vector([s.light[0], s.light[1], s.light[2], 0.0]),
            Self::FragOrigin => vector([0.0, s.resolution[1], 0.0, 0.0]),
        }
    }
}

/// How one uniform gets its value. Without a setting the name decides.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Setting {
    Source(Source),
    Value(Vec<f32>),
}

pub type Settings = BTreeMap<String, Setting>;

/// The source a uniform's name and type select.
pub fn automatic(u: &Uniform) -> Option<Source> {
    let prefixed = u.name.strip_prefix('u').filter(|r| r.starts_with(|c: char| c == '_' || c.is_ascii_uppercase()));
    let name: String = prefixed.unwrap_or(&u.name).chars().filter(|c| *c != '_').collect();
    let name = name.to_ascii_lowercase();
    SOURCES.iter().find(|(s, _, names)| names.contains(&name.as_str()) && s.fits(&u.shape)).map(|(s, ..)| *s)
}

/// The value a uniform has until the user sets one: the source's, an identity
/// matrix, or ones.
pub fn default_value(u: &Uniform) -> Vec<f32> {
    if !u.initial.is_empty() {
        return u.initial.clone();
    }
    let (cols, rows) = (usize::from(u.shape.cols), usize::from(u.shape.rows));
    (0..u.shape.components())
        .map(|i| if cols == 1 || (i / rows) % cols == i % rows { 1.0 } else { 0.0 })
        .collect()
}

/// The effective setting of a uniform. A saved one that no longer fits the type is ignored.
pub fn setting(u: &Uniform, settings: &Settings) -> Setting {
    match settings.get(&u.name) {
        Some(Setting::Source(s)) if s.fits(&u.shape) => Setting::Source(*s),
        Some(Setting::Value(v)) if v.len() == u.shape.components() => Setting::Value(v.clone()),
        _ => automatic(u).map_or_else(|| Setting::Value(default_value(u)), Setting::Source),
    }
}

/// All constant registers of both stages.
pub fn constants(c: &Compiled, settings: &Settings, scene: &Scene) -> [Vec<[f32; 4]>; 2] {
    let mut out = [vec![[0.0f32; 4]; CONSTANTS], vec![[0.0f32; 4]; CONSTANTS]];
    for (stage, registers) in out.iter_mut().enumerate() {
        for (index, value) in &c.stages[stage].literals {
            registers[usize::from(*index)] = *value;
        }
    }
    for u in &c.uniforms {
        let (cols, rows) = (usize::from(u.shape.cols), usize::from(u.shape.rows));
        // One 4x4 block per array element, by columns.
        let blocks: Vec<Mat4> = match setting(u, settings) {
            Setting::Source(s) => vec![s.value(scene, c.gl_clip)],
            Setting::Value(v) => v
                .chunks(cols * rows)
                .map(|e| {
                    let mut block = [[0.0; 4]; 4];
                    e.chunks(rows).zip(&mut block).for_each(|(column, out)| out[..rows].copy_from_slice(column));
                    block
                })
                .collect(),
        };
        for (stage, registers) in out.iter_mut().enumerate() {
            let Some((first, by_row)) = u.registers[stage] else { continue };
            for (e, block) in blocks.iter().enumerate() {
                let block = if by_row { math::transpose(block) } else { *block };
                for (k, column) in block[..cols].iter().enumerate() {
                    registers[usize::from(first) + e * cols + k][..rows].copy_from_slice(&column[..rows]);
                }
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::super::program::compile_asm;
    use super::*;

    fn scene() -> Scene {
        Scene {
            time: 1.5,
            frame: 90,
            resolution: [320.0, 240.0],
            mouse: [10.0, 20.0],
            model: math::rotation_y(30.0),
            eye: [0.0, 1.0, 3.0],
            target: [0.0; 3],
            fov: 45.0,
            light: [0.0, 1.0, 0.0],
        }
    }

    fn uniform(name: &str, cols: u8, rows: u8) -> Uniform {
        let shape = Shape { scalar: Scalar::Float, cols, rows, array: 0 };
        Uniform { name: name.into(), shape, registers: [None; 2], initial: vec![] }
    }

    #[test]
    fn names_select_sources_only_with_a_fitting_type() {
        for (name, cols, rows, expected) in [
            ("u_time", 1, 1, Some(Source::Time)),
            ("uTime", 1, 1, Some(Source::Time)),
            ("time", 1, 3, None),
            ("modelViewProjection", 4, 4, Some(Source::Mvp)),
            ("u_mvp", 4, 4, Some(Source::Mvp)),
            ("viewproj", 4, 4, Some(Source::ViewProjection)),
            ("eye", 1, 3, Some(Source::Eye)),
            ("lightDir", 1, 3, Some(Source::LightDirection)),
            ("unit", 1, 1, None),
        ] {
            assert_eq!(automatic(&uniform(name, cols, rows)), expected, "{name}");
        }
    }

    #[test]
    fn registers_hold_columns_or_rows_and_the_users_values() {
        let vs = ".vs\n;@ c0 mat4 model\n;@ c4 mat4t rows\n;@ c8 vec2 scale\n;@ c9 = 7\nadd o0, v0, c9\n";
        let fs = ".fs\n;@ c3 vec2 scale\nmov o0, v1\n";
        let c = compile_asm(vs, fs).unwrap();
        let mut settings = Settings::new();
        settings.insert("rows".into(), Setting::Source(Source::Model));
        settings.insert("scale".into(), Setting::Value(vec![2.0, 3.0]));
        let s = scene();
        let [v, f] = constants(&c, &settings, &s);
        assert_eq!(v[..4], s.model);
        assert_eq!(v[4..8], math::transpose(&s.model));
        assert_eq!((v[8], f[3]), ([2.0, 3.0, 0.0, 0.0], [2.0, 3.0, 0.0, 0.0]));
        assert_eq!(v[9], [7.0, 0.0, 0.0, 0.0]);
        // A value saved for another type falls back to the default.
        settings.insert("scale".into(), Setting::Value(vec![2.0]));
        assert_eq!(constants(&c, &settings, &s)[1][3], [1.0, 1.0, 0.0, 0.0]);
    }

    #[test]
    fn matrices_default_to_identity() {
        assert_eq!(default_value(&uniform("m", 2, 2)), [1.0, 0.0, 0.0, 1.0]);
        assert_eq!(default_value(&uniform("k", 1, 3)), [1.0; 3]);
    }
}
