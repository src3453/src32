//! Drawing a frame with the emulator's VPU: the same commands a guest sends
//! (spec_VPU.md §11.5), on a worker thread so a slow shader never stalls the
//! window.

use std::cell::RefCell;
use std::path::Path;
use std::rc::Rc;
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

use super::image::Image;
use super::mesh::{Mesh, Vertex};
use super::program::Compiled;
use super::project::{Blend, DepthTest, DrawState, Project};
use super::uniforms;
use crate::devices::vpu::shader::SAMPLERS;
use crate::devices::vpu::vpu::{VPU_DEFAULT_COLOR_BASE, Vpu};

// VRAM: the default targets end below 0x800000 (spec_VPU.md §5.1).
const VERTICES: u32 = 0x80_0000;
const INDICES: u32 = 0xC0_0000;
const TEXTURES: u32 = 0x100_0000;
/// Room for a 1024x1024 RGBA8888 texture with its mipmaps.
const TEXTURE_BYTES: u32 = 0x58_0000;
const VRAM_BYTES: usize = (TEXTURES + SAMPLERS as u32 * TEXTURE_BYTES) as usize;

/// Everything one frame needs.
#[derive(Clone)]
pub struct Job {
    pub program: Arc<Compiled>,
    pub mesh: Arc<Mesh>,
    pub textures: [Arc<Image>; SAMPLERS],
    pub sampler_modes: [u32; SAMPLERS],
    /// The constant registers of both stages.
    pub constants: [Vec<[f32; 4]>; 2],
    pub draw: DrawState,
    /// The approximate WGSL path instead of the bit-exact reference.
    pub gpu: bool,
}

#[derive(Clone, Debug)]
pub struct Frame {
    pub width: usize,
    pub height: usize,
    pub rgba: Vec<u8>,
    /// Estimated VPU cycles of the draw (spec_gpu_timing.md).
    pub cycles: u64,
    /// Host time.
    pub elapsed: Duration,
}

pub struct Renderer {
    vpu: Vpu,
    vram: Rc<RefCell<Vec<u8>>>,
    /// What VRAM and the VPU hold now.
    program: Option<Arc<Compiled>>,
    mesh: Option<Arc<Mesh>>,
    textures: [Option<Arc<Image>>; SAMPLERS],
}

/// `slot` holds `new` already; otherwise it does from now on.
fn unchanged<T>(slot: &mut Option<Arc<T>>, new: &Arc<T>) -> bool {
    let same = slot.as_ref().is_some_and(|old| Arc::ptr_eq(old, new));
    *slot = Some(Arc::clone(new));
    same
}

impl Default for Renderer {
    fn default() -> Self {
        Self::new()
    }
}

impl Renderer {
    pub fn new() -> Self {
        let vram = Rc::new(RefCell::new(vec![0; VRAM_BYTES]));
        Self { vpu: Vpu::new(Rc::clone(&vram)), vram, program: None, mesh: None, textures: Default::default() }
    }

    fn send(&mut self, opcode: u32, payload: &[u32]) {
        self.vpu.push(opcode << 24 | payload.len() as u32);
        payload.iter().for_each(|&w| self.vpu.push(w));
    }

    fn write(&mut self, at: u32, bytes: impl IntoIterator<Item = u8>) {
        let mut vram = self.vram.borrow_mut();
        vram[at as usize..].iter_mut().zip(bytes).for_each(|(d, s)| *d = s);
    }

