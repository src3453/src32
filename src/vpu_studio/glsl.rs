//! libgl's GLSL ES 1.00 compiler (`foundation/lib/gl/glsl*.c`), linked into the host tool.

use std::ffi::{CStr, CString, c_char, c_int};

pub const FLOAT: u8 = 1;
pub const INT: u8 = 2;
pub const BOOL: u8 = 3;
pub const SAMPLER2D: u8 = 4;

const NAME: usize = 48;
const LOG: usize = 1024;

#[repr(C)]
#[derive(Clone)]
pub struct Uniform {
    name: [c_char; NAME],
    pub base: u8,
    pub cols: u8,
    pub rows: u8,
    /// 0: not an array.
    pub array: u16,
    /// First constant register, -1 unused.
    pub vs_reg: i16,
    pub fs_reg: i16,
    pub sampler: i16,
}

#[repr(C)]
#[derive(Clone)]
pub struct Attrib {
    name: [c_char; NAME],
    pub cols: u8,
    pub rows: u8,
    pub location: u8,
}

/// `glsl_program` of `foundation/lib/gl/glsl.h`.
#[repr(C)]
pub struct Program {
    vs_words: [u32; 256 * 4],
    fs_words: [u32; 128 * 4],
    vs_count: u32,
    fs_count: u32,
    vs_isa: u32,
    fs_isa: u32,
    vs_constants: u32,
    fs_constants: u32,
    vs_values: [[f32; 4]; 256],
    fs_values: [[f32; 4]; 256],
    /// VS: two registers, the clip scale and then the offset.
    pub adjust: i32,
    /// FS: (x offset, y base) of `gl_FragCoord`, -1 unused.
    pub frag_origin: i32,
    uniform_count: u32,
    attrib_count: u32,
    sampler_count: u32,
    uniforms: [Uniform; 64],
    attribs: [Attrib; 16],
    attrib_mask: u32,
}

unsafe extern "C" {
    fn studio_glsl_program_size() -> u32;
    fn studio_glsl_compile(
        vertex: *const c_char,
        fragment: *const c_char,
        vsi2: c_int,
        out: *mut Program,
        logs: *const *mut c_char,
        log_size: u32,
    ) -> c_int;
}

fn text(chars: &[c_char]) -> String {
    // SAFETY: the C side always terminates names and logs inside their arrays.
    unsafe { CStr::from_ptr(chars.as_ptr()) }.to_string_lossy().into_owned()
}

impl Uniform {
    pub fn name(&self) -> String {
        text(&self.name)
    }
}

impl Attrib {
    pub fn name(&self) -> String {
        text(&self.name)
    }
}

impl Program {
    /// The `SHADER_UPLOAD` stage word and code (0 = vertex, 1 = fragment).
    pub fn code(&self, stage: usize) -> (u32, &[u32]) {
        match stage {
            0 => (self.vs_isa << 8, &self.vs_words[..self.vs_count as usize * 4]),
            _ => (1 | self.fs_isa << 8, &self.fs_words[..self.fs_count as usize * 4]),
        }
    }

    /// Initial values of the constant registers in use.
    pub fn values(&self, stage: usize) -> &[[f32; 4]] {
        match stage {
            0 => &self.vs_values[..self.vs_constants as usize],
            _ => &self.fs_values[..self.fs_constants as usize],
        }
    }

    pub fn uniforms(&self) -> &[Uniform] {
        &self.uniforms[..self.uniform_count as usize]
    }

    pub fn attribs(&self) -> &[Attrib] {
        &self.attribs[..self.attrib_count as usize]
    }
}

/// Compiles and links. The error holds the vertex, fragment and link logs
/// (`ERROR: 0:LINE: ...`), empty where there is nothing to report.
pub fn compile(vertex: &str, fragment: &str, vsi2: bool) -> Result<Box<Program>, [String; 3]> {
    let nul = |_| [String::new(), String::new(), "the source contains a NUL character".to_string()];
    let (vertex, fragment) = (CString::new(vertex).map_err(nul)?, CString::new(fragment).map_err(nul)?);
    let mut logs = [[0 as c_char; LOG]; 3];
    let pointers = logs.each_mut().map(|log| log.as_mut_ptr());
    // SAFETY: the size check proves the mirrored layout has the C size; all-zero is a
    // valid `Program`, and every pointer outlives the call.
    unsafe {
        assert_eq!(studio_glsl_program_size() as usize, size_of::<Program>(), "glsl_program changed; update glsl.rs");
        let mut program: Box<Program> = Box::new_zeroed().assume_init();
        if studio_glsl_compile(vertex.as_ptr(), fragment.as_ptr(), vsi2.into(), &mut *program, pointers.as_ptr(), LOG as u32) != 0 {
            return Ok(program);
        }
    }
    let logs = logs.map(|log| text(&log));
    if logs.iter().all(String::is_empty) {
        return Err([String::new(), String::new(), "out of memory".into()]);
    }
    Err(logs)
}
