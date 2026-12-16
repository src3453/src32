//! VPU Shader Studio (doc/vpu_shader_studio.md): write shaders for the VPU in
//! GLSL or VSI assembly with a live picture. This file is the window and the
//! command line; the screens are in `vpu_studio_ui`, the rest in
//! `cpt32::vpu_studio`.

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Instant;

use cpt32::vpu_studio::program::STAGES;
use cpt32::vpu_studio::project::Project;
use cpt32::vpu_studio::render::draw_once;

#[path = "../vpu_studio_ui/mod.rs"]
mod ui;
use imgui::{FontConfig, FontGlyphRanges, FontSource, StyleColor, TextureId};
use imgui_wgpu::{Renderer, RendererConfig, Texture, TextureConfig};
use imgui_winit_support::{HiDpiMode, WinitPlatform};
use winit::application::ApplicationHandler;
use winit::dpi::{LogicalSize, PhysicalSize};
use winit::event::{Event, Ime, WindowEvent};
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop, OwnedDisplayHandle};
use winit::window::{Window, WindowId};

struct Clipboard(arboard::Clipboard);

impl imgui::ClipboardBackend for Clipboard {
    fn get(&mut self) -> Option<String> {
        self.0.get_text().ok().map(|t| t.replace("\r\n", "\n"))
    }

    fn set(&mut self, value: &str) {
        let _ = self.0.set_text(value);
    }
}

/// Fixed-width fonts, then fonts with Japanese glyphs, of the usual systems.
const MONOSPACED: &[&str] = &[
    "C:/Windows/Fonts/consola.ttf",
    "/System/Library/Fonts/Menlo.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
];
const JAPANESE: &[&str] = &[
    "C:/Windows/Fonts/meiryo.ttc",
    "C:/Windows/Fonts/msgothic.ttc",
    "/System/Library/Fonts/ヒラギノ角ゴシック W3.ttc",
    "/usr/share/fonts/truetype/fonts-japanese-gothic.ttf",
];

fn add_fonts(imgui: &mut imgui::Context, scale: f32) {
    let read = |paths: &[&str]| paths.iter().find_map(|p| std::fs::read(p).ok());
    let size_pixels = (14.0 * scale).round();
    let (latin, japanese) = (read(MONOSPACED), read(JAPANESE));
    let mut sources = vec![match &latin {
        Some(data) => FontSource::TtfData { data, size_pixels, config: None },
        None => FontSource::DefaultFontData { config: Some(FontConfig { size_pixels, ..FontConfig::default() }) },
    }];
    if let Some(data) = &japanese {
        // One sample per pixel keeps the few thousand glyphs in a small texture.
        let config = FontConfig { glyph_ranges: FontGlyphRanges::japanese(), oversample_h: 1, ..FontConfig::default() };
        sources.push(FontSource::TtfData { data, size_pixels, config: Some(config) });
    }
    imgui.fonts().add_font(&sources);
    imgui.io_mut().font_global_scale = 1.0 / scale;
}

/// An RGBA image for the UI. Its bytes are display values, so it has the same
/// kind of format as the window.
fn new_texture(device: &wgpu::Device, renderer: &Renderer, srgb: bool, width: u32, height: u32) -> Texture {
    let config = TextureConfig {
        size: wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
        format: Some(if srgb { wgpu::TextureFormat::Rgba8UnormSrgb } else { wgpu::TextureFormat::Rgba8Unorm }),
        sampler_desc: wgpu::SamplerDescriptor {
            mag_filter: wgpu::FilterMode::Nearest,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        },
        ..Default::default()
    };
    Texture::new(device, renderer, config)
}

struct StudioWindow {
    surface: wgpu::Surface<'static>,
    window: Arc<Window>,
    device: wgpu::Device,
    queue: wgpu::Queue,
    config: wgpu::SurfaceConfiguration,
    size: PhysicalSize<u32>,
    imgui: imgui::Context,
    platform: WinitPlatform,
    renderer: Renderer,
    last_frame: Instant,
    render_error: Option<String>,
    images: ui::Textures,
    title: String,
}

