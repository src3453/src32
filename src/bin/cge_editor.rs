//! `cge_editor <project-dir>`: the CGE scene editor (doc/spec_CGE.md §13). State and operations live in
//! `cpt32::cge::editor`; this file is the window and the imgui screens (`cge_editor_ui.rs`).

use std::path::PathBuf;
use std::sync::Arc;
use std::time::Instant;

use cpt32::cge::editor::Editor;

#[path = "../cge_editor_ui.rs"]
mod ui;
use imgui_wgpu::{Renderer, RendererConfig};
use imgui_winit_support::{HiDpiMode, WinitPlatform};
use winit::application::ApplicationHandler;
use winit::dpi::{LogicalSize, PhysicalSize};
use winit::event::{Event, WindowEvent};
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop, OwnedDisplayHandle};
use winit::window::{Window, WindowId};


struct EditorWindow {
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
}

impl EditorWindow {
    fn new(window: Arc<Window>, display: OwnedDisplayHandle) -> Result<Self, String> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_with_display_handle(
            Box::new(display),
        ));
        let surface = instance
            .create_surface(window.clone())
            .map_err(|error| format!("Cannot create editor surface: {error}"))?;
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
                    label: Some("CGE Editor Device"),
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
        let mut platform = WinitPlatform::new(&mut imgui);
        platform.attach_window(imgui.io_mut(), &window, HiDpiMode::Default);
        let renderer = Renderer::new(
            &mut imgui,
            &device,
            &queue,
            RendererConfig {
                texture_format: format,
                ..RendererConfig::default()
            },
        );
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
        self.imgui.io_mut().update_delta_time(now - self.last_frame);
        self.last_frame = now;
        if let Err(error) = self
            .platform
            .prepare_frame(self.imgui.io_mut(), &self.window)
        {
            self.render_error = Some(format!("Cannot prepare editor frame: {error}"));
            return;
        }
        let ui = self.imgui.frame();
        app.draw(ui);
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
                label: Some("CGE Editor Encoder"),
            });
        let result = {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("CGE Editor ImGui Pass"),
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
            self.render_error = Some(format!("Cannot render editor: {error}"));
            return;
        }
        self.queue.submit(Some(encoder.finish()));
        output.present();
    }
}

struct CgeEditor {
    app: ui::App,
    display: Option<OwnedDisplayHandle>,
    editor: Option<EditorWindow>,
    fatal_error: Option<String>,
}

impl ApplicationHandler for CgeEditor {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.editor.is_some() {
            return;
        }
        let result = event_loop
            .create_window(
                Window::default_attributes()
                    .with_title("CGE Editor")
                    .with_inner_size(LogicalSize::new(1440.0, 900.0))
                    .with_min_inner_size(LogicalSize::new(960.0, 640.0)),
            )
            .map_err(|error| format!("Cannot create editor window: {error}"))
            .and_then(|window| EditorWindow::new(Arc::new(window), self.display.take().unwrap()));
        match result {
            Ok(editor) => self.editor = Some(editor),
            Err(error) => {
                self.fatal_error = Some(error);
                event_loop.exit();
            }
        }
    }

    fn window_event(&mut self, event_loop: &ActiveEventLoop, id: WindowId, event: WindowEvent) {
        let Some(editor) = self.editor.as_mut() else { return };
        if editor.window.id() != id {
            return;
        }
        editor.platform.handle_event(
            editor.imgui.io_mut(),
            &editor.window,
            &Event::<()>::WindowEvent { window_id: id, event: event.clone() },
        );
        match event {
            WindowEvent::CloseRequested => event_loop.exit(),
            WindowEvent::DroppedFile(path) => self.app.dropped_file(&path),
            WindowEvent::Resized(size) => editor.resize(size),
            WindowEvent::RedrawRequested => editor.draw(&mut self.app),
            _ => {}
        }
    }

    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        if let Some(editor) = &self.editor {
            editor.window.request_redraw();
        }
        event_loop.set_control_flow(ControlFlow::Wait);
    }
}

const USAGE: &str = "Usage: cge_editor <project-dir>\n       cge_editor --new <project-dir> <name>";

fn run() -> Result<(), String> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let editor = match args.iter().map(String::as_str).collect::<Vec<_>>().as_slice() {
        ["--new", dir, name] => Editor::create(&PathBuf::from(dir), name)?,
        [dir] if !dir.starts_with('-') => Editor::open(&PathBuf::from(dir))?,
        _ => return Err(USAGE.into()),
    };
    let event_loop = EventLoop::new().map_err(|error| format!("Cannot create event loop: {error}"))?;
    let mut app = CgeEditor {
        app: ui::App::new(editor),
        display: Some(event_loop.owned_display_handle()),
        editor: None,
        fatal_error: None,
    };
    event_loop.run_app(&mut app).map_err(|error| format!("Editor event loop failed: {error}"))?;
    match app.fatal_error {
        Some(error) => Err(error),
        None => Ok(()),
    }
}

fn main() {
    cpt32::init_logging();
    if let Err(error) = run() {
        tracing::error!(%error, "CGE Editor failed");
        std::process::exit(1);
    }
}
