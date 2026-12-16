//! The screens of VPU Shader Studio (doc/vpu_shader_studio.md): sources on the
//! left, the assembly they become in the middle, the picture and its inputs on
//! the right.

mod browser;
mod editor;

use std::path::{Path, PathBuf};
use std::sync::Arc;

use browser::{Browser, Choice};
use cpt32::devices::vpu::shader::{Bank, SAMPLERS};
use cpt32::vpu_studio::image::{Image, Pattern};
use cpt32::vpu_studio::mesh::{Mesh, MeshKind};
use cpt32::vpu_studio::program::{Compiled, Diagnostic, Scalar, Semantic, Uniform};
use cpt32::vpu_studio::project::{
    Blend, DepthTest, EXAMPLES, Filter, Language, MeshChoice, Project, Sources, TextureChoice, View, Wrap,
};
use cpt32::vpu_studio::render::{Frame, Job, Worker};
use cpt32::vpu_studio::uniforms::{self, SOURCES, Setting};
use editor::Editor;
use imgui::{
    ColorEditFlags, Condition, Drag, Key, MouseButton, StyleColor, StyleVar, TableColumnFlags, TableColumnSetup, TableFlags, TextureId,
    Ui, WindowFlags,
};

const ERROR: [f32; 4] = [1.0, 0.52, 0.46, 1.0];
const CLOCK: f64 = 48e6;

/// What the window shows as images: the picture and the four textures.
#[derive(Clone, Copy)]
pub struct Textures {
    pub picture: TextureId,
    pub units: [TextureId; SAMPLERS],
}

/// Something that replaces the project or sources, done after asking when
/// changes would be lost.
#[derive(Clone)]
enum Action {
    Load(usize),
    Open(PathBuf),
    EditAsAsm,
    Quit,
}

#[derive(Clone, Copy)]
enum Purpose {
    Open,
    Save,
    Mesh,
    Texture(usize),
}

#[derive(Clone, Copy, PartialEq)]
enum Panel {
    Uniforms,
    Textures,
    Mesh,
    View,
}

pub struct App {
    project: Project,
    saved: Project,
    path: Option<PathBuf>,
    /// Counts replaced sources, so that the editors start anew.
    revision: usize,
    stage: usize,
    editors: [Editor; 2],

    compiled_from: Option<(Language, bool, Sources)>,
    /// The last program that compiled; it stays on screen while a source has errors.
    program: Option<Arc<Compiled>>,
    errors: Vec<Diagnostic>,

    mesh_from: Option<(MeshChoice, PathBuf)>,
    mesh: Arc<Mesh>,
    mesh_error: Option<String>,
    textures_from: [Option<(Pattern, String, PathBuf)>; SAMPLERS],
    textures: [Arc<Image>; SAMPLERS],
    texture_errors: [Option<String>; SAMPLERS],
    texture_uploads: [bool; SAMPLERS],

    worker: Worker,
    submitted: Option<Job>,
    frame: Option<Frame>,
    frame_upload: bool,
    frame_error: Option<String>,
    gpu: bool,
    playing: bool,
    time: f32,
    mouse: [f32; 2],

    panel: Panel,
    unit: usize,
    browser: Option<(Purpose, Browser)>,
    /// Waits for the answer about unsaved changes, or for the save before it.
    pending: Option<Action>,
    message: Option<String>,
    pub quit: bool,
}

fn same_job(a: &Job, b: &Job) -> bool {
    Arc::ptr_eq(&a.program, &b.program)
        && Arc::ptr_eq(&a.mesh, &b.mesh)
        && a.textures.iter().zip(&b.textures).all(|(a, b)| Arc::ptr_eq(a, b))
        && a.sampler_modes == b.sampler_modes
        && a.constants == b.constants
        && a.draw == b.draw
        && a.gpu == b.gpu
}

/// A combo box over a fixed list.
fn choose<T: Copy + PartialEq>(ui: &Ui, label: &str, value: &mut T, all: &[(T, &str)]) {
    let current = all.iter().find(|(v, _)| v == value).map_or("", |(_, l)| *l);
    if let Some(_combo) = ui.begin_combo(label, current) {
        for (v, name) in all {
            if ui.selectable_config(*name).selected(v == value).build() {
                *value = *v;
            }
        }
    }
}

/// A button that looks pressed while `on`.
fn toggle(ui: &Ui, label: &str, on: bool) -> bool {
    let pressed = [StyleColor::Button, StyleColor::ButtonHovered, StyleColor::ButtonActive];
    let _colors = on.then(|| pressed.map(|c| ui.push_style_color(c, [0.16, 0.43, 0.72, 1.0])));
    ui.button(label)
}