    pub fn draw(&mut self, job: &Job) -> Result<Frame, String> {
        let start = Instant::now();
        // The status bits are sticky; this frame only wants its own.
        self.vpu.status = 0;
        self.vpu.set_high_resolution(job.draw.high_resolution);
        self.vpu.set_gpu(job.gpu);

        if !unchanged(&mut self.program, &job.program) {
            for (id, stage) in job.program.stages.iter().enumerate() {
                let mut p = vec![id as u32, stage.stage_word, stage.words.len() as u32 / 4];
                p.extend(&stage.words);
                self.send(0x20, &p);
            }
            self.send(0x21, &[0, 1]);
        }
        if !unchanged(&mut self.mesh, &job.mesh) {
            let mesh = &job.mesh;
            self.write(VERTICES, mesh.vertices.iter().flat_map(Vertex::words).flat_map(f32::to_be_bytes));
            self.write(INDICES, mesh.indices.iter().flat_map(|i| i.to_be_bytes()));
        }
        for unit in 0..SAMPLERS {
            let image = &job.textures[unit];
            let base = TEXTURES + unit as u32 * TEXTURE_BYTES;
            if !unchanged(&mut self.textures[unit], image) {
                // Levels follow each other, and RGBA8888 levels are whole words.
                self.write(base, image.levels.iter().flatten().copied());
                self.send(0x26, &[unit as u32, base, 1, image.width, image.height, image.levels.len() as u32]);
            }
            self.send(0x24, &[unit as u32, unit as u32, job.sampler_modes[unit]]);
        }
        let attributes = job.program.attributes.iter().filter_map(|a| Some((a.slot, a.semantic?)));
        let mut layout = vec![Vertex::STRIDE as u32, 0];
        for (slot, semantic) in attributes {
            let (format, offset) = Vertex::attribute_format(semantic);
            layout.extend([u32::from(slot), format, offset]);
            layout[1] += 1;
        }
        self.send(0x23, &layout);
        for (stage, values) in job.constants.iter().enumerate() {
            let mut p = vec![stage as u32, 0, values.len() as u32];
            p.extend(values.iter().flatten().map(|v| v.to_bits()));
            self.send(0x22, &p);
        }

        let d = &job.draw;
        for (id, value) in [
            (2, u32::from(d.cull_back)),
            (3, 1),
            (4, d.depth as u32),
            (5, u32::from(d.depth_write)),
            (7, u32::from(d.rgb888)),
        ] {
            self.send(0x01, &[id, value]);
        }
        // Equations are source factor, destination factor << 4 (spec_VPU.md §11.9).
        let (enable, rgb) = match d.blend {
            Blend::Opaque => (0, 0x01),
            Blend::Alpha => (1, 0x76),
            Blend::Additive => (1, 0x16),
            Blend::Multiply => (1, 0x04),
        };
        self.send(0x27, &[enable, rgb, 0x71, 0]);
        let [r, g, b] = d.clear.map(|c| (c.clamp(0.0, 1.0) * 255.0 + 0.5) as u32);
        self.send(0x04, &[3, r << 24 | g << 16 | b << 8 | 255, 1.0f32.to_bits()]);
        let setup = self.vpu.status;
        let (vertices, indices) = (job.mesh.vertices.len() as u32, job.mesh.indices.len() as u32);
        self.send(0x25, &[VERTICES, vertices, INDICES, indices, 0x100]);
        let cycles = self.vpu.last_draw_cycles();
        // STATUS bits 3 to 5: command, target and FIFO errors.
        if self.vpu.status & 0x38 != 0 {
            // Send everything again next time instead of drawing with half a state.
            (self.program, self.mesh, self.textures) = (None, None, Default::default());
            let what = if setup & 0x38 != 0 { "state commands" } else { "draw" };
            return Err(format!("the VPU rejected the {what} (STATUS {:#x})", self.vpu.status));
        }

        let (width, height) = self.vpu.resolution();
        let base = VPU_DEFAULT_COLOR_BASE as usize;
        let rgba = self.vram.borrow()[base..base + width * height * 4].to_vec();
        Ok(Frame { width, height, rgba, cycles, elapsed: start.elapsed() })
    }
}