impl StudioWindow {
    fn new(window: Arc<Window>, display: OwnedDisplayHandle) -> Result<Self, String> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_with_display_handle(
            Box::new(display),
        ));
        let surface = instance
            .create_surface(window.clone())
            .map_err(|error| format!("Cannot create window surface: {error}"))?;
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()
            .map_err(|error| format!("Cannot initialize GPU runtime: {error}"))?;
        let (adapter, device, queue) = runtime.block_on(async {
            let adapter = instance
                .request_adapter(&wgpu::RequestAdapterOptions {
                    power_preference: wgpu::PowerPreference::HighPerformance,
                    compatible_surface: Some(&surface),
                    force_fallback_adapter: false,
                })
                .await
                .map_err(|error| format!("Cannot find GPU adapter: {error}"))?;
            let (device, queue) = adapter
                .request_device(&wgpu::DeviceDescriptor {
                    label: Some("VPU Shader Studio Device"),
                    required_features: wgpu::Features::empty(),
                    required_limits: wgpu::Limits::default(),
                    memory_hints: wgpu::MemoryHints::Performance,
                    trace: wgpu::Trace::default(),
                    experimental_features: wgpu::ExperimentalFeatures::default(),
                })
                .await
                .map_err(|error| format!("Cannot create GPU device: {error}"))?;
            Ok::<_, String>((adapter, device, queue))
        })?;
        let size = window.inner_size();
        let caps = surface.get_capabilities(&adapter);
        let format = caps
            .formats
            .iter()
            .copied()
            .find(wgpu::TextureFormat::is_srgb)
            .or_else(|| caps.formats.first().copied())
            .ok_or("GPU surface has no supported formats")?;
        let config = wgpu::SurfaceConfiguration {
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
            format,
            width: size.width.max(1),
            height: size.height.max(1),
            present_mode: wgpu::PresentMode::Fifo,
            alpha_mode: *caps
                .alpha_modes
                .first()
                .ok_or("GPU surface has no alpha mode")?,
            view_formats: vec![],
            desired_maximum_frame_latency: 2,
        };
        surface.configure(&device, &config);
        let mut imgui = imgui::Context::create();
        imgui.set_ini_filename(None);
        if let Ok(clipboard) = arboard::Clipboard::new() {
            imgui.set_clipboard_backend(Clipboard(clipboard));
        }
        let mut platform = WinitPlatform::new(&mut imgui);
        platform.attach_window(imgui.io_mut(), &window, HiDpiMode::Default);
        add_fonts(&mut imgui, platform.hidpi_factor() as f32);
        window.set_ime_allowed(true);
        // Gray controls, so that the blue of a pressed toggle stands out.
        let style = imgui.style_mut();
        for (color, level) in [
            (StyleColor::Button, 0.2),
            (StyleColor::ButtonHovered, 0.28),
            (StyleColor::ButtonActive, 0.34),
            (StyleColor::Header, 0.2),
            (StyleColor::HeaderHovered, 0.24),
            (StyleColor::HeaderActive, 0.3),
            (StyleColor::PopupBg, 0.1),
            (StyleColor::FrameBg, 0.15),
            (StyleColor::FrameBgHovered, 0.2),
            (StyleColor::FrameBgActive, 0.24),
        ] {
            style[color] = [level, level * 1.04, level * 1.12, 1.0];
        }
        style[StyleColor::ModalWindowDimBg] = [0.0, 0.0, 0.0, 0.55];
        let base = if format.is_srgb() { RendererConfig::new() } else { RendererConfig::new_srgb() };
        let mut renderer = Renderer::new(
            &mut imgui,
            &device,
            &queue,
            RendererConfig {
                texture_format: format,
                ..base
            },
        );
        let mut image = || {
            let texture = new_texture(&device, &renderer, format.is_srgb(), 1, 1);
            renderer.textures.insert(texture)
        };
        let images = ui::Textures { picture: image(), units: std::array::from_fn(|_| image()) };
        Ok(Self {
            surface,
            window,
            device,
            queue,
            config,
            size,
            imgui,
            platform,
            renderer,
            last_frame: Instant::now(),
            render_error: None,
            images,
            title: String::new(),
        })
    }

    fn resize(&mut self, size: PhysicalSize<u32>) {
        self.size = size;
        if size.width != 0 && size.height != 0 {
            self.config.width = size.width;
            self.config.height = size.height;
            self.surface.configure(&self.device, &self.config);
        }
    }

    fn upload(&mut self, id: TextureId, width: u32, height: u32, rgba: &[u8]) {
        if self.renderer.textures.get(id).is_none_or(|t| (t.width(), t.height()) != (width, height)) {
            let texture = new_texture(&self.device, &self.renderer, self.config.format.is_srgb(), width, height);
            self.renderer.textures.replace(id, texture);
        }
        if let Some(texture) = self.renderer.textures.get(id) {
            texture.write(&self.queue, rgba, width, height);
        }
    }

    fn draw(&mut self, app: &mut ui::App) {
        if self.size.width == 0 || self.size.height == 0 {
            return;
        }
        let output = match self.surface.get_current_texture() {
            wgpu::CurrentSurfaceTexture::Success(texture)
            | wgpu::CurrentSurfaceTexture::Suboptimal(texture) => texture,
            wgpu::CurrentSurfaceTexture::Lost | wgpu::CurrentSurfaceTexture::Outdated => {
                self.resize(self.window.inner_size());
                return;
            }
            wgpu::CurrentSurfaceTexture::Timeout | wgpu::CurrentSurfaceTexture::Occluded => return,
            wgpu::CurrentSurfaceTexture::Validation => {
                self.render_error = Some("GPU surface validation error".into());
                return;
            }
        };
        let now = Instant::now();
        app.update((now - self.last_frame).as_secs_f32());
        if let Some(f) = app.new_frame() {
            self.upload(self.images.picture, f.width as u32, f.height as u32, &f.rgba);
        }
        for unit in 0..self.images.units.len() {
            if let Some(image) = app.new_texture(unit) {
                self.upload(self.images.units[unit], image.width, image.height, &image.levels[0]);
            }
        }
        let title = app.title();
        if self.title != title {
            self.window.set_title(&title);
            self.title = title;
        }
        self.imgui.io_mut().update_delta_time(now - self.last_frame);
        self.last_frame = now;
        if let Err(error) = self
            .platform
            .prepare_frame(self.imgui.io_mut(), &self.window)
        {
            self.render_error = Some(format!("Cannot prepare frame: {error}"));
            return;
        }
        let ui = self.imgui.frame();
        app.draw(ui, &self.images);
        if let Some(message) = &self.render_error {
            ui.window("Rendering error")
                .always_auto_resize(true)
                .build(|| {
                    ui.text_wrapped(message);
                });
        }
        self.platform.prepare_render(ui, &self.window);
        let draw_data = self.imgui.render();
        let view = output
            .texture
            .create_view(&wgpu::TextureViewDescriptor::default());
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor {
                label: Some("VPU Shader Studio Encoder"),
            });
        let result = {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("VPU Shader Studio ImGui Pass"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color {
                            r: 0.035,
                            g: 0.04,
                            b: 0.05,
                            a: 1.0,
                        }),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            self.renderer
                .render(draw_data, &self.queue, &self.device, &mut pass)
        };
        if let Err(error) = result {
            self.render_error = Some(format!("Cannot render the window: {error}"));
            return;
        }
        self.queue.submit(Some(encoder.finish()));
        output.present();
    }
}