impl App {
    pub fn new() -> Self {
        let project = Project::from_yaml(EXAMPLES[0].1).expect("examples are valid");
        let white = Arc::new(Pattern::White.build());
        Self {
            saved: project.clone(),
            project,
            path: None,
            revision: 0,
            stage: 1,
            editors: Default::default(),
            compiled_from: None,
            program: None,
            errors: Vec::new(),
            mesh_from: None,
            mesh: Arc::default(),
            mesh_error: None,
            textures_from: Default::default(),
            textures: std::array::from_fn(|_| Arc::clone(&white)),
            texture_errors: Default::default(),
            texture_uploads: [false; SAMPLERS],
            worker: Worker::new(),
            submitted: None,
            frame: None,
            frame_upload: false,
            frame_error: None,
            gpu: false,
            playing: true,
            time: 0.0,
            mouse: [0.0; 2],
            panel: Panel::Uniforms,
            unit: 0,
            browser: None,
            pending: None,
            message: None,
            quit: false,
        }
    }

    fn base(&self) -> PathBuf {
        Project::base(self.path.as_deref())
    }

    /// Turning the camera is no change worth saving.
    fn modified(&self) -> bool {
        Project { view: self.saved.view.clone(), ..self.project.clone() } != self.saved
    }

    pub fn title(&self) -> String {
        let name = self.path.as_deref().and_then(Path::file_name).map_or("untitled".into(), |n| n.to_string_lossy());
        format!("{name}{} - VPU Shader Studio", if self.modified() { " *" } else { "" })
    }

    fn replace(&mut self, project: Project, path: Option<PathBuf>) {
        self.saved = project.clone();
        self.project = project;
        self.path = path;
        self.program = None;
        self.compiled_from = None;
        self.frame_error = None;
        self.time = 0.0;
        self.revision += 1;
    }

    pub fn open(&mut self, path: &Path) {
        match Project::open(path) {
            Ok(project) => self.replace(project, Some(path.to_path_buf())),
            Err(error) => self.message = Some(error),
        }
    }

    fn request(&mut self, action: Action) {
        let loses = match action {
            Action::EditAsAsm => !self.project.asm.vertex.is_empty() || !self.project.asm.fragment.is_empty(),
            _ => self.modified(),
        };
        if loses { self.pending = Some(action) } else { self.perform(action) }
    }

    fn perform(&mut self, action: Action) {
        match action {
            Action::Load(index) => match Project::from_yaml(EXAMPLES[index].1) {
                Ok(project) => self.replace(project, None),
                Err(error) => self.message = Some(error),
            },
            Action::Open(path) => self.open(&path),
            Action::EditAsAsm => self.edit_as_asm(),
            Action::Quit => self.quit = true,
        }
    }

    pub fn request_quit(&mut self) {
        self.request(Action::Quit);
    }

    fn edit_as_asm(&mut self) {
        let Some(program) = self.program.clone().filter(|_| self.errors.is_empty()) else { return };
        self.project.asm = Sources { vertex: program.export_asm(0), fragment: program.export_asm(1) };
        self.project.language = Language::Asm;
        self.revision += 1;
    }

    fn set_language(&mut self, language: Language) {
        if self.project.language == language {
            return;
        }
        let empty = |s: &Sources| s.vertex.trim().is_empty() && s.fragment.trim().is_empty();
        if language == Language::Asm && empty(&self.project.asm) {
            self.edit_as_asm();
        }
        if language == Language::Glsl && empty(&self.project.glsl) {
            // Something that draws to start from.
            self.project.glsl = Project::from_yaml(EXAMPLES[0].1).expect("examples are valid").glsl;
        }
        self.project.language = language;
        self.revision += 1;
    }

    fn save_to(&mut self, path: &Path) -> bool {
        let mut project = self.project.clone();
        project.relocate(&self.base(), &Project::base(Some(path)));
        match project.save(path) {
            Ok(()) => {
                self.saved = project.clone();
                self.project = project;
                self.path = Some(path.to_path_buf());
                true
            }
            Err(error) => {
                self.message = Some(error);
                false
            }
        }
    }

    fn save(&mut self) {
        match self.path.clone() {
            Some(path) => {
                if self.save_to(&path)
                    && let Some(action) = self.pending.take()
                {
                    self.perform(action);
                }
            }
            None => self.browse(Purpose::Save),
        }
    }

    fn browse(&mut self, purpose: Purpose) {
        let base = self.base();
        let near = |file: &str| if file.is_empty() { base.join(".") } else { base.join(file) };
        let browser = match purpose {
            Purpose::Open => Browser::new(&near(""), &["yaml", "yml"], false),
            Purpose::Save => Browser::new(&self.path.clone().unwrap_or_else(|| near("shader.yaml")), &["yaml", "yml"], true),
            Purpose::Mesh => Browser::new(&near(&self.project.mesh.path), &["obj"], false),
            Purpose::Texture(unit) => Browser::new(&near(&self.project.textures[unit].path), &["png"], false),
        };
        self.browser = Some((purpose, browser));
    }

