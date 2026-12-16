//! VPU Shader Studio (doc/vpu_shader_studio.md): everything behind the window
//! of `vpu_studio`. Sources compile in `program`, a `project` is what the user
//! edits and saves, and `render` draws it with the emulator's VPU.

pub mod glsl;
pub mod image;
pub mod math;
pub mod mesh;
pub mod program;
pub mod project;
pub mod render;
pub mod uniforms;