struct Studio {
    app: ui::App,
    display: Option<OwnedDisplayHandle>,
    window: Option<StudioWindow>,
    fatal_error: Option<String>,
}

impl ApplicationHandler for Studio {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.window.is_some() {
            return;
        }
        let result = event_loop
            .create_window(
                Window::default_attributes()
                    .with_title("VPU Shader Studio")
                    .with_inner_size(LogicalSize::new(1440.0, 900.0))
                    .with_min_inner_size(LogicalSize::new(960.0, 640.0)),
            )
            .map_err(|error| format!("Cannot create window: {error}"))
            .and_then(|window| StudioWindow::new(Arc::new(window), self.display.take().unwrap()));
        match result {
            Ok(window) => self.window = Some(window),
            Err(error) => {
                self.fatal_error = Some(error);
                event_loop.exit();
            }
        }
    }

    fn window_event(&mut self, event_loop: &ActiveEventLoop, id: WindowId, event: WindowEvent) {
        let Some(window) = self.window.as_mut() else { return };
        if window.window.id() != id {
            return;
        }
        window.platform.handle_event(
            window.imgui.io_mut(),
            &window.window,
            &Event::<()>::WindowEvent { window_id: id, event: event.clone() },
        );
        match event {
            WindowEvent::CloseRequested => self.app.request_quit(),
            // The imgui backend leaves text from an input method to us.
            WindowEvent::Ime(Ime::Commit(text)) => {
                text.chars().for_each(|c| window.imgui.io_mut().add_input_character(c));
            }
            WindowEvent::DroppedFile(path) => self.app.dropped_file(&path),
            WindowEvent::Resized(size) => window.resize(size),
            WindowEvent::RedrawRequested => window.draw(&mut self.app),
            _ => {}
        }
        if self.app.quit {
            event_loop.exit();
        }
    }

    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        if let Some(window) = &self.window {
            window.window.request_redraw();
        }
        event_loop.set_control_flow(ControlFlow::Wait);
    }
}