    /// `path` as the project file should name it.
    fn relative(&self, path: &Path) -> String {
        cpt32::vpu_studio::project::relative(path, &self.base())
    }

    fn use_mesh(&mut self, path: &Path) {
        self.project.mesh = MeshChoice { kind: MeshKind::File, path: self.relative(path) };
    }

    fn use_texture(&mut self, unit: usize, path: &Path) {
        let path = self.relative(path);
        let texture = &mut self.project.textures[unit];
        (texture.pattern, texture.path) = (Pattern::File, path);
    }

    pub fn dropped_file(&mut self, path: &Path) {
        let extension = path.extension().map(|e| e.to_string_lossy().to_lowercase()).unwrap_or_default();
        let source = match extension.as_str() {
            "yaml" | "yml" => return self.request(Action::Open(path.to_path_buf())),
            "obj" => return self.use_mesh(path),
            "png" => {
                self.panel = Panel::Textures;
                return self.use_texture(self.unit, path);
            }
            "vert" => (Language::Glsl, 0),
            "frag" => (Language::Glsl, 1),
            "glsl" => (Language::Glsl, self.stage),
            "vsh" => (Language::Asm, 0),
            "fsh" => (Language::Asm, 1),
            _ => {
                self.message = Some(format!("{}: drop a .yaml, .obj, .png, .glsl, .vert, .frag, .vsh or .fsh file", path.display()));
                return;
            }
        };
        match std::fs::read_to_string(path) {
            Ok(text) => {
                self.set_language(source.0);
                self.stage = source.1;
                *self.project.sources_mut().stage_mut(source.1) = text.replace("\r\n", "\n");
                self.revision += 1;
            }
            Err(error) => self.message = Some(format!("{}: {error}", path.display())),
        }
    }

    /// Compiles, loads and draws whatever changed. Call before `draw`.
    pub fn update(&mut self, elapsed: f32) {
        let key = (self.project.language, self.project.vsi2, self.project.sources());
        if self.compiled_from.as_ref().is_none_or(|(l, v, s)| (*l, *v, s) != key) {
            self.compiled_from = Some((key.0, key.1, key.2.clone()));
            match self.project.compile() {
                Ok(program) => {
                    self.program = Some(Arc::new(program));
                    self.errors.clear();
                }
                Err(errors) => self.errors = errors,
            }
        }

        let base = self.base();
        let key = (self.project.mesh.clone(), base.clone());
        if self.mesh_from.as_ref() != Some(&key) {
            self.mesh_from = Some(key);
            match self.project.load_mesh(&base) {
                Ok(mesh) => (self.mesh, self.mesh_error) = (mesh, None),
                Err(error) => self.mesh_error = Some(error),
            }
        }
        for unit in 0..SAMPLERS {
            let t = &self.project.textures[unit];
            let key = (t.pattern, t.path.clone(), base.clone());
            if self.textures_from[unit].as_ref() == Some(&key) {
                continue;
            }
            self.textures_from[unit] = Some(key);
            match self.project.load_texture(unit, &base) {
                Ok(image) => {
                    (self.textures[unit], self.texture_errors[unit]) = (image, None);
                    self.texture_uploads[unit] = true;
                }
                Err(error) => self.texture_errors[unit] = Some(error),
            }
        }

        match self.worker.poll() {
            Some(Ok(frame)) => {
                self.frame = Some(frame);
                self.frame_upload = true;
                self.frame_error = None;
            }
            Some(Err(error)) => self.frame_error = Some(error),
            None => {}
        }
        if self.playing {
            self.time += elapsed;
        }
        if self.worker.busy() {
            return;
        }
        let Some(program) = &self.program else { return };
        let scene = self.project.scene(self.time, self.mouse);
        let job = Job {
            constants: uniforms::constants(program, &self.project.uniforms, &scene),
            program: Arc::clone(program),
            mesh: Arc::clone(&self.mesh),
            textures: self.textures.clone(),
            sampler_modes: std::array::from_fn(|i| self.project.textures[i].sampler_mode()),
            draw: self.project.draw.clone(),
            gpu: self.gpu,
        };
        if self.submitted.as_ref().is_none_or(|old| !same_job(old, &job)) {
            self.submitted = Some(job.clone());
            self.worker.submit(job);
        }
    }

    /// The picture, once after each new one.
    pub fn new_frame(&mut self) -> Option<&Frame> {
        std::mem::take(&mut self.frame_upload).then_some(self.frame.as_ref()).flatten()
    }

    /// The image of a texture unit, once after it changed.
    pub fn new_texture(&mut self, unit: usize) -> Option<Arc<Image>> {
        std::mem::take(&mut self.texture_uploads[unit]).then(|| Arc::clone(&self.textures[unit]))
    }

