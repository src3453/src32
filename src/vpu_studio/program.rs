//! Compiling the two sources into one program the VPU can run, whatever the
//! language: code, uniforms with their registers, vertex attributes, and the
//! listing with the registers named.
//!
//! Assembly sources describe their registers in `;@` comments, which the
//! assemblers skip:
//!
//! ```text
//! ;@ c0 mat4 mvp            ; a uniform: one register per column
//! ;@ c0 mat4t mvp           ; the same by rows, for dp4
//! ;@ c4 vec3 tint = 1 0.5 0 ; with an initial value
//! ;@ c8 vec4[4] points
//! ;@ c12 = 0 0.5 1 2        ; a literal
//! ;@ s0 albedo              ; a sampler's name
//! ;@ v2 uv                  ; a vertex attribute (vertex shader)
//! ;@ clip gl                ; projections use GL's -w..w depth, not the VPU's 0..w
//! ```

use std::fmt::Write as _;

use crate::devices::vpu::asm;
use crate::devices::vpu::shader::{self, Bank, CONSTANTS, Op, Program, SAMPLERS, Stage};

use super::glsl;

pub const STAGES: [&str; 2] = ["vertex", "fragment"];

/// A problem in a source. `stage` is 0 (vertex) or 1 (fragment), `None` for a
/// link error; `line` counts from 1.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Diagnostic {
    pub stage: Option<usize>,
    pub line: Option<usize>,
    pub message: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Scalar {
    Float,
    Int,
    Bool,
}

/// Columns of `rows` components; scalars and vectors have one column.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Shape {
    pub scalar: Scalar,
    pub cols: u8,
    pub rows: u8,
    /// 0: not an array.
    pub array: u16,
}

impl Shape {
    pub fn elements(&self) -> usize {
        usize::from(self.array.max(1))
    }

    /// Components of the whole uniform.
    pub fn components(&self) -> usize {
        self.elements() * usize::from(self.cols) * usize::from(self.rows)
    }

    pub fn registers(&self) -> usize {
        self.elements() * usize::from(self.cols)
    }

    pub fn type_name(&self) -> String {
        let base = match (self.cols, self.rows, self.scalar) {
            (1, 1, Scalar::Float) => "float".into(),
            (1, 1, Scalar::Int) => "int".into(),
            (1, 1, Scalar::Bool) => "bool".into(),
            (1, n, Scalar::Float) => format!("vec{n}"),
            (1, n, Scalar::Int) => format!("ivec{n}"),
            (1, n, Scalar::Bool) => format!("bvec{n}"),
            (n, ..) => format!("mat{n}"),
        };
        if self.array > 0 { format!("{base}[{}]", self.array) } else { base }
    }