const USAGE: &str = "\
Usage: vpu_studio [project.yaml]
       vpu_studio --render project.yaml out.png [seconds]
       vpu_studio --asm project.yaml";

/// Draws one frame without a window, with the bit-exact reference renderer.
fn render(project: &Path, out: &Path, time: f32) -> Result<(), String> {
    let (_, frame) = draw_once(&Project::open(project)?, &Project::base(Some(project)), time, false)?;
    let png = cpt32::cge::png::encode_rgba(frame.width, frame.height, &frame.rgba);
    std::fs::write(out, png).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("{}: {} x {}, {} VPU cycles", out.display(), frame.width, frame.height, frame.cycles);
    Ok(())
}

/// Prints the assembly of both stages.
fn print_asm(project: &Path) -> Result<(), String> {
    let program = Project::open(project)?.compile().map_err(|errors| {
        let lines = errors.iter().map(|e| {
            format!("{}:{}: {}", e.stage.map_or("link", |s| STAGES[s]), e.line.unwrap_or(0), e.message)
        });
        lines.collect::<Vec<_>>().join("\n")
    })?;
    println!("{}\n{}", program.export_asm(0), program.export_asm(1));
    Ok(())
}

fn run() -> Result<(), String> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut app = match args.iter().map(String::as_str).collect::<Vec<_>>().as_slice() {
        [] => ui::App::new(),
        ["--render", project, out] => return render(Path::new(project), Path::new(out), 0.0),
        ["--render", project, out, time] => {
            let time = time.parse().map_err(|_| format!("{time}: not a number of seconds"))?;
            return render(Path::new(project), Path::new(out), time);
        }
        ["--asm", project] => return print_asm(Path::new(project)),
        [project] if !project.starts_with('-') => {
            let mut app = ui::App::new();
            app.open(&PathBuf::from(project));
            app
        }
        _ => return Err(USAGE.into()),
    };
    app.update(0.0);
    let event_loop = EventLoop::new().map_err(|error| format!("Cannot create event loop: {error}"))?;
    let mut studio = Studio { app, display: Some(event_loop.owned_display_handle()), window: None, fatal_error: None };
    event_loop.run_app(&mut studio).map_err(|error| format!("Event loop failed: {error}"))?;
    studio.fatal_error.map_or(Ok(()), Err)
}

fn main() {
    cpt32::init_logging();
    if let Err(error) = run() {
        eprintln!("{error}");
        std::process::exit(1);
    }
}
