//! wgpu execution of the shaders from `wgsl.rs` on native hosts. Every draw
//! uploads the target, runs, and copies the target back into VRAM.
use super::*;
use std::collections::HashMap;
#[cfg(test)]
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{LazyLock, Mutex};

/// Invocations per workgroup of the vertex shader.
const WORKGROUP: u32 = 64;

struct VsEntry {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
}

struct RasterEntry {
    pipeline: wgpu::ComputePipeline,
    layout0: wgpu::BindGroupLayout,
    layout1: Option<wgpu::BindGroupLayout>,
}

enum Slot {
    Empty,
    Failed,
    Ready(Engine),
}

struct Engine {
    device: wgpu::Device,
    queue: wgpu::Queue,
    runtime: tokio::runtime::Runtime,
    /// Adapter the device came from, for the JIT info logs.
    adapter: String,
    backend: wgpu::Backend,
    vs_cache: HashMap<u64, VsEntry>,
    raster_cache: HashMap<u64, RasterEntry>,
    broken: bool,
}

static ENGINE: LazyLock<Mutex<Slot>> = LazyLock::new(|| Mutex::new(Slot::Empty));
/// Successful GPU draws; `vpu` tests use it to prove the path ran.
#[cfg(test)]
static DRAWS: AtomicU64 = AtomicU64::new(0);

#[cfg(test)]
pub fn draws() -> u64 {
    DRAWS.load(Ordering::Relaxed)
}

fn with_engine<R>(f: impl FnOnce(&mut Engine) -> R) -> Option<R> {
    let mut slot = ENGINE.lock().unwrap_or_else(|e| e.into_inner());
    if matches!(*slot, Slot::Empty) {
        *slot = match Engine::new() {
            Some(engine) => Slot::Ready(engine),
            None => Slot::Failed,
        };
    }
    match &mut *slot {
        Slot::Ready(engine) if !engine.broken => Some(f(engine)),
        _ => None,
    }
}

/// Whether a usable GPU device could be created. Initializes the device on the
/// first call and remembers a failure.
pub fn available() -> bool {
    with_engine(|_| ()).is_some()
}

