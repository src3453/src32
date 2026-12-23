// Puts frames on the (offscreen) canvas: with WebGPU, optionally through the
// CRT filter of the native emulator (src/shaders), or with a 2D context.

/** CrtSettings::default in src/render.rs. */
const CRT = {
  scanline: 1.0, beamMin: 0.18, beamMax: 0.33, maskStrength: 0.3,
  mask: 1, curvature: 0.02, bloom: 0.15, brightness: 1.15, vignette: 0.3,
};
const BLOOM_SIZE = [320, 240];
const PLAIN_WGSL = `
@group(0) @binding(0) var frame: texture_2d<f32>;
@group(0) @binding(1) var frame_sampler: sampler;
@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    // Sharp pixels: blend only across the edge between two source pixels.
    let size = vec2<f32>(textureDimensions(frame));
    let at = in.uv * size;
    let edge = floor(at + 0.5);
    let uv = (edge + clamp((at - edge) / fwidth(at), vec2(-0.5), vec2(0.5))) / size;
    return textureSampleLevel(frame, frame_sampler, uv, 0.0);
}`;

export async function createDisplay(canvas) {
  try {
    const adapter = await navigator.gpu?.requestAdapter();
    if (adapter) return await GpuDisplay.create(canvas, await adapter.requestDevice());
  } catch (error) {
    console.warn('Display without WebGPU:', error);
  }
  return new PlainDisplay(canvas);
}

class PlainDisplay {
  hasCrt = false;

  constructor(canvas) {
    this.canvas = canvas;
    this.context = canvas.getContext('2d', { alpha: false });
  }

  resize() {}

  show({ width, height, pixels }) {
    if (this.canvas.width !== width || this.canvas.height !== height) {
      Object.assign(this.canvas, { width, height });
    }
    this.context.putImageData(new ImageData(pixels.slice(), width, height), 0, 0);
  }
}

class GpuDisplay {
  hasCrt = true;
  crt = false;

  static async create(canvas, device) {
    const names = ['fullscreen', 'crt_blur', 'crt'];
    const [vertex, blur, crt] = await Promise.all(
      names.map(async (name) => {
        const response = await fetch(new URL(`shaders/${name}.wgsl`, import.meta.url));
        if (!response.ok) throw new Error(`${name}.wgsl: HTTP ${response.status}`);
        return response.text();
      }),
    );
    return new GpuDisplay(canvas, device, { vertex, blur, crt });
  }

  constructor(canvas, device, sources) {
    this.canvas = canvas;
    this.device = device;
    this.context = canvas.getContext('webgpu');
    const format = navigator.gpu.getPreferredCanvasFormat();
    this.context.configure({ device, format, alphaMode: 'opaque' });
    const pipeline = (fragment, target) => {
      const module = device.createShaderModule({ code: sources.vertex + fragment });
      return device.createRenderPipeline({
        layout: 'auto',
        vertex: { module, entryPoint: 'vs_main' },
        fragment: { module, entryPoint: 'fs_main', targets: [{ format: target }] },
      });
    };
    this.plain = pipeline(PLAIN_WGSL, format);
    this.blur = pipeline(sources.blur, 'rgba8unorm-srgb');
    this.crtPipeline = pipeline(sources.crt, format);
    this.sampler = device.createSampler({ magFilter: 'linear', minFilter: 'linear' });
    const uniform = (size) => device.createBuffer({ size, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.params = uniform(80);
    this.steps = [[1 / BLOOM_SIZE[0], 0], [0, 1 / BLOOM_SIZE[1]]].map((step) => {
      const buffer = uniform(16);
      device.queue.writeBuffer(buffer, 0, new Float32Array([...step, 0, 0]));
      return buffer;
    });
    this.bloom = [0, 1].map(() => device.createTexture({
      size: BLOOM_SIZE,
      format: 'rgba8unorm-srgb',
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.RENDER_ATTACHMENT,
    }));
  }

  resize(width, height) {
    Object.assign(this.canvas, { width, height });
    if (this.last) this.#draw();
  }

  show({ width, height, pixels }) {
    const { device } = this;
    if (this.frame?.width !== width || this.frame?.height !== height) {
      this.frame?.destroy();
      this.frame = device.createTexture({
        size: [width, height],
        format: 'rgba8unorm',
        viewFormats: ['rgba8unorm-srgb'],
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
      });
    }
    device.queue.writeTexture({ texture: this.frame }, pixels, { bytesPerRow: width * 4 }, [width, height]);
    this.last = true;
    this.#draw();
  }

  #pass(encoder, view, pipeline, resources) {
    const pass = encoder.beginRenderPass({
      colorAttachments: [{ view, loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 0, 1] }],
    });
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, this.device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: resources.map((resource, binding) => ({ binding, resource })),
    }));
    pass.draw(3);
    pass.end();
  }

  #draw() {
    const encoder = this.device.createCommandEncoder();
    const screen = this.context.getCurrentTexture().createView();
    if (!this.crt) {
      this.#pass(encoder, screen, this.plain, [this.frame.createView(), this.sampler]);
    } else {
      const linear = this.frame.createView({ format: 'rgba8unorm-srgb' });
      const [first, second] = this.bloom.map((texture) => texture.createView());
      this.#pass(encoder, first, this.blur, [linear, this.sampler, { buffer: this.steps[0] }]);
      this.#pass(encoder, second, this.blur, [first, this.sampler, { buffer: this.steps[1] }]);
      const { width, height } = this.frame;
      this.device.queue.writeBuffer(this.params, 0, new Float32Array([
        width, height, 0, 0,
        1, 1, this.canvas.width, this.canvas.height,
        CRT.scanline, CRT.beamMin, CRT.beamMax, CRT.maskStrength,
        CRT.mask, CRT.curvature, CRT.bloom, CRT.brightness,
        1, CRT.vignette, 0, 0,
      ]));
      this.#pass(encoder, screen, this.crtPipeline, [linear, this.sampler, second, { buffer: this.params }]);
    }
    this.device.queue.submit([encoder.finish()]);
  }
}