    pub fn draw(&mut self, ui: &Ui, images: &Textures) {
        self.shortcuts(ui);
        let _no_round = ui.push_style_var(StyleVar::WindowRounding(0.0));
        ui.window("studio")
            .position([0.0; 2], Condition::Always)
            .size(ui.io().display_size, Condition::Always)
            .flags(WindowFlags::NO_DECORATION | WindowFlags::NO_MOVE | WindowFlags::NO_BRING_TO_FRONT_ON_FOCUS | WindowFlags::MENU_BAR)
            .build(|| {
                self.menu(ui);
                let flags = TableFlags::RESIZABLE | TableFlags::BORDERS_INNER_V;
                let Some(_table) = ui.begin_table_with_flags("columns", 3, flags) else { return };
                for (name, weight) in [("source", 0.36), ("assembly", 0.3), ("picture", 0.34)] {
                    ui.table_setup_column_with(TableColumnSetup {
                        flags: TableColumnFlags::WIDTH_STRETCH,
                        init_width_or_weight: weight,
                        ..TableColumnSetup::new(name)
                    });
                }
                ui.table_next_column();
                self.source_column(ui);
                ui.table_next_column();
                self.assembly_column(ui);
                ui.table_next_column();
                self.picture_column(ui, images);
            });
        self.dialogs(ui);
    }

    fn shortcuts(&mut self, ui: &Ui) {
        if !ui.io().key_ctrl || self.browser.is_some() || self.pending.is_some() || self.message.is_some() {
            return;
        }
        if ui.is_key_pressed_no_repeat(Key::S) {
            if ui.io().key_shift { self.browse(Purpose::Save) } else { self.save() }
        }
        if ui.is_key_pressed_no_repeat(Key::O) {
            self.browse(Purpose::Open);
        }
    }

    fn menu(&mut self, ui: &Ui) {
        let Some(_bar) = ui.begin_menu_bar() else { return };
        if let Some(_menu) = ui.begin_menu("File") {
            if ui.menu_item_config("Open...").shortcut("Ctrl+O").build() {
                self.browse(Purpose::Open);
            }
            if ui.menu_item_config("Save").shortcut("Ctrl+S").build() {
                self.save();
            }
            if ui.menu_item_config("Save as...").shortcut("Ctrl+Shift+S").build() {
                self.browse(Purpose::Save);
            }
            ui.separator();
            if ui.menu_item("Quit") {
                self.request_quit();
            }
        }
        if let Some(_menu) = ui.begin_menu("Examples") {
            for (index, (name, _)) in EXAMPLES.iter().enumerate() {
                if ui.menu_item(name) {
                    self.request(Action::Load(index));
                }
            }
        }
        ui.text_disabled(self.title().trim_end_matches(" - VPU Shader Studio"));
    }

    fn stage_buttons(&mut self, ui: &Ui) {
        for (stage, label) in ["Vertex", "Fragment"].into_iter().enumerate() {
            if stage > 0 {
                ui.same_line();
            }
            let bad = self.errors.iter().any(|e| e.stage == Some(stage));
            let _color = bad.then(|| ui.push_style_color(StyleColor::Text, ERROR));
            if toggle(ui, label, self.stage == stage) {
                self.stage = stage;
            }
        }
    }

    fn source_column(&mut self, ui: &Ui) {
        let _id = ui.push_id("source");
        self.stage_buttons(ui);
        ui.same_line_with_spacing(0.0, 24.0);
        for (language, label) in [(Language::Glsl, "GLSL"), (Language::Asm, "VSI ASM")] {
            if toggle(ui, label, self.project.language == language) {
                self.set_language(language);
            }
            ui.same_line();
        }
        if self.project.language == Language::Glsl {
            ui.checkbox("Allow VSIv2", &mut self.project.vsi2);
            if ui.is_item_hovered() {
                ui.tooltip_text("Use VSIv2 when a stage has control flow or does not fit VSIv1");
            }
        } else {
            ui.text_disabled("VSIv2: .vs vsi2 / .fs vsi2");
        }

        let stage = self.stage;
        let errors: Vec<(usize, &str)> =
            self.errors.iter().filter(|e| e.stage == Some(stage)).filter_map(|e| Some((e.line?, e.message.as_str()))).collect();
        let below = if self.errors.is_empty() { 1.0 } else { self.errors.len().min(5) as f32 + 0.6 };
        let height = ui.content_region_avail()[1] - below * ui.text_line_height_with_spacing() - 8.0;
        let _editor = ui.push_id(format!("{}-{stage}", self.revision));
        let language = self.project.language;
        let text = self.project.sources_mut().stage_mut(stage);
        self.editors[stage].draw(ui, text, language, &errors, [0.0, height]);

        let mut jump = None;
        ui.child_window("errors").build(|| {
            if self.errors.is_empty() {
                ui.text_disabled("Compiled");
            }
            let _color = ui.push_style_color(StyleColor::Text, ERROR);
            for (n, e) in self.errors.iter().enumerate() {
                let stage = e.stage.map_or("Link", |s| ["Vertex", "Fragment"][s]);
                let line = e.line.map(|l| format!(" {l}")).unwrap_or_default();
                let _id = ui.push_id_usize(n);
                if ui.selectable(format!("{stage}{line}: {}", e.message)) {
                    jump = e.stage.map(|s| (s, e.line.unwrap_or(1)));
                }
            }
        });
        if let Some((stage, line)) = jump {
            self.stage = stage;
            self.editors[stage].go_to_line(self.project.sources().stage(stage), line);
        }
    }