fn storage_entry(binding: u32, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: if read_only {
                wgpu::BufferBindingType::Storage { read_only: true }
            } else {
                wgpu::BufferBindingType::Storage { read_only: false }
            },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn uniform_entry(binding: u32) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Uniform,
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

impl Engine {
    fn new() -> Option<Self> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle());
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build().ok()?;
        let (adapter, (device, queue)) = runtime.block_on(async {
            let adapter = instance
                .request_adapter(&wgpu::RequestAdapterOptions {
                    power_preference: wgpu::PowerPreference::HighPerformance,
                    compatible_surface: None,
                    force_fallback_adapter: false,
                })
                .await
                .ok()?;
            let (device, queue) = adapter
                .request_device(&wgpu::DeviceDescriptor {
                    label: Some("CPT32 VPU GPU"),
                    required_features: wgpu::Features::empty(),
                    required_limits: wgpu::Limits::default(),
                    memory_hints: wgpu::MemoryHints::Performance,
                    trace: wgpu::Trace::Off,
                    experimental_features: wgpu::ExperimentalFeatures::default(),
                })
                .await
                .ok()?;
            Some((adapter, (device, queue)))
        })?;
        let info = adapter.get_info();
        Some(Self {
            device,
            queue,
            runtime,
            adapter: info.name,
            backend: info.backend,
            vs_cache: HashMap::new(),
            raster_cache: HashMap::new(),
            broken: false,
        })
    }

    fn vs_entry(&mut self, source: &str, instructions: usize) -> (wgpu::ComputePipeline, wgpu::BindGroupLayout) {
        let key = hash_source(source);
        if !self.vs_cache.contains_key(&key) {
            let module = self.device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("CPT32 VPU VS"),
                source: wgpu::ShaderSource::Wgsl(source.to_string().into()),
            });
            let entries = [storage_entry(0, true), storage_entry(1, true), storage_entry(2, false)];
            let layout = self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("CPT32 VPU VS layout"),
                entries: &entries,
            });
            let pipeline_layout = self.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("CPT32 VPU VS pipeline layout"),
                bind_group_layouts: &[Some(&layout)],
                immediate_size: 0,
            });
            let pipeline = self.device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("CPT32 VPU VS pipeline"),
                layout: Some(&pipeline_layout),
                module: &module,
                entry_point: Some("main"),
                compilation_options: wgpu::PipelineCompilationOptions::default(),
                cache: None,
            });
            tracing::info!(
                stage = "vertex",
                instructions,
                wgsl_bytes = source.len(),
                adapter = %self.adapter,
                backend = ?self.backend,
                hash = %format!("{key:016x}"),
                "VPU GPU: compiled shader"
            );
            self.vs_cache.insert(key, VsEntry { pipeline, layout });
        }
        let entry = &self.vs_cache[&key];
        (entry.pipeline.clone(), entry.layout.clone())
    }

    fn raster_entry(&mut self, source: &str, units: u8, instructions: usize, precision: Precision) -> RasterEntry {
        let key = hash_source(source);
        if !self.raster_cache.contains_key(&key) {
            let module = self.device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("CPT32 VPU raster"),
                source: wgpu::ShaderSource::Wgsl(source.to_string().into()),
            });
            let entries0 = [
                uniform_entry(0),
                storage_entry(1, true),
                storage_entry(2, true),
                storage_entry(3, false),
                storage_entry(4, false),
                storage_entry(5, true),
            ];
            let layout0 = self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("CPT32 VPU raster layout 0"),
                entries: &entries0,
            });
            let mut textures = Vec::new();
            for unit in 0..SAMPLERS {
                if units & (1 << unit) != 0 {
                    textures.push(wgpu::BindGroupLayoutEntry {
                        binding: unit as u32,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: false },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    });
                }
            }
            let layout1 = if textures.is_empty() {
                None
            } else {
                Some(self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                    label: Some("CPT32 VPU raster layout 1"),
                    entries: &textures,
                }))
            };
            let layouts: Vec<Option<&wgpu::BindGroupLayout>> =
                std::iter::once(Some(&layout0)).chain(layout1.iter().map(Some)).collect();
            let pipeline_layout = self.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("CPT32 VPU raster pipeline layout"),
                bind_group_layouts: &layouts,
                immediate_size: 0,
            });
            let pipeline = self.device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("CPT32 VPU raster pipeline"),
                layout: Some(&pipeline_layout),
                module: &module,
                entry_point: Some("main"),
                compilation_options: wgpu::PipelineCompilationOptions::default(),
                cache: None,
            });
            tracing::info!(
                stage = "fragment+raster",
                instructions,
                precision = ?precision,
                samplers = units.count_ones(),
                wgsl_bytes = source.len(),
                adapter = %self.adapter,
                backend = ?self.backend,
                hash = %format!("{key:016x}"),
                "VPU GPU: compiled shader"
            );
            self.raster_cache.insert(key, RasterEntry { pipeline, layout0, layout1 });
        }
        let entry = &self.raster_cache[&key];
        RasterEntry {
            pipeline: entry.pipeline.clone(),
            layout0: entry.layout0.clone(),
            layout1: entry.layout1.clone(),
        }
    }

    fn draw(
        &mut self,
        mem: &mut [u8],
        state: &DrawState<'_>,
        vs: &Program,
        vs_constants: &[[f32; 4]; CONSTANTS],
        attributes: &[[f32; 4]],
        indices: &[u32],
        topology: u32,
    ) -> Option<RasterStats> {
        if self.broken {
            return None;
        }
        let guard = self.device.push_error_scope(wgpu::ErrorFilter::Validation);
        let result = self.draw_inner(mem, state, vs, vs_constants, attributes, indices, topology);
        let error = self.runtime.block_on(guard.pop());
        if let Some(error) = error {
            // The command falls back to the reference pipeline; stop trying.
            tracing::warn!(%error, "VPU GPU path disabled after a validation error");
            self.broken = true;
            return None;
        }
        #[cfg(test)]
        if result.is_some() {
            DRAWS.fetch_add(1, Ordering::Relaxed);
        }
        result
    }

    fn draw_inner(
        &mut self,
        mem: &mut [u8],
        state: &DrawState<'_>,
        vs: &Program,
        vs_constants: &[[f32; 4]; CONSTANTS],
        attributes: &[[f32; 4]],
        indices: &[u32],
        topology: u32,
    ) -> Option<RasterStats> {
        let target = state.target;
        let width = target.width as usize;
        let height = target.height as usize;
        let vcount = attributes.len() / ATTRIBUTES;
        if vcount == 0 || width == 0 || height == 0 || indices.len() < 3 {
            return None;
        }

        // Vertex stage on the GPU.
        let vs_source = vertex_wgsl(vs);
        let (vs_pipeline, vs_layout) = self.vs_entry(&vs_source, vs.code.len());
        let (raster_source, units) = raster_wgsl(state.fs);
        let raster = self.raster_entry(&raster_source, units, state.fs.code.len(), state.fs.precision);

        let attribute_bytes = bytes_of_vec4(attributes);
        let out_size = (vcount * VERTEX_VECS * 16) as u64;
        let attribute_buffer = self.storage_buffer("VPU attributes", &attribute_bytes, true);
        let vs_constant_buffer = self.storage_buffer("VPU VS constants", &bytes_of_constants(vs_constants), true);
        let out_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU clip vertices"),
            size: out_size,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let out_stage = self.staging_buffer("VPU clip readback", out_size);
        let vs_group = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("VPU VS bind group"),
            layout: &vs_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: attribute_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: vs_constant_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: out_buffer.as_entire_binding() },
            ],
        });
        let mut encoder = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("VPU VS encoder"),
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("VPU VS pass"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&vs_pipeline);
            pass.set_bind_group(0, &vs_group, &[]);
            pass.dispatch_workgroups((vcount as u32).div_ceil(WORKGROUP), 1, 1);
        }
        encoder.copy_buffer_to_buffer(&out_buffer, 0, &out_stage, 0, out_size);
        self.queue.submit(Some(encoder.finish()));
        let clip_bytes = self.read_buffer(&out_stage)?;
        let clip: Vec<[f32; 4]> = clip_bytes
            .chunks_exact(16)
            .map(|c| [0, 1, 2, 3].map(|k| f32::from_ne_bytes(c[k * 4..k * 4 + 4].try_into().unwrap())))
            .collect();

        // Fixed-function clipping (shared with the reference) and the tile
        // lists handed to the GPU rasterizer.
        let vertex = |index: usize| {
            let output = clip.get(index * VERTEX_VECS..(index + 1) * VERTEX_VECS)?;
            Some(pipeline::ClipVertex { position: output[0], varyings: std::array::from_fn(|k| output[1 + k]) })
        };
        let input = raster_input(&target, state.rop.cull_back, vertex, indices, topology)?;
        let stats = input.stats;
        if input.tiles == 0 {
            return Some(stats);
        }

        let color_size = (width * height * 4) as u64;
        let depth_size = color_size;
        let (color_init, depth_init) = target_contents(mem, &target);
        let color_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU color"),
            size: color_size,
            usage: wgpu::BufferUsages::STORAGE
                | wgpu::BufferUsages::COPY_DST
                | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let depth_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU depth"),
            size: depth_size,
            usage: wgpu::BufferUsages::STORAGE
                | wgpu::BufferUsages::COPY_DST
                | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        self.queue.write_buffer(&color_buffer, 0, &color_init);
        self.queue.write_buffer(&depth_buffer, 0, &depth_init);
        let triangle_buffer = self.storage_buffer("VPU triangles", &bytes_of_vec4_slice(&input.triangles), true);
        let bin_buffer = self.storage_buffer("VPU tile bins", &words_bytes(&input.bins), true);
        let fs_constant_buffer = self.storage_buffer("VPU FS constants", &bytes_of_constants(state.fs_constants), true);
        let params = params_bytes(&target, state, input.triangle_count(), units);
        let params_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU params"),
            size: params.len() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        self.queue.write_buffer(&params_buffer, 0, &params);

        // Textures of the sampler units the FS uses.
        let mut texture_views = Vec::new();
        for unit in 0..SAMPLERS {
            if units & (1 << unit) == 0 {
                continue;
            }
            let (texture, _) = state.samplers[unit].as_ref()?;
            texture_views.push(self.upload_texture(texture, mem));
        }
        let raster_group0 = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("VPU raster bind group 0"),
            layout: &raster.layout0,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: params_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: triangle_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: fs_constant_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: color_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 4, resource: depth_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 5, resource: bin_buffer.as_entire_binding() },
            ],
        });
        let raster_group1 = raster.layout1.as_ref().map(|layout| {
            let entries: Vec<wgpu::BindGroupEntry> = (0..SAMPLERS)
                .filter(|unit| units & (1 << unit) != 0)
                .enumerate()
                .map(|(n, unit)| wgpu::BindGroupEntry {
                    binding: unit as u32,
                    resource: wgpu::BindingResource::TextureView(&texture_views[n]),
                })
                .collect();
            self.device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("VPU raster bind group 1"),
                layout,
                entries: &entries,
            })
        });

        let color_stage = self.staging_buffer("VPU color readback", color_size);
        let depth_stage = self.staging_buffer("VPU depth readback", depth_size);
        let mut encoder = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("VPU raster encoder"),
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("VPU raster pass"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&raster.pipeline);
            pass.set_bind_group(0, &raster_group0, &[]);
            if let Some(group) = &raster_group1 {
                pass.set_bind_group(1, group, &[]);
            }
            pass.dispatch_workgroups(input.tiles as u32, 1, 1);
        }
        encoder.copy_buffer_to_buffer(&color_buffer, 0, &color_stage, 0, color_size);
        encoder.copy_buffer_to_buffer(&depth_buffer, 0, &depth_stage, 0, depth_size);
        self.queue.submit(Some(encoder.finish()));

        let color_bytes = self.read_buffer(&color_stage)?;
        let depth_bytes = self.read_buffer(&depth_stage)?;
        if color_bytes.len() < width * height * 4 || depth_bytes.len() < width * height * 4 {
            return None;
        }
        for y in 0..height {
            let src = y * width * 4;
            let dst = target.color_base as usize + y * target.color_stride as usize;
            mem[dst..dst + width * 4].copy_from_slice(&color_bytes[src..src + width * 4]);
            for x in 0..width {
                let bits = f32::from_ne_bytes(depth_bytes[(src + x * 4)..(src + x * 4 + 4)].try_into().unwrap());
                let at = target.z_base as usize + y * target.z_stride as usize + x * 4;
                mem[at..at + 4].copy_from_slice(&bits.to_bits().to_be_bytes());
            }
        }
        Some(stats)
    }

    fn storage_buffer(&self, label: &str, bytes: &[u8], read_only: bool) -> wgpu::Buffer {
        let usage = if read_only {
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST
        } else {
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::COPY_SRC
        };
        let buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: bytes.len().max(16) as u64,
            usage,
            mapped_at_creation: false,
        });
        if !bytes.is_empty() {
            self.queue.write_buffer(&buffer, 0, bytes);
        }
        buffer
    }

    fn staging_buffer(&self, label: &str, size: u64) -> wgpu::Buffer {
        self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: size.max(4),
            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        })
    }

    fn upload_texture(&self, texture: &Texture, vram: &[u8]) -> wgpu::TextureView {
        let (width, height, rgba) = texture.rgba8(vram, 0, 0);
        let gpu = self.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("VPU texture"),
            size: wgpu::Extent3d { width: width.max(1), height: height.max(1), depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let row = (width * 4) as usize;
        let padded = row.div_ceil(256) * 256;
        if padded == row {
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &gpu,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                &rgba,
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(row as u32),
                    rows_per_image: Some(height),
                },
                wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
            );
        } else {
            let mut padded_bytes = vec![0u8; padded * height as usize];
            for y in 0..height as usize {
                padded_bytes[y * padded..y * padded + row].copy_from_slice(&rgba[y * row..(y + 1) * row]);
            }
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &gpu,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                &padded_bytes,
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(padded as u32),
                    rows_per_image: Some(height),
                },
                wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
            );
        }
        gpu.create_view(&wgpu::TextureViewDescriptor::default())
    }

    fn read_buffer(&self, buffer: &wgpu::Buffer) -> Option<Vec<u8>> {
        let slice = buffer.slice(..);
        let (tx, rx) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |result| {
            let _ = tx.send(result);
        });
        self.device.poll(wgpu::PollType::wait_indefinitely()).ok()?;
        rx.recv().ok()?.ok()?;
        let data = {
            let view = slice.get_mapped_range();
            view.to_vec()
        };
        buffer.unmap();
        Some(data)
    }
}

/// Runs one `DRAW_V2` on the GPU and writes the target back into VRAM. Returns
/// `None` when the GPU path is unavailable or failed, in which case the caller
/// must use the CPU pipeline (VRAM is untouched).
pub fn draw_target(
    mem: &mut [u8],
    state: &DrawState<'_>,
    vs: &Program,
    vs_constants: &[[f32; 4]; CONSTANTS],
    attributes: &[[f32; 4]],
    indices: &[u32],
    topology: u32,
) -> Option<RasterStats> {
    with_engine(|engine| engine.draw(mem, state, vs, vs_constants, attributes, indices, topology)).flatten()
}

