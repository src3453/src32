//! What the user edits and saves: both languages' sources, the mesh, textures,
//! uniform values and drawing state, as one YAML file.

use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde::{Deserialize, Serialize};

use super::image::{Image, Pattern};
use super::math::{self, Vec3};
use super::mesh::{Mesh, MeshKind};
use super::program::{self, Compiled, Diagnostic};
use super::uniforms::{Scene, Settings};
use crate::devices::vpu::shader::SAMPLERS;
use crate::devices::vpu::vpu::{VPU_HD_HEIGHT, VPU_HD_WIDTH, VPU_HEIGHT, VPU_WIDTH};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Language {
    #[default]
    Glsl,
    Asm,
}

/// Vertex and fragment source.
#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Sources {
    pub vertex: String,
    pub fragment: String,
}

impl Sources {
    pub fn stage(&self, stage: usize) -> &String {
        [&self.vertex, &self.fragment][stage]
    }

    pub fn stage_mut(&mut self, stage: usize) -> &mut String {
        [&mut self.vertex, &mut self.fragment][stage]
    }
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct MeshChoice {
    pub kind: MeshKind,
    /// The OBJ file when `kind` is `file`, relative to the project file.
    #[serde(skip_serializing_if = "String::is_empty")]
    pub path: String,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Wrap {
    #[default]
    Repeat,
    Clamp,
    Mirror,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Filter {
    Nearest,
    Bilinear,
    #[default]
    Trilinear,
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct TextureChoice {
    pub pattern: Pattern,
    /// The PNG file when `pattern` is `file`, relative to the project file.
    #[serde(skip_serializing_if = "String::is_empty")]
    pub path: String,
    pub wrap: Wrap,
    pub filter: Filter,
}

impl TextureChoice {
    /// The `mode` word of `SET_SAMPLER`.
    pub fn sampler_mode(&self) -> u32 {
        let wrap = self.wrap as u32;
        let filter = match self.filter {
            Filter::Nearest => 0,
            Filter::Bilinear => 0x30,
            Filter::Trilinear => 0xb0,
        };
        wrap | wrap << 2 | filter
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Blend {
    #[default]
    Opaque,
    Alpha,
    Additive,
    Multiply,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DepthTest {
    Never,
    #[default]
    Less,
    LessEqual,
    Equal,
    GreaterEqual,
    Greater,
    Always,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct DrawState {
    /// 640x480 instead of 320x240.
    pub high_resolution: bool,
    /// RGB888 output instead of dithered RGB555.
    pub rgb888: bool,
    pub clear: [f32; 3],
    pub cull_back: bool,
    pub depth: DepthTest,
    pub depth_write: bool,
    pub blend: Blend,
}

impl Default for DrawState {
    fn default() -> Self {
        Self {
            high_resolution: false,
            rgb888: true,
            clear: [0.09, 0.1, 0.12],
            cull_back: true,
            depth: DepthTest::Less,
            depth_write: true,
            blend: Blend::Opaque,
        }
    }
}

impl DrawState {
    pub fn resolution(&self) -> [usize; 2] {
        if self.high_resolution { [VPU_HD_WIDTH, VPU_HD_HEIGHT] } else { [VPU_WIDTH, VPU_HEIGHT] }
    }
}

/// The camera orbits `target`; angles are in degrees.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct View {
    pub yaw: f32,
    pub pitch: f32,
    pub distance: f32,
    pub target: Vec3,
    pub fov: f32,
    pub light_yaw: f32,
    pub light_pitch: f32,
    /// Rotation of the mesh in degrees per second.
    pub spin: f32,
}

impl Default for View {
    fn default() -> Self {
        Self { yaw: 25.0, pitch: 20.0, distance: 3.2, target: [0.0; 3], fov: 45.0, light_yaw: 60.0, light_pitch: 45.0, spin: 0.0 }
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Project {
    pub language: Language,
    /// GLSL may use VSIv2 when a stage does not fit VSIv1.
    pub vsi2: bool,
    pub glsl: Sources,
    pub asm: Sources,
    pub mesh: MeshChoice,
    pub textures: [TextureChoice; SAMPLERS],
    #[serde(skip_serializing_if = "Settings::is_empty")]
    pub uniforms: Settings,
    pub draw: DrawState,
    pub view: View,
}

impl Default for Project {
    fn default() -> Self {
        Self {
            language: Language::Glsl,
            vsi2: true,
            glsl: Sources::default(),
            asm: Sources::default(),
            mesh: MeshChoice::default(),
            textures: Default::default(),
            uniforms: Settings::new(),
            draw: DrawState::default(),
            view: View::default(),
        }
    }
}

macro_rules! examples {
    ($($name:literal => $file:literal),* $(,)?) => {
        /// Name and YAML of the example projects in `examples/vpu-studio`.
        pub const EXAMPLES: &[(&str, &str)] =
            &[$(($name, include_str!(concat!("../../examples/vpu-studio/", $file, ".yaml")))),*];
    };
}

examples! {
    "GLSL: Blinn-Phong" => "phong",
    "GLSL: Physically based" => "pbr",
    "GLSL: Normal-mapped bricks" => "bricks",
    "GLSL: Waves (vertex displacement)" => "waves",
    "GLSL: Plasma (full screen)" => "plasma",
    "VSIv1 ASM: Lambert" => "asm-lambert",
    "VSIv2 ASM: Mandelbrot loop" => "asm-mandelbrot",
}

fn read(path: &str, base: &Path) -> Result<Vec<u8>, String> {
    if path.trim().is_empty() {
        return Err("no file chosen".into());
    }
    let path = base.join(path);
    std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))
}

/// `path` as a project file in `base` names it: relative when it is below it.
pub fn relative(path: &Path, base: &Path) -> String {
    let absolute = |p: &Path| std::path::absolute(if p.as_os_str().is_empty() { Path::new(".") } else { p });
    let (Ok(full), Ok(base)) = (absolute(path), absolute(base)) else { return path.display().to_string() };
    // Forward slashes work on every host.
    full.strip_prefix(&base).map_or_else(|_| full.display().to_string(), |p| p.display().to_string().replace('\\', "/"))
}

impl Project {
    /// Keeps the files it names when the project moves from `old` to `new`.
    pub fn relocate(&mut self, old: &Path, new: &Path) {
        let paths = self.textures.iter_mut().map(|t| &mut t.path).chain([&mut self.mesh.path]);
        for path in paths.filter(|p| !p.is_empty()) {
            *path = relative(&old.join(&*path), new);
        }
    }

    pub fn from_yaml(text: &str) -> Result<Self, String> {
        yaml_serde::from_str(text).map_err(|e| e.to_string())
    }

    pub fn to_yaml(&self) -> Result<String, String> {
        yaml_serde::to_string(self).map_err(|e| e.to_string())
    }

    pub fn open(path: &Path) -> Result<Self, String> {
        let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
        Self::from_yaml(&text).map_err(|e| format!("{}: {e}", path.display()))
    }

    pub fn save(&self, path: &Path) -> Result<(), String> {
        std::fs::write(path, self.to_yaml()?).map_err(|e| format!("{}: {e}", path.display()))
    }

    /// The directory the paths in a project file are relative to.
    pub fn base(path: Option<&Path>) -> PathBuf {
        path.and_then(Path::parent).map(Path::to_path_buf).unwrap_or_default()
    }

    pub fn sources(&self) -> &Sources {
        match self.language {
            Language::Glsl => &self.glsl,
            Language::Asm => &self.asm,
        }
    }

    pub fn sources_mut(&mut self) -> &mut Sources {
        match self.language {
            Language::Glsl => &mut self.glsl,
            Language::Asm => &mut self.asm,
        }
    }

    pub fn compile(&self) -> Result<Compiled, Vec<Diagnostic>> {
        let s = self.sources();
        match self.language {
            Language::Glsl => program::compile_glsl(&s.vertex, &s.fragment, self.vsi2),
            Language::Asm => program::compile_asm(&s.vertex, &s.fragment),
        }
    }

    pub fn load_mesh(&self, base: &Path) -> Result<Arc<Mesh>, String> {
        if self.mesh.kind != MeshKind::File {
            return Ok(Arc::new(self.mesh.kind.build()));
        }
        let text = read(&self.mesh.path, base)?;
        Mesh::from_obj(&String::from_utf8_lossy(&text)).map(Arc::new).map_err(|e| format!("{}: {e}", self.mesh.path))
    }

    pub fn load_texture(&self, unit: usize, base: &Path) -> Result<Arc<Image>, String> {
        let t = &self.textures[unit];
        if t.pattern != Pattern::File {
            return Ok(Arc::new(t.pattern.build()));
        }
        Image::from_png(&read(&t.path, base)?).map(Arc::new).map_err(|e| format!("{}: {e}", t.path))
    }

    /// The scene `time` seconds after the start, at 60 frames per second.
    pub fn scene(&self, time: f32, mouse: [f32; 2]) -> Scene {
        let v = &self.view;
        let [w, h] = self.draw.resolution();
        Scene {
            time,
            frame: (time * 60.0) as u32,
            resolution: [w as f32, h as f32],
            mouse,
            model: math::rotation_y(time * v.spin % 360.0),
            eye: math::add(v.target, math::scale(math::direction(v.yaw, v.pitch), v.distance)),
            target: v.target,
            fov: v.fov,
            light: math::direction(v.light_yaw, v.light_pitch),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn projects_survive_a_round_trip() {
        for (name, yaml) in EXAMPLES {
            let p = Project::from_yaml(yaml).unwrap_or_else(|e| panic!("{name}: {e}"));
            assert_eq!(Project::from_yaml(&p.to_yaml().unwrap()).unwrap(), p, "{name}");
        }
        assert_eq!(Project::from_yaml("{}").unwrap(), Project::default());
        assert!(Project::from_yaml("langage: glsl").is_err());
    }

    #[test]
    fn moving_a_project_keeps_its_files() {
        let root = std::env::temp_dir();
        let mut p = Project::default();
        p.mesh.path = "assets/cube.obj".into();
        p.relocate(&root.join("a"), &root);
        assert_eq!(p.mesh.path, "a/assets/cube.obj");
        p.relocate(&root, &root.join("b"));
        assert_eq!(Path::new(&p.mesh.path), root.join("a/assets/cube.obj"));
        assert_eq!(p.textures[0].path, "");
    }

    #[test]
    fn examples_compile_and_know_their_inputs() {
        for (name, yaml) in EXAMPLES {
            let p = Project::from_yaml(yaml).unwrap();
            let c = p.compile().unwrap_or_else(|e| panic!("{name}: {e:?}"));
            assert!(c.attributes.iter().all(|a| a.semantic.is_some()), "{name}: {:?}", c.attributes);
        }
    }
}