    fn assembly_column(&mut self, ui: &Ui) {
        let _id = ui.push_id("assembly");
        self.stage_buttons(ui);
        ui.same_line_with_spacing(0.0, 24.0);
        let Some(program) = self.program.clone() else {
            ui.text_disabled("No program yet");
            return;
        };
        let stage = self.stage;
        if ui.button("Copy") {
            ui.set_clipboard_text(program.export_asm(stage));
        }
        if ui.is_item_hovered() {
            ui.tooltip_text("Copy this stage as assembly source");
        }
        if self.project.language == Language::Glsl {
            ui.same_line();
            ui.disabled(!self.errors.is_empty(), || {
                if ui.button("Edit as ASM") {
                    self.request(Action::EditAsAsm);
                }
            });
            if ui.is_item_hovered() {
                ui.tooltip_text("Continue from this assembly in the VSI ASM editor");
            }
        }

        let code = &program.stages[stage];
        ui.text(format!(
            "VSIv{}   {}/{} instructions   {} constants   {} temps",
            code.program.isa,
            code.program.code.len(),
            code.instruction_limit(),
            code.registers_used(Bank::Const),
            code.registers_used(Bank::Temp),
        ));
        if !self.errors.is_empty() {
            ui.text_colored(ERROR, "From before the errors");
        }
        let background = ui.push_style_color(StyleColor::ChildBg, [0.075, 0.085, 0.105, 1.0]);
        ui.child_window("listing").horizontal_scrollbar(true).build(|| {
            let space = ui.calc_text_size(" ")[0];
            let height = ui.text_line_height();
            let listing = program.listing(stage);
            let notes = listing.iter().map(|(t, _)| t.chars().count()).max().unwrap_or(0) as f32 + 2.0;
            let inputs: Vec<String> = if stage == 0 {
                program.attributes.iter().map(|a| format!("v{} {}", a.slot, a.name)).collect()
            } else {
                Vec::new()
            };
            if !inputs.is_empty() {
                ui.text_disabled(format!("inputs: {}", inputs.join(", ")));
            }
            for (n, (text, note)) in listing.iter().enumerate() {
                let [x, y] = ui.cursor_screen_pos();
                // `draw_line` takes the draw list too, and only one may exist.
                ui.get_window_draw_list().add_text([x, y], [0.4, 0.44, 0.5, 1.0], format!("{n:>3}"));
                let left = x + space * 5.0;
                editor::draw_line(ui, [left, y], text, &editor::highlight(text, Language::Asm, &mut false));
                ui.get_window_draw_list().add_text([left + notes * space, y], editor::Class::Comment.color(), note);
                ui.dummy([space * (5.0 + notes) + ui.calc_text_size(note)[0], height - ui.clone_style().item_spacing[1]]);
            }
        });
        background.pop();
    }

    fn picture_column(&mut self, ui: &Ui, images: &Textures) {
        let _id = ui.push_id("picture");
        if ui.button(if self.playing { "Pause" } else { "Play" }) {
            self.playing = !self.playing;
        }
        ui.same_line();
        if ui.button("Restart") {
            self.time = 0.0;
        }
        ui.same_line();
        ui.text(format!("{:.2} s", self.time));
        ui.same_line_with_spacing(0.0, 16.0);
        ui.checkbox("GPU", &mut self.gpu);
        if ui.is_item_hovered() {
            ui.tooltip_text("Draw on the host GPU: faster, but not bit-exact");
        }

        let [w, h] = self.project.draw.resolution().map(|n| n as f32);
        let avail = ui.content_region_avail();
        let width = avail[0].min(avail[1] * 0.6 * w / h).max(32.0);
        let size = [width, width * h / w];
        let corner = ui.cursor_screen_pos();
        if self.frame.is_some() {
            imgui::Image::new(images.picture, size).build(ui);
            ui.set_cursor_screen_pos(corner);
        }
        ui.invisible_button("orbit", size);
        self.orbit(ui, corner, size, [w, h]);

        match (&self.frame_error, &self.frame) {
            (Some(error), _) => ui.text_colored(ERROR, error),
            (None, Some(f)) => ui.text_disabled(format!(
                "{}x{}  {} VPU cycles ({:.0} fps)  host {:.1} ms",
                f.width,
                f.height,
                f.cycles,
                CLOCK / f.cycles.max(1) as f64,
                f.elapsed.as_secs_f64() * 1000.0
            )),
            (None, None) => ui.text_disabled("Drawing..."),
        }

        for (panel, label) in
            [(Panel::Uniforms, "Uniforms"), (Panel::Textures, "Textures"), (Panel::Mesh, "Mesh & state"), (Panel::View, "View")]
        {
            if panel != Panel::Uniforms {
                ui.same_line();
            }
            if toggle(ui, label, self.panel == panel) {
                self.panel = panel;
            }
        }
        ui.child_window("inputs").border(true).build(|| match self.panel {
            Panel::Uniforms => self.uniform_panel(ui),
            Panel::Textures => self.texture_panel(ui, images),
            Panel::Mesh => self.mesh_panel(ui),
            Panel::View => self.view_panel(ui),
        });
    }