/// Loads, compiles and draws a project once, for the command line and tests.
pub fn draw_once(project: &Project, base: &Path, time: f32, gpu: bool) -> Result<(Arc<Compiled>, Frame), String> {
    let program = project.compile().map_err(|errors| {
        let line = |e: &super::program::Diagnostic| {
            let stage = e.stage.map_or("link", |s| super::program::STAGES[s]);
            format!("{stage}:{}: {}", e.line.unwrap_or(0), e.message)
        };
        errors.iter().map(line).collect::<Vec<_>>().join("\n")
    })?;
    let program = Arc::new(program);
    let mut textures = Vec::new();
    for unit in 0..SAMPLERS {
        textures.push(project.load_texture(unit, base)?);
    }
    let job = Job {
        mesh: project.load_mesh(base)?,
        textures: textures.try_into().expect("one per unit"),
        sampler_modes: std::array::from_fn(|i| project.textures[i].sampler_mode()),
        constants: uniforms::constants(&program, &project.uniforms, &project.scene(time, [0.0; 2])),
        draw: project.draw.clone(),
        program: Arc::clone(&program),
        gpu,
    };
    Ok((program, Renderer::new().draw(&job)?))
}

/// The renderer on its own thread. One job runs at a time; the window sends the
/// next one when the last frame has arrived.
pub struct Worker {
    jobs: mpsc::Sender<Job>,
    frames: mpsc::Receiver<Result<Frame, String>>,
    busy: bool,
    stopped: bool,
}

impl Default for Worker {
    fn default() -> Self {
        Self::new()
    }
}

impl Worker {
    pub fn new() -> Self {
        let (jobs, inbox) = mpsc::channel::<Job>();
        let (outbox, frames) = mpsc::channel();
        std::thread::spawn(move || {
            let mut renderer = Renderer::new();
            for job in inbox {
                if outbox.send(renderer.draw(&job)).is_err() {
                    return;
                }
            }
        });
        Self { jobs, frames, busy: false, stopped: false }
    }

    pub fn busy(&self) -> bool {
        self.busy
    }

    pub fn submit(&mut self, job: Job) {
        // A failed send means the thread is gone; `poll` reports it.
        self.busy = true;
        let _ = self.jobs.send(job);
    }

    /// The finished frame, if one arrived since the last call.
    pub fn poll(&mut self) -> Option<Result<Frame, String>> {
        match self.frames.try_recv() {
            Ok(frame) => {
                self.busy = false;
                Some(frame)
            }
            Err(mpsc::TryRecvError::Empty) => None,
            // The thread panicked: say so once. `stopped` keeps further jobs away.
            Err(mpsc::TryRecvError::Disconnected) if self.stopped => None,
            Err(mpsc::TryRecvError::Disconnected) => {
                (self.stopped, self.busy) = (true, true);
                Some(Err("the renderer stopped unexpectedly; restart the studio".into()))
            }
        }
    }
}

// `Job` stores `DepthTest` as the VPU's function number.
const _: () = assert!(DepthTest::Less as u32 == 1 && DepthTest::Always as u32 == 6);

#[cfg(test)]
mod tests {
    use super::super::mesh::MeshKind;
    use super::super::project::{EXAMPLES, Language};
    use super::super::uniforms::Setting;
    use super::*;

    fn pixel(f: &Frame, x: usize, y: usize) -> [u8; 4] {
        f.rgba[(y * f.width + x) * 4..][..4].try_into().unwrap()
    }

    #[test]
    fn every_example_draws_a_picture() {
        for (name, yaml) in EXAMPLES {
            let p = Project::from_yaml(yaml).unwrap();
            let (_, frame) = draw_once(&p, Path::new(""), 1.0, false).unwrap_or_else(|e| panic!("{name}: {e}"));
            let colors: std::collections::HashSet<&[u8]> = frame.rgba.chunks_exact(4).collect();
            assert!(colors.len() > 20, "{name}: {} colors", colors.len());
            assert!(frame.cycles > 10_000, "{name}");
        }
    }

