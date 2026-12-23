// GPU worker: runs the VPU's DRAW_V2 batches on WebGPU. The emulator worker
// (worker.js) sends the commands of src/devices/vpu/wgsl_web.rs through a
// port and sleeps on `control` when it needs pixels back.
//
// control[0]: finished readbacks. control[1]: the device is lost.

const CREATE = 1, DESTROY = 2, FILL = 3, DRAW = 4, PIPELINE = 5, TEXTURE = 6, DROP_TEXTURE = 7;
const { STORAGE, UNIFORM, COPY_DST, COPY_SRC, MAP_READ } = GPUBufferUsage;
/** Alignment of a binding inside the shared upload buffer. */
const ALIGN = 256;

const FILL_WGSL = `
@group(0) @binding(0) var<storage, read> fill: array<u32, 20>;
@group(0) @binding(1) var<storage, read_write> pixels: array<u32>;
@compute @workgroup_size(16, 16)
fn main(@builtin(global_invocation_id) at: vec3<u32>) {
    if (at.x < fill[0] && at.y < fill[1]) {
        pixels[at.y * fill[0] + at.x] = fill[4u + (at.y % 4u) * 4u + at.x % 4u];
    }
}`;

class Gpu {
  constructor(device) {
    this.device = device;
    this.surfaces = new Map();
    this.textures = new Map();
    this.pipelines = new Map();
    /** Free buffers for uploads and readbacks, by size. */
    this.uploads = [];
    const buffer = (binding, type) => ({ binding, visibility: GPUShaderStage.COMPUTE, buffer: { type } });
    this.layout = device.createBindGroupLayout({
      entries: [
        buffer(0, 'uniform'), buffer(1, 'read-only-storage'), buffer(2, 'read-only-storage'),
        buffer(3, 'storage'), buffer(4, 'storage'), buffer(5, 'read-only-storage'),
      ],
    });
    this.fill = device.createComputePipeline({
      layout: 'auto',
      compute: { module: device.createShaderModule({ code: FILL_WGSL }), entryPoint: 'main' },
    });
  }

  pipeline(key, units, source) {
    const { device } = this;
    const layouts = [this.layout];
    if (units) {
      const entries = [];
      for (let unit = 0; unit < 4; unit++) {
        if (units & (1 << unit)) {
          entries.push({
            binding: unit,
            visibility: GPUShaderStage.COMPUTE,
            texture: { sampleType: 'unfilterable-float' },
          });
        }
      }
      layouts.push(device.createBindGroupLayout({ entries }));
    }
    this.pipelines.set(key, {
      units,
      textureLayout: layouts[1],
      pipeline: device.createComputePipeline({
        layout: device.createPipelineLayout({ bindGroupLayouts: layouts }),
        compute: { module: device.createShaderModule({ code: source }), entryPoint: 'main' },
      }),
    });
  }

  /** Run the commands of a batch, in order, as one submission. */
  run(commands) {
    const { device } = this;
    // Everything the draws read goes into one buffer.
    const chunks = [];
    let size = 0;
    const place = (bytes) => {
      const offset = size;
      chunks.push([offset, bytes]);
      size = Math.ceil((size + bytes.byteLength) / ALIGN) * ALIGN;
      return { offset, size: bytes.byteLength };
    };
    const work = [];
    const dead = [];
    for (const [words, data] of commands) {
      switch (words[0]) {
        case CREATE: {
          const buffer = device.createBuffer({
            size: words[2] * words[3] * 4,
            usage: STORAGE | COPY_DST | COPY_SRC,
          });
          if (data.length) device.queue.writeBuffer(buffer, 0, data);
          this.surfaces.set(words[1], buffer);
          break;
        }
        case DESTROY:
          dead.push(this.surfaces.get(words[1]));
          this.surfaces.delete(words[1]);
          break;
        case TEXTURE: {
          const extent = [words[2], words[3]];
          const texture = device.createTexture({
            size: extent,
            format: 'rgba8unorm',
            usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
          });
          device.queue.writeTexture({ texture }, data, { bytesPerRow: words[2] * 4 }, extent);
          this.textures.set(words[1], texture);
          break;
        }
        case DROP_TEXTURE:
          dead.push(this.textures.get(words[1]));
          this.textures.delete(words[1]);
          break;
        case PIPELINE:
          this.pipeline(`${words[1]}:${words[2]}`, words[3], new TextDecoder().decode(data));
          break;
        case FILL:
          work.push({
            fill: this.surfaces.get(words[1]),
            groups: [Math.ceil(words[2] / 16), Math.ceil(words[3] / 16)],
            parts: [place(new Uint32Array([words[2], words[3], 0, 0, ...words.subarray(4, 20)]))],
          });
          break;
        case DRAW: {
          let start = 0;
          const parts = Array.from(words.subarray(10, 14), (length) => {
            const part = place(data.subarray(start, start + length));
            start += length;
            return part;
          });
          work.push({
            ...this.pipelines.get(`${words[1]}:${words[2]}`),
            color: this.surfaces.get(words[3]),
            depth: this.surfaces.get(words[4]),
            tiles: words[5],
            textures: Array.from(words.subarray(6, 10), (id) => this.textures.get(id)),
            parts,
          });
          break;
        }
      }
    }
    if (work.length) this.#submit(work, chunks, size);
    dead.forEach((resource) => resource?.destroy());
  }