    fn parse(text: &str) -> Option<Self> {
        let (base, array) = match text.split_once('[') {
            Some((base, n)) => (base, n.strip_suffix(']')?.parse().ok().filter(|&n| n > 0)?),
            None => (text, 0),
        };
        let (cols, rows, scalar) = match base {
            "float" => (1, 1, Scalar::Float),
            "int" => (1, 1, Scalar::Int),
            "bool" => (1, 1, Scalar::Bool),
            _ => {
                let (kind, n) = base.split_at_checked(base.len().checked_sub(1)?)?;
                let n = n.parse::<u8>().ok().filter(|n| (2..=4).contains(n))?;
                match kind {
                    "vec" => (1, n, Scalar::Float),
                    "ivec" => (1, n, Scalar::Int),
                    "bvec" => (1, n, Scalar::Bool),
                    "mat" => (n, n, Scalar::Float),
                    _ => return None,
                }
            }
        };
        Some(Self { scalar, cols, rows, array })
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Uniform {
    pub name: String,
    pub shape: Shape,
    /// First constant register in the vertex and the fragment shader, and
    /// whether the registers hold rows instead of columns.
    pub registers: [Option<(u8, bool)>; 2],
    /// From the source; empty when it gives none.
    pub initial: Vec<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Semantic {
    Position,
    Normal,
    Uv,
    Color,
    Tangent,
}

impl Semantic {
    pub const ALL: [(Semantic, &'static str); 5] = [
        (Semantic::Position, "position"),
        (Semantic::Normal, "normal"),
        (Semantic::Uv, "uv"),
        (Semantic::Color, "color"),
        (Semantic::Tangent, "tangent"),
    ];

    /// The mesh data an attribute name asks for (`a_position`, `inNormal`, `texcoord0`, ...).
    pub fn of_name(name: &str) -> Option<Self> {
        let name = name.to_ascii_lowercase();
        let has = |words: &[&str]| words.iter().any(|w| name.contains(w));
        if has(&["tangent"]) {
            Some(Self::Tangent)
        } else if has(&["norm"]) {
            Some(Self::Normal)
        } else if has(&["uv", "tex"]) {
            Some(Self::Uv)
        } else if has(&["col"]) {
            Some(Self::Color)
        } else if has(&["pos", "vert"]) {
            Some(Self::Position)
        } else {
            None
        }
    }

    pub fn name(self) -> &'static str {
        Self::ALL.iter().find(|(s, _)| *s == self).map_or("", |(_, n)| n)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Attribute {
    pub name: String,
    pub slot: u8,
    /// `None`: the mesh has no such data and the shader reads (0, 0, 0, 1).
    pub semantic: Option<Semantic>,
}

#[derive(Clone, Debug)]
pub struct StageCode {
    pub stage_word: u32,
    pub words: Vec<u32>,
    pub program: Program,
    /// Constant registers with a fixed value.
    pub literals: Vec<(u8, [f32; 4])>,
}

impl StageCode {
    pub fn instruction_limit(&self) -> usize {
        match (self.program.isa, self.program.stage) {
            (1, Stage::Vertex) => shader::VS_MAX_INSTRUCTIONS,
            (1, Stage::Fragment) => shader::FS_MAX_INSTRUCTIONS,
            (_, Stage::Vertex) => shader::VSI2_VS_MAX_INSTRUCTIONS,
            (_, Stage::Fragment) => shader::VSI2_FS_MAX_INSTRUCTIONS,
        }
    }

    /// Registers of a bank the code names (an `ldc` table counts as its base).
    pub fn registers_used(&self, bank: Bank) -> usize {
        let mut used = [false; 256];
        for i in &self.program.code {
            if i.op.has_dst() && i.dst_bank == bank {
                used[usize::from(i.dst_index)] = true;
            }
            for s in i.src[..asm::source_count(i)].iter().filter(|s| s.bank == bank) {
                used[usize::from(s.index)] = true;
            }
        }
        used.iter().filter(|u| **u).count()
    }
}

#[derive(Clone, Debug)]
pub struct Compiled {
    pub stages: [StageCode; 2],
    pub uniforms: Vec<Uniform>,
    pub attributes: Vec<Attribute>,
    pub sampler_names: [Option<String>; SAMPLERS],
    /// Projection matrices use GL's depth range (`;@ clip gl` and all GLSL).
    pub gl_clip: bool,
}

fn numbers(values: &[f32]) -> String {
    values.iter().map(f32::to_string).collect::<Vec<_>>().join(" ")
}

impl Compiled {
    /// What constant register `index` of a stage holds.
    pub fn constant_name(&self, stage: usize, index: u8) -> Option<String> {
        for u in &self.uniforms {
            let Some((first, by_row)) = u.registers[stage] else { continue };
            let Some(offset) = usize::from(index).checked_sub(usize::from(first)).filter(|o| *o < u.shape.registers()) else {
                continue;
            };
            let cols = usize::from(u.shape.cols);
            let mut name = u.name.clone();
            if u.shape.array > 0 {
                let _ = write!(name, "[{}]", offset / cols);
            }
            if cols > 1 {
                let _ = write!(name, "{}{}", if by_row { ".row" } else { ".col" }, offset % cols);
            }
            return Some(name);
        }
        self.stages[stage].literals.iter().find(|(i, _)| *i == index).map(|(_, v)| format!("({})", numbers(v)))
    }

    /// The instructions of a stage, one per line, with the constants and
    /// samplers each one reads.
    pub fn listing(&self, stage: usize) -> Vec<(String, String)> {
        let mut indent = 0usize;
        let mut lines = Vec::new();
        for i in &self.stages[stage].program.code {
            if matches!(i.op, Op::Else | Op::Endif | Op::Endloop) {
                indent = indent.saturating_sub(1);
            }
            let text = format!("{}{}", "  ".repeat(indent), asm::format_instruction(i));
            if matches!(i.op, Op::If | Op::Else | Op::Loop) {
                indent += 1;
            }
            let mut notes: Vec<String> = Vec::new();
            for s in i.src[..asm::source_count(i)].iter().filter(|s| s.bank == Bank::Const) {
                if let Some(name) = self.constant_name(stage, s.index) {
                    let note = format!("c{} {name}", s.index);
                    if !notes.contains(&note) {
                        notes.push(note);
                    }
                }
            }
            if let Some(name) = self.sampler_names[usize::from(i.sampler)].as_ref().filter(|_| i.op.is_texture()) {
                notes.push(format!("s{} {name}", i.sampler));
            }
            lines.push((text, notes.join(", ")));
        }
        lines
    }

    /// A stage as an assembly source that compiles back to the same program:
    /// the registers are described in `;@` comments.
    pub fn export_asm(&self, stage: usize) -> String {
        let code = &self.stages[stage];
        let mut out = asm::directive(&code.program);
        out.push('\n');
        if stage == 0 {
            if self.gl_clip {
                out.push_str(";@ clip gl\n");
            }
            for a in &self.attributes {
                let _ = writeln!(out, ";@ v{} {}", a.slot, a.name);
            }
        }
        for u in &self.uniforms {
            let Some((first, by_row)) = u.registers[stage] else { continue };
            let mut kind = u.shape.type_name();
            if by_row {
                kind.insert("mat4".len(), 't');
            }
            let _ = write!(out, ";@ c{first} {kind} {}", u.name);
            if !u.initial.is_empty() {
                let _ = write!(out, " = {}", numbers(&u.initial));
            }
            out.push('\n');
        }
        for (index, value) in &code.literals {
            let _ = writeln!(out, ";@ c{index} = {}", numbers(value));
        }
        for (unit, name) in self.sampler_names.iter().enumerate() {
            if let Some(name) = name.as_ref().filter(|_| code.program.samplers_used >> unit & 1 != 0) {
                let _ = writeln!(out, ";@ s{unit} {name}");
            }
        }
        for (text, note) in self.listing(stage) {
            if note.is_empty() {
                let _ = writeln!(out, "{text}");
            } else {
                let _ = writeln!(out, "{text:<40} ; {note}");
            }
        }
        out
    }
}

/// Splits `ERROR: 0:LINE: message` lines.
fn parse_log(log: &str, stage: Option<usize>) -> Vec<Diagnostic> {
    log.lines()
        .filter(|l| !l.trim().is_empty())
        .map(|l| {
            let body = l.strip_prefix("ERROR: ").unwrap_or(l);
            let located = body
                .strip_prefix("0:")
                .and_then(|b| b.split_once(": "))
                .and_then(|(n, message)| Some((n.parse::<usize>().ok()?, message)));
            let (line, message) = located.unwrap_or((0, body));
            Diagnostic { stage, line: (line > 0).then_some(line), message: message.to_string() }
        })
        .collect()
}

pub fn compile_glsl(vertex: &str, fragment: &str, vsi2: bool) -> Result<Compiled, Vec<Diagnostic>> {
    let p = glsl::compile(vertex, fragment, vsi2).map_err(|logs| {
        logs.iter().enumerate().flat_map(|(i, log)| parse_log(log, (i < 2).then_some(i))).collect::<Vec<_>>()
    })?;
    let mut uniforms: Vec<Uniform> = Vec::new();
    let mut sampler_names: [Option<String>; SAMPLERS] = Default::default();
    for u in p.uniforms() {
        if u.base == glsl::SAMPLER2D {
            for e in 0..u.array.max(1) {
                if let Some(slot) = sampler_names.get_mut(u.sampler.max(0) as usize + usize::from(e)) {
                    *slot = Some(if u.array > 0 { format!("{}[{e}]", u.name()) } else { u.name() });
                }
            }
            continue;
        }
        let scalar = match u.base {
            glsl::INT => Scalar::Int,
            glsl::BOOL => Scalar::Bool,
            _ => Scalar::Float,
        };
        uniforms.push(Uniform {
            name: u.name(),
            shape: Shape { scalar, cols: u.cols, rows: u.rows, array: u.array },
            registers: [u.vs_reg, u.fs_reg].map(|r| u8::try_from(r).ok().map(|r| (r, false))),
            initial: vec![],
        });
    }
    if let Ok(origin) = u8::try_from(p.frag_origin) {
        uniforms.push(Uniform {
            name: "fragOrigin".into(),
            shape: Shape { scalar: Scalar::Float, cols: 1, rows: 4, array: 0 },
            registers: [None, Some((origin, false))],
            initial: vec![],
        });
    }
    let stage = |s: usize| -> Result<StageCode, Vec<Diagnostic>> {
        let (stage_word, words) = p.code(s);
        let program = shader::decode(stage_word, words).map_err(|e| {
            vec![Diagnostic { stage: Some(s), line: None, message: format!("the VPU rejects the generated code: {e}") }]
        })?;
        let taken = |r: usize| {
            uniforms.iter().any(|u| {
                u.registers[s].is_some_and(|(first, _)| (usize::from(first)..usize::from(first) + u.shape.registers()).contains(&r))
            })
        };
        let mut literals = Vec::new();
        for (r, &value) in p.values(s).iter().enumerate().filter(|(r, _)| !taken(*r)) {
            // The epilogue maps GL's clip depth to the VPU's; the viewport is the whole target.
            let value = match r as i32 - p.adjust {
                0 if s == 0 => [1.0, 1.0, 0.5, 1.0],
                1 if s == 0 => [0.0, 0.0, 0.5, 0.0],
                _ => value,
            };
            literals.push((r as u8, value));
        }
        Ok(StageCode { stage_word, words: words.to_vec(), program, literals })
    };
    let stages = [stage(0)?, stage(1)?];
    let attributes = p.attribs().iter().map(|a| {
        let name = a.name();
        let semantic = Semantic::of_name(&name);
        Attribute { name, slot: a.location, semantic }
    });
    Ok(Compiled { stages, attributes: attributes.collect(), uniforms, sampler_names, gl_clip: true })
}

struct UniformNote {
    line: usize,
    name: String,
    shape: Shape,
    register: (u8, bool),
    initial: Vec<f32>,
}

/// What the `;@` comments of one source say.
#[derive(Default)]
struct Annotations {
    uniforms: Vec<UniformNote>,
    literals: Vec<(u8, [f32; 4])>,
    samplers: Vec<(usize, String)>,
    attributes: Vec<(u8, String)>,
    gl_clip: bool,
}

fn floats(text: &str) -> Result<Vec<f32>, String> {
    text.split([' ', ',', '\t'])
        .filter(|w| !w.is_empty())
        .map(|w| w.parse().map_err(|_| format!("bad number '{w}'")))
        .collect()
}

impl Annotations {
    fn read(&mut self, line: usize, text: &str) -> Result<(), String> {
        let (head, values) = match text.split_once('=') {
            Some((head, values)) => (head, Some(floats(values)?)),
            None => (text, None),
        };
        let words: Vec<&str> = head.split_whitespace().collect();
        let unknown = || format!("cannot read the annotation '{}'", text.trim());
        let first = *words.first().ok_or_else(unknown)?;
        if first == "clip" && values.is_none() {
            self.gl_clip = match words[1..] {
                ["gl"] => true,
                ["vpu"] => false,
                _ => return Err("clip is gl or vpu".into()),
            };
            return Ok(());
        }
        let (bank, limit) = match first.as_bytes()[0] {
            b'c' => ('c', CONSTANTS),
            b's' => ('s', SAMPLERS),
            b'v' => ('v', shader::ATTRIBUTES),
            _ => return Err(unknown()),
        };
        let index = first[1..].parse::<usize>().map_err(|_| unknown())?;
        if index >= limit {
            return Err(format!("there is no register {first}"));
        }
        match (bank, &words[1..], values) {
            ('c', [], Some(v)) => {
                if v.is_empty() || v.len() > 4 {
                    return Err("a constant takes 1 to 4 numbers".into());
                }
                let mut value = [0.0; 4];
                value[..v.len()].copy_from_slice(&v);
                self.literals.push((index as u8, value));
            }
            ('c', [kind, name], initial) => {
                // `mat4t` is `mat4` stored by rows.
                let by_row = kind.starts_with("mat") && kind.get(4..5) == Some("t");
                let plain = if by_row { format!("{}{}", &kind[..4], &kind[5..]) } else { kind.to_string() };
                let shape = Shape::parse(&plain).ok_or_else(|| format!("unknown type '{kind}'"))?;
                if index + shape.registers() > CONSTANTS {
                    return Err(format!("{name} does not fit in c0 to c255"));
                }
                let initial = initial.unwrap_or_default();
                if !initial.is_empty() && initial.len() != shape.components() {
                    return Err(format!("{name} needs {} number(s), found {}", shape.components(), initial.len()));
                }
                self.uniforms.push(UniformNote { line, name: name.to_string(), shape, register: (index as u8, by_row), initial });
            }
            ('s', [name], None) => self.samplers.push((index, name.to_string())),
            ('v', [name], None) => self.attributes.push((index as u8, name.to_string())),
            _ => return Err(unknown()),
        }
        Ok(())
    }
}

/// Adds one stage's declaration to the uniforms both stages share by name.
fn merge_uniform(uniforms: &mut Vec<Uniform>, stage: usize, note: UniformNote) -> Result<(), String> {
    let name = &note.name;
    let Some(u) = uniforms.iter_mut().find(|u| u.name == *name) else {
        let mut registers = [None; 2];
        registers[stage] = Some(note.register);
        uniforms.push(Uniform { name: note.name, shape: note.shape, registers, initial: note.initial });
        return Ok(());
    };
    if u.shape != note.shape {
        return Err(format!("{name} is already declared as {}", u.shape.type_name()));
    }
    if u.registers[stage].is_some() {
        return Err(format!("{name} is declared twice"));
    }
    u.registers[stage] = Some(note.register);
    if u.initial.is_empty() {
        u.initial = note.initial;
    }
    Ok(())
}

pub fn compile_asm(vertex: &str, fragment: &str) -> Result<Compiled, Vec<Diagnostic>> {
    let mut errors = Vec::new();
    let mut uniforms: Vec<Uniform> = Vec::new();
    let mut sampler_names: [Option<String>; SAMPLERS] = Default::default();
    let mut gl_clip = false;
    let mut named: Vec<(u8, String)> = Vec::new();
    let mut codes = Vec::new();
    for (stage, source) in [vertex, fragment].into_iter().enumerate() {
        let mut error = |line: usize, message: String| {
            errors.push(Diagnostic { stage: Some(stage), line: (line > 0).then_some(line), message });
        };
        let mut notes = Annotations::default();
        for (n, line) in source.lines().enumerate() {
            if let Some(text) = line.trim_start().strip_prefix(";@") {
                if let Err(message) = notes.read(n + 1, text.split(';').next().unwrap_or("")) {
                    error(n + 1, message);
                }
            }
        }
        for note in notes.uniforms {
            let line = note.line;
            if let Err(message) = merge_uniform(&mut uniforms, stage, note) {
                error(line, message);
            }
        }
        match asm::assemble(source) {
            Ok(code) if code.stage_word & 0xf != stage as u32 => {
                error(0, format!("the {} shader must start with {}", STAGES[stage], [".vs", ".fs"][stage]));
            }
            Ok(code) => codes.push(StageCode {
                stage_word: code.stage_word,
                words: code.words,
                program: code.program,
                literals: notes.literals,
            }),
            Err(e) => error(e.line, e.message),
        }
        for (unit, name) in notes.samplers {
            sampler_names[unit] = Some(name);
        }
        if stage == 0 {
            gl_clip = notes.gl_clip;
            named = notes.attributes;
        }
    }
    if !errors.is_empty() {
        return Err(errors);
    }
    let stages: [StageCode; 2] = codes.try_into().expect("both stages assembled");
    for (unit, name) in sampler_names.iter_mut().enumerate() {
        if name.is_none() && stages[1].program.samplers_used >> unit & 1 != 0 {
            *name = Some(format!("s{unit}"));
        }
    }
    // Attributes nobody named follow the order of `Semantic::ALL`.
    let attributes = (0..shader::ATTRIBUTES as u8)
        .filter(|slot| stages[0].program.inputs_read >> slot & 1 != 0)
        .map(|slot| match named.iter().find(|(s, _)| *s == slot) {
            Some((_, name)) => Attribute { name: name.clone(), slot, semantic: Semantic::of_name(name) },
            None => match Semantic::ALL.get(usize::from(slot)) {
                Some(&(semantic, name)) => Attribute { name: name.into(), slot, semantic: Some(semantic) },
                None => Attribute { name: format!("v{slot}"), slot, semantic: None },
            },
        })
        .collect();
    Ok(Compiled { stages, uniforms, attributes, sampler_names, gl_clip })
}

#[cfg(test)]
mod tests {
    use super::*;

    const VS: &str = "attribute vec3 position;\nattribute vec3 aNormal;\nuniform mat4 mvp;\nuniform vec3 tint;\nvarying vec3 n;\n\
                      void main() {\n  n = aNormal * tint;\n  gl_Position = mvp * vec4(position, 1.0);\n}\n";
    const FS: &str = "precision mediump float;\nuniform vec3 tint;\nuniform sampler2D image;\nvarying vec3 n;\n\
                      void main() {\n  gl_FragColor = vec4(n * tint, 0.25) + texture2D(image, gl_FragCoord.xy);\n}\n";

    #[test]
    fn glsl_gives_code_uniforms_and_attributes() {
        let c = compile_glsl(VS, FS, true).unwrap();
        let names: Vec<&str> = c.uniforms.iter().map(|u| u.name.as_str()).collect();
        assert_eq!(names, ["mvp", "tint", "fragOrigin"]);
        assert!(c.uniforms[0].registers[0].is_some() && c.uniforms[0].registers[1].is_none());
        assert!(c.uniforms[1].registers.iter().all(Option::is_some));
        let semantics: Vec<_> = c.attributes.iter().map(|a| a.semantic).collect();
        assert_eq!(semantics, [Some(Semantic::Position), Some(Semantic::Normal)]);
        assert_eq!(c.sampler_names[0].as_deref(), Some("image"));
        assert_eq!(c.stages[0].program.isa, 1);
        assert!(c.listing(0).iter().any(|(_, note)| note.contains("mvp.col3")));
        assert!(c.listing(1).iter().any(|(text, note)| text.starts_with("tex ") && note.contains("s0 image")));
    }

    #[test]
    fn exported_asm_compiles_to_the_same_program() {
        let c = compile_glsl(VS, FS, true).unwrap();
        let (vs, fs) = (c.export_asm(0), c.export_asm(1));
        let a = compile_asm(&vs, &fs).unwrap_or_else(|e| panic!("{e:?}\n{vs}\n{fs}"));
        for s in 0..2 {
            assert_eq!((a.stages[s].stage_word, &a.stages[s].words), (c.stages[s].stage_word, &c.stages[s].words));
            assert_eq!(a.stages[s].literals, c.stages[s].literals);
        }
        assert_eq!(a.uniforms, c.uniforms);
        assert_eq!(a.attributes, c.attributes);
        assert_eq!(a.sampler_names, c.sampler_names);
        assert!(a.gl_clip);
        assert_eq!(a.export_asm(0), vs);
    }

    #[test]
    fn glsl_errors_carry_stage_and_line() {
        let broken = FS.replace("n * tint", "n * missing");
        let e = compile_glsl(VS, &broken, true).unwrap_err();
        assert_eq!((e[0].stage, e[0].line), (Some(1), Some(6)), "{e:?}");
        assert!(e[0].message.contains("missing"));
        // Both stages report their own error.
        let e = compile_glsl("void main() { x = 1.0; }", &broken, true).unwrap_err();
        assert_eq!(e.iter().map(|d| d.stage).collect::<Vec<_>>(), [Some(0), Some(1)]);
        // The vertex shader lacks the varying: a link error belongs to neither.
        let e = compile_glsl("void main() { gl_Position = vec4(0.0); }", FS, true).unwrap_err();
        assert_eq!((e.len(), e[0].stage), (1, None), "{e:?}");
        assert!(compile_glsl("a\0", "", true).is_err());
    }

    #[test]
    fn asm_annotations() {
        let vs = ".vs\n;@ c0 mat4t mvp\n;@ c4 vec4[2] offsets = 1 2 3 4 5 6 7 8\n;@ c9 = 0.5\n\
                  dp4 o0.x, v0, c0\ndp4 o0.y, v0, c1\ndp4 o0.z, v0, c2\ndp4 o0.w, v0, c3\nadd o1, v2, c9\n";
        let fs = ".fs\n;@ s1 noise\ntex o0, v1, s1\n";
        let c = compile_asm(vs, fs).unwrap();
        assert_eq!(c.uniforms[0].registers[0], Some((0, true)));
        assert_eq!(c.uniforms[0].shape.type_name(), "mat4");
        assert_eq!(c.uniforms[1].initial.len(), 8);
        assert_eq!(c.constant_name(0, 2).unwrap(), "mvp.row2");
        assert_eq!(c.constant_name(0, 5).unwrap(), "offsets[1]");
        assert_eq!(c.constant_name(0, 9).unwrap(), "(0.5 0 0 0)");
        assert_eq!(c.attributes.iter().map(|a| a.semantic.unwrap()).collect::<Vec<_>>(), [Semantic::Position, Semantic::Uv]);
        assert_eq!(c.sampler_names[1].as_deref(), Some("noise"));
        assert!(!c.gl_clip);
        assert!(c.export_asm(0).contains(";@ c0 mat4t mvp"));

        let line = |vs: &str| compile_asm(vs, fs).unwrap_err()[0].line;
        for bad in [";@ c0 mat5 m", ";@ c254 mat4 m", ";@ c0 vec2 a = 1", ";@ c0 = x", ";@ s4 t", ";@ what", ";@", ";@ é"] {
            assert_eq!(line(&format!(".vs\nmov o0, v0\n{bad}\n")), Some(3), "{bad}");
        }
        // The stages are not interchangeable.
        assert!(compile_asm(fs, vs).is_err());
    }
}