    /// Dragging turns the camera, with the right button the light; the wheel zooms.
    fn orbit(&mut self, ui: &Ui, corner: [f32; 2], size: [f32; 2], resolution: [f32; 2]) {
        let hovered = ui.is_item_hovered();
        let view = &mut self.project.view;
        let [dx, dy] = ui.io().mouse_delta;
        if ui.is_item_active() && ui.is_mouse_dragging(MouseButton::Left) {
            view.yaw = (view.yaw - dx * 0.5).rem_euclid(360.0);
            view.pitch = (view.pitch + dy * 0.5).clamp(-89.0, 89.0);
        }
        if hovered {
            if ui.is_mouse_dragging(MouseButton::Right) {
                view.light_yaw = (view.light_yaw + dx * 0.5).rem_euclid(360.0);
                view.light_pitch = (view.light_pitch - dy * 0.5).clamp(-89.0, 89.0);
            }
            view.distance = (view.distance * 0.9f32.powf(ui.io().mouse_wheel)).clamp(0.2, 50.0);
            let [x, y] = ui.io().mouse_pos;
            self.mouse = [(x - corner[0]) / size[0] * resolution[0], (1.0 - (y - corner[1]) / size[1]) * resolution[1]];
        }
    }

    fn uniform_panel(&mut self, ui: &Ui) {
        let Some(program) = self.program.clone() else { return };
        if program.uniforms.is_empty() {
            ui.text_disabled("The shaders use no uniforms.");
        }
        for u in &program.uniforms {
            let _id = ui.push_id(&u.name);
            ui.text(&u.name);
            ui.same_line();
            ui.text_disabled(u.shape.type_name());
            if self.project.uniforms.contains_key(&u.name) {
                ui.same_line();
                if ui.small_button("Reset") {
                    self.project.uniforms.remove(&u.name);
                }
            }
            let mut setting = uniforms::setting(u, &self.project.uniforms);
            let before = setting.clone();
            let sources: Vec<_> = SOURCES.iter().filter(|(s, ..)| s.fits(&u.shape)).collect();
            if !sources.is_empty() {
                let preview = match &setting {
                    Setting::Source(s) => s.label(),
                    Setting::Value(_) => "value",
                };
                ui.set_next_item_width(-1.0);
                if let Some(_combo) = ui.begin_combo("##from", preview) {
                    if ui.selectable_config("value").selected(matches!(setting, Setting::Value(_))).build()
                        && matches!(setting, Setting::Source(_))
                    {
                        setting = Setting::Value(uniforms::default_value(u));
                    }
                    for (source, label, _) in sources {
                        if ui.selectable_config(*label).selected(setting == Setting::Source(*source)).build() {
                            setting = Setting::Source(*source);
                        }
                    }
                }
            }
            if let Setting::Value(values) = &mut setting {
                value_editor(ui, u, values);
            }
            if setting != before {
                self.project.uniforms.insert(u.name.clone(), setting);
            }
            ui.separator();
        }
    }