    #[test]
    fn glsl_and_its_exported_asm_draw_the_same_pixels() {
        for (name, yaml) in EXAMPLES {
            let mut p = Project::from_yaml(yaml).unwrap();
            if p.language != Language::Glsl {
                continue;
            }
            let (program, glsl) = draw_once(&p, Path::new(""), 0.5, false).unwrap();
            p.asm.vertex = program.export_asm(0);
            p.asm.fragment = program.export_asm(1);
            p.language = Language::Asm;
            let (_, asm) = draw_once(&p, Path::new(""), 0.5, false).unwrap_or_else(|e| panic!("{name}: {e}"));
            assert!(glsl.rgba == asm.rgba, "{name}");
        }
    }

    fn quad(fragment: &str) -> Project {
        let mut p = Project::default();
        p.mesh.kind = MeshKind::Quad;
        p.glsl.vertex = "attribute vec3 position; attribute vec2 uv; varying vec2 t;\n\
                         void main() { t = uv; gl_Position = vec4(position, 1.0); }"
            .into();
        p.glsl.fragment = format!("precision mediump float; varying vec2 t; {fragment}");
        p
    }

    #[test]
    fn uniforms_fragment_coordinates_and_textures_reach_the_shader() {
        let mut p = quad("uniform vec3 tint; void main() { gl_FragColor = vec4(tint, 1.0); }");
        p.uniforms.insert("tint".into(), Setting::Value(vec![1.0, 0.0, 0.2]));
        let (_, f) = draw_once(&p, Path::new(""), 0.0, false).unwrap();
        assert_eq!((f.width, f.height, pixel(&f, 160, 120)), (320, 240, [255, 0, 51, 255]));

        // gl_FragCoord starts at the lower left, texture rows at the top.
        let p = quad("uniform vec2 resolution; void main() { gl_FragColor = vec4(gl_FragCoord.xy / resolution, t.y, 1.0); }");
        let (_, f) = draw_once(&p, Path::new(""), 0.0, false).unwrap();
        let [r, g, b, _] = pixel(&f, 319, 0);
        assert!(r > 250 && g > 250 && b < 5);

        let mut p = quad("uniform sampler2D image; void main() { gl_FragColor = texture2D(image, t); }");
        p.textures[0].pattern = super::super::image::Pattern::UvGrid;
        p.draw.high_resolution = true;
        let (_, f) = draw_once(&p, Path::new(""), 0.0, false).unwrap();
        assert_eq!((f.width, f.height), (640, 480));
        let [r, g, ..] = pixel(&f, 50, 450);
        assert!(r < 60 && g > 220, "{r} {g}");
    }

    #[test]
    fn one_renderer_follows_changes() {
        let mut p = quad("void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 0.5); }");
        let mut renderer = Renderer::new();
        let textures: [Arc<Image>; SAMPLERS] = std::array::from_fn(|u| p.load_texture(u, Path::new("")).unwrap());
        let mut draw = |p: &Project| {
            let program = Arc::new(p.compile().unwrap());
            let constants = uniforms::constants(&program, &p.uniforms, &p.scene(0.0, [0.0; 2]));
            let job = Job {
                mesh: p.load_mesh(Path::new("")).unwrap(),
                textures: textures.clone(),
                sampler_modes: [0; SAMPLERS],
                constants,
                draw: p.draw.clone(),
                program,
                gpu: false,
            };
            pixel(&renderer.draw(&job).unwrap(), 5, 5)
        };
        p.draw.clear = [0.0, 0.0, 1.0];
        assert_eq!(draw(&p), [255, 0, 0, 128]);
        p.draw.blend = Blend::Alpha;
        assert_eq!(draw(&p), [128, 0, 127, 255]);
        p.mesh.kind = MeshKind::Sphere; // clip space position: the corner stays clear
        assert_eq!(draw(&p), [0, 0, 255, 255]);
    }
}