  #submit(work, chunks, size) {
    const { device } = this;
    const at = this.uploads.findIndex((buffer) => buffer.size >= size);
    const upload = at >= 0 ? this.uploads.splice(at, 1)[0] : device.createBuffer({
      size: Math.max(1 << 16, 2 ** Math.ceil(Math.log2(size))),
      usage: STORAGE | UNIFORM | COPY_DST,
    });
    const bytes = new Uint8Array(size);
    for (const [offset, part] of chunks) {
      bytes.set(new Uint8Array(part.buffer, part.byteOffset, part.byteLength), offset);
    }
    device.queue.writeBuffer(upload, 0, bytes);
    const encoder = device.createCommandEncoder();
    const pass = encoder.beginComputePass();
    const slice = (part) => ({ buffer: upload, ...part });
    const group = (layout, resources) => device.createBindGroup({
      layout,
      entries: resources.map(([binding, resource]) => ({ binding, resource })),
    });
    for (const item of work) {
      if (item.fill) {
        pass.setPipeline(this.fill);
        pass.setBindGroup(0, group(this.fill.getBindGroupLayout(0), [
          [0, slice(item.parts[0])], [1, { buffer: item.fill }],
        ]));
        pass.dispatchWorkgroups(...item.groups);
        continue;
      }
      const [params, triangles, constants, bins] = item.parts.map(slice);
      pass.setPipeline(item.pipeline);
      pass.setBindGroup(0, group(this.layout, [
        [0, params], [1, triangles], [2, constants],
        [3, { buffer: item.color }], [4, { buffer: item.depth }], [5, bins],
      ]));
      if (item.units) {
        const views = item.textures.flatMap((texture, unit) => (
          item.units & (1 << unit) ? [[unit, texture.createView()]] : []));
        pass.setBindGroup(1, group(item.textureLayout, views));
      }
      pass.dispatchWorkgroups(item.tiles);
    }
    pass.end();
    device.queue.submit([encoder.finish()]);
    this.uploads.push(upload);
    if (this.uploads.length > 8) this.uploads.shift().destroy();
  }

  async read(id, out) {
    const { device } = this;
    const surface = this.surfaces.get(id);
    const staging = device.createBuffer({ size: surface.size, usage: COPY_DST | MAP_READ });
    const encoder = device.createCommandEncoder();
    encoder.copyBufferToBuffer(surface, 0, staging, 0, surface.size);
    device.queue.submit([encoder.finish()]);
    await staging.mapAsync(GPUMapMode.READ);
    new Uint8Array(out, 0, surface.size).set(new Uint8Array(staging.getMappedRange()));
    staging.destroy();
  }
}

self.onmessage = async ({ data: { port, control } }) => {
  const lose = (reason) => {
    console.error('VPU on WebGPU stopped:', reason);
    Atomics.store(control, 1, 1);
    Atomics.notify(control, 0);
  };
  try {
    const adapter = await navigator.gpu?.requestAdapter({ powerPreference: 'high-performance' });
    if (!adapter) throw new Error('no WebGPU adapter');
    const device = await adapter.requestDevice();
    const gpu = new Gpu(device);
    device.lost.then((info) => lose(info.message || 'device lost'));
    device.onuncapturederror = ({ error }) => lose(error.message);
    port.onmessage = async ({ data }) => {
      try {
        gpu.run(data.commands);
        if (data.read === undefined) return;
        await gpu.read(data.read, data.out);
        Atomics.add(control, 0, 1);
        Atomics.notify(control, 0);
      } catch (error) {
        lose(error);
      }
    };
    const { vendor = '', architecture = '' } = adapter.info ?? {};
    self.postMessage({ ready: true, adapter: `${vendor} ${architecture}`.trim() });
  } catch (error) {
    self.postMessage({ ready: false, reason: error.message });
  }
};