    fn texture_panel(&mut self, ui: &Ui, images: &Textures) {
        let mut browse = None;
        for unit in 0..SAMPLERS {
            let _id = ui.push_id_usize(unit);
            let name = self.program.as_ref().and_then(|p| p.sampler_names[unit].clone());
            if ui.radio_button_bool(format!("Unit {unit}"), self.unit == unit) {
                self.unit = unit;
            }
            if ui.is_item_hovered() {
                ui.tooltip_text("A dropped PNG file goes to the selected unit");
            }
            ui.same_line();
            match name {
                Some(name) => ui.text_colored(editor::Class::Type.color(), name),
                None => ui.text_disabled("unused"),
            }
            imgui::Image::new(images.units[unit], [72.0, 72.0]).build(ui);
            ui.same_line();
            ui.group(|| {
                let TextureChoice { pattern, wrap, filter, path } = &mut self.project.textures[unit];
                let _width = ui.push_item_width(160.0);
                let before = *pattern;
                choose(ui, "Image", pattern, &Pattern::ALL);
                if *pattern == Pattern::File {
                    let chosen = before != Pattern::File && path.is_empty();
                    ui.same_line();
                    if ui.button("Choose...") || chosen {
                        browse = Some(unit);
                    }
                }
                choose(ui, "Wrap", wrap, &[(Wrap::Repeat, "Repeat"), (Wrap::Clamp, "Clamp"), (Wrap::Mirror, "Mirror")]);
                let filters = [(Filter::Nearest, "Nearest"), (Filter::Bilinear, "Bilinear"), (Filter::Trilinear, "Trilinear")];
                choose(ui, "Filter", filter, &filters);
                if *pattern == Pattern::File && !path.is_empty() {
                    ui.text_disabled(path);
                }
            });
            if let Some(error) = &self.texture_errors[unit] {
                ui.text_colored(ERROR, error);
            }
            ui.separator();
        }
        if let Some(unit) = browse {
            self.browse(Purpose::Texture(unit));
        }
    }

    fn mesh_panel(&mut self, ui: &Ui) {
        let mut browse = false;
        {
            let _width = ui.push_item_width(180.0);
            let mesh = &mut self.project.mesh;
            let before = mesh.kind;
            choose(ui, "Mesh", &mut mesh.kind, &MeshKind::ALL);
            if mesh.kind == MeshKind::File {
                ui.same_line();
                browse = ui.button("Choose...") || (before != MeshKind::File && mesh.path.is_empty());
                if !mesh.path.is_empty() {
                    ui.text_disabled(&mesh.path);
                }
            }
            if let Some(error) = &self.mesh_error {
                ui.text_colored(ERROR, error);
            }
            ui.text_disabled(format!("{} vertices, {} triangles", self.mesh.vertices.len(), self.mesh.indices.len() / 3));
            if let Some(program) = &self.program {
                for a in program.attributes.iter().filter(|a| a.semantic.is_none()) {
                    let known: Vec<_> = Semantic::ALL.iter().map(|(_, n)| *n).collect();
                    ui.text_wrapped(format!("Attribute {} gets zeros; meshes have {}.", a.name, known.join(", ")));
                }
            }
            ui.separator();

            let draw = &mut self.project.draw;
            ui.checkbox("640 x 480", &mut draw.high_resolution);
            ui.same_line();
            ui.checkbox("RGB888", &mut draw.rgb888);
            ui.checkbox("Cull back faces", &mut draw.cull_back);
            ui.same_line();
            ui.checkbox("Write depth", &mut draw.depth_write);
            let tests = [
                (DepthTest::Never, "Never"),
                (DepthTest::Less, "Less"),
                (DepthTest::LessEqual, "Less or equal"),
                (DepthTest::Equal, "Equal"),
                (DepthTest::GreaterEqual, "Greater or equal"),
                (DepthTest::Greater, "Greater"),
                (DepthTest::Always, "Always"),
            ];
            choose(ui, "Depth test", &mut draw.depth, &tests);
            let blends = [
                (Blend::Opaque, "Opaque"),
                (Blend::Alpha, "Alpha"),
                (Blend::Additive, "Additive"),
                (Blend::Multiply, "Multiply"),
            ];
            choose(ui, "Blend", &mut draw.blend, &blends);
            ui.color_edit3("Background", &mut draw.clear);
        }
        if browse {
            self.browse(Purpose::Mesh);
        }
    }

    fn view_panel(&mut self, ui: &Ui) {
        let _width = ui.push_item_width(200.0);
        let v = &mut self.project.view;
        let drag = |label: &str, value: &mut f32, speed: f32, min: f32, max: f32| {
            Drag::new(label).speed(speed).range(min, max).display_format("%.2f").build(ui, value);
        };
        drag("Camera yaw", &mut v.yaw, 0.5, 0.0, 360.0);
        drag("Camera pitch", &mut v.pitch, 0.5, -89.0, 89.0);
        drag("Distance", &mut v.distance, 0.02, 0.2, 50.0);
        drag("Field of view", &mut v.fov, 0.2, 5.0, 150.0);
        Drag::new("Target").speed(0.01).display_format("%.2f").build_array(ui, &mut v.target);
        drag("Light yaw", &mut v.light_yaw, 0.5, 0.0, 360.0);
        drag("Light pitch", &mut v.light_pitch, 0.5, -89.0, 89.0);
        drag("Spin (degrees/s)", &mut v.spin, 0.5, -720.0, 720.0);
        if ui.button("Reset view") {
            *v = View::default();
        }
        ui.text_wrapped("In the picture: drag to turn the camera, drag with the right button to move the light, wheel to zoom.");
    }

    fn dialogs(&mut self, ui: &Ui) {
        // One at a time; a save that answers the question about changes comes before it.
        let title = if self.message.is_some() {
            "Error###dialog"
        } else if let Some((purpose, _)) = &self.browser {
            match purpose {
                Purpose::Open => "Open project###dialog",
                Purpose::Save => "Save project###dialog",
                Purpose::Mesh => "Choose an OBJ mesh###dialog",
                Purpose::Texture(_) => "Choose a PNG image###dialog",
            }
        } else if self.pending.is_some() {
            "Unsaved changes###dialog"
        } else {
            return;
        };
        ui.open_popup(title);
        let center = ui.io().display_size.map(|n| n * 0.5);
        unsafe {
            imgui::sys::igSetNextWindowPos(center.into(), imgui::sys::ImGuiCond_Appearing as i32, [0.5, 0.5].into());
        }
        let Some(_popup) = ui.modal_popup_config(title).always_auto_resize(true).save_settings(false).begin_popup() else { return };
        if let Some(message) = &self.message {
            ui.text(message);
            if ui.button_with_size("OK", [100.0, 0.0]) || ui.is_key_pressed(Key::Escape) {
                self.message = None;
                ui.close_current_popup();
            }
        } else if let Some((purpose, browser)) = &mut self.browser {
            let purpose = *purpose;
            match browser.draw(ui) {
                Choice::Pending => {}
                Choice::Cancelled => {
                    self.browser = None;
                    ui.close_current_popup();
                }
                Choice::Chosen(path) => {
                    self.browser = None;
                    ui.close_current_popup();
                    match purpose {
                        Purpose::Open => self.request(Action::Open(path)),
                        Purpose::Mesh => self.use_mesh(&path),
                        Purpose::Texture(unit) => self.use_texture(unit, &path),
                        Purpose::Save => {
                            if self.save_to(&path)
                                && let Some(action) = self.pending.take()
                            {
                                self.perform(action);
                            }
                        }
                    }
                }
            }
        } else if let Some(action) = self.pending.clone() {
            let convert = matches!(action, Action::EditAsAsm);
            ui.text(if convert {
                "The project has VSI assembly already. Replace it with the compiled GLSL?"
            } else {
                "The project has changes that are not saved."
            });
            if !convert && ui.button_with_size("Save", [100.0, 0.0]) {
                self.save();
                if self.pending.is_none() {
                    ui.close_current_popup();
                }
            }
            if !convert {
                ui.same_line();
            }
            if ui.button_with_size(if convert { "Replace" } else { "Discard" }, [100.0, 0.0]) {
                self.pending = None;
                self.perform(action);
                ui.close_current_popup();
            }
            ui.same_line();
            if ui.button_with_size("Cancel", [100.0, 0.0]) || ui.is_key_pressed(Key::Escape) {
                self.pending = None;
                ui.close_current_popup();
            }
        }
    }
}

/// Widgets for a uniform's components: checkboxes, a color or numbers by column.
fn value_editor(ui: &Ui, u: &Uniform, values: &mut [f32]) {
    let rows = usize::from(u.shape.rows);
    let name = u.name.to_lowercase();
    let color = u.shape.cols == 1
        && rows >= 3
        && u.shape.scalar == Scalar::Float
        && ["color", "colour", "albedo", "tint"].iter().any(|w| name.contains(w));
    for (n, column) in values.chunks_mut(rows).enumerate() {
        let _id = ui.push_id_usize(n);
        ui.set_next_item_width(-1.0);
        match (u.shape.scalar, column) {
            (Scalar::Bool, column) => {
                for (k, v) in column.iter_mut().enumerate() {
                    let _id = ui.push_id_usize(k);
                    let mut on = *v != 0.0;
                    if k > 0 {
                        ui.same_line();
                    }
                    if ui.checkbox("##on", &mut on) {
                        *v = f32::from(u8::from(on));
                    }
                }
            }
            (Scalar::Float, [r, g, b, rest @ ..]) if color => {
                let flags = ColorEditFlags::FLOAT | ColorEditFlags::HDR;
                if let [a] = rest {
                    let mut c = [*r, *g, *b, *a];
                    ui.color_edit4_config("##color", &mut c).flags(flags).build();
                    [*r, *g, *b, *a] = c;
                } else {
                    let mut c = [*r, *g, *b];
                    ui.color_edit3_config("##color", &mut c).flags(flags).build();
                    [*r, *g, *b] = c;
                }
            }
            (scalar, column) => {
                let (speed, format) = if scalar == Scalar::Int { (0.1, "%.0f") } else { (0.01, "%.3f") };
                // Large values move faster.
                let speed = speed * column.iter().fold(1.0f32, |m, v| m.max(v.abs()));
                if Drag::new("##value").speed(speed).display_format(format).build_array(ui, column) && scalar == Scalar::Int {
                    column.iter_mut().for_each(|v| *v = v.round());
                }
            }
        }
    }
}
