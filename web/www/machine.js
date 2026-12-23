// Loads cpt32_web.wasm and wraps its C ABI. Used by worker.js in the browser
// and by the tests in Node, so nothing here depends on either.

export const CPU_KINDS = ['pipeline', 'scalar', 'cached', 'cached-relaxed', 'jit-relaxed'];
export const DISK_KINDS = ['fdd', 'hdd'];
const OPTIONS = { cpu: 0, ramMib: 1, clockMhz: 2, gpu: 3, gpuTiming: 4, realtime: 5 };
export const QUERIES = {
  status: 0, registers: 1, disassembly: 2, memory: 3, memoryMap: 4,
  vpu: 5, sgc: 6, translate: 7, disks: 8, capture: 9,
};
export const IMAGES = {
  vpuColor: 0, vpuDepth: 1, vpuDisplay: 2, texture: 3, sgcCommand: 4, sgcDisplay: 5,
};

/** Regions the JIT compiled: modules that share our memory and call table. */
class JitHost {
  constructor() {
    this.free = [];
    this.compiled = 0;
    this.compileMs = 0;
  }

  attach(exports) {
    this.table = exports.__indirect_function_table;
    this.imports = { e: { m: exports.memory, t: this.table } };
  }

  /** Returns the table index of the module's function, 0 on failure. */
  compile(bytes) {
    const start = performance.now();
    try {
      const { f } = new WebAssembly.Instance(new WebAssembly.Module(bytes), this.imports).exports;
      const index = this.free.pop() ?? this.table.grow(64) + this.#reserve(64);
      this.table.set(index, f);
      this.compiled++;
      return index;
    } catch (error) {
      console.error('JIT: cannot compile a region', error);
      return 0;
    } finally {
      this.compileMs += performance.now() - start;
    }
  }

  /** After growing by `count`: keep all but the first slot for later. */
  #reserve(count) {
    const end = this.table.length;
    for (let index = end - 1; index > end - count; index--) this.free.push(index);
    return 0;
  }

  release(index) {
    this.table.set(index, null);
    this.free.push(index);
  }
}

export class Machine {
  /** `gpu`: null, or { command(words, data), read(surface, out) -> boolean, lost }. */
  static async create(source, { gpu = null } = {}) {
    const machine = new Machine();
    machine.gpu = gpu;
    machine.disks = [null, null, null, null];
    machine.jit = new JitHost();
    const u8 = (ptr, len) => new Uint8Array(machine.wasm.memory.buffer, ptr, len);
    const imports = {
      now_ms: () => performance.now(),
      unix_ms: () => Date.now(),
      random: () => crypto.getRandomValues(new Uint32Array(1))[0],
      jit_compile: (ptr, len) => machine.jit.compile(u8(ptr, len)),
      jit_free: (index) => machine.jit.release(index),
      gpu_available: () => (machine.gpu && !machine.gpu.lost ? 1 : 0),
      gpu_command: (words, count, data, len) => {
        machine.gpu?.command(
          new Uint32Array(machine.wasm.memory.buffer, words, count).slice(),
          u8(data, len).slice(),
        );
      },
      gpu_read: (surface, ptr, len) => (machine.gpu?.read(surface, u8(ptr, len)) ? 1 : 0),
      disk_read: (slot, offset, ptr, len) => (machine.disks[slot]?.read(offset, u8(ptr, len)) ? 1 : 0),
      disk_write: (slot, offset, ptr, len) => (machine.disks[slot]?.write(offset, u8(ptr, len)) ? 1 : 0),
    };
    const result = await WebAssembly.instantiate(source, { cpt32: imports });
    machine.wasm = (result.instance ?? result).exports;
    machine.jit.attach(machine.wasm);
    return machine;
  }

  #withBytes(bytes, use) {
    const ptr = this.wasm.cpt32_alloc(bytes.length);
    new Uint8Array(this.wasm.memory.buffer, ptr, bytes.length).set(bytes);
    const result = use(ptr, bytes.length);
    this.wasm.cpt32_free(ptr, bytes.length);
    return result;
  }

  #textBytes() {
    const { memory, cpt32_text_ptr, cpt32_text_len } = this.wasm;
    return new Uint8Array(memory.buffer, cpt32_text_ptr(), cpt32_text_len()).slice();
  }

  /** Options by name (`cpu` by its kind name), for the next power on. */
  configure(options) {
    for (const [name, value] of Object.entries(options)) {
      const number = name === 'cpu' ? CPU_KINDS.indexOf(value) : Number(value);
      if (!this.wasm.cpt32_option(OPTIONS[name], number)) {
        throw new Error(`bad machine option ${name}: ${value}`);
      }
    }
  }

  setBios(bytes) {
    this.#withBytes(bytes, this.wasm.cpt32_set_bios);
  }

  setProgram(bytes) {
    this.#withBytes(bytes, this.wasm.cpt32_set_program);
  }

  insertDisk(slot, disk) {
    this.disks[slot] = disk;
    const kind = DISK_KINDS.indexOf(disk.kind);
    if (!this.wasm.cpt32_insert_disk(slot, kind, disk.size, disk.readOnly ? 1 : 0)) {
      this.ejectDisk(slot);
      throw new Error(`${disk.name}: the size must be a non-zero multiple of 512 bytes`);
    }
  }

  ejectDisk(slot) {
    this.wasm.cpt32_eject_disk(slot);
    this.disks[slot] = null;
  }

  powerOn() {
    if (!this.wasm.cpt32_power_on()) throw new Error(new TextDecoder().decode(this.#textBytes()));
  }

  powerOff() {
    this.wasm.cpt32_power_off();
  }

  /** Runs a frame; true if a breakpoint stopped it. A budget of 0 runs it whole. */
  runFrame(budgetMs = 0) {
    return this.wasm.cpt32_run_frame(budgetMs) !== 0;
  }

  /** { width, height, pixels } of the screen; `pixels` is a view, copy to keep. */
  screen() {
    const ptr = this.wasm.cpt32_render();
    const width = this.wasm.cpt32_width();
    const height = this.wasm.cpt32_height();
    return { width, height, pixels: new Uint8ClampedArray(this.wasm.memory.buffer, ptr, width * height * 4) };
  }

  /** A debugger picture as above but copied, or null. */
  image(what, id = 0) {
    const ptr = this.wasm.cpt32_image(IMAGES[what], id);
    if (!ptr) return null;
    const width = this.wasm.cpt32_image_width();
    const height = this.wasm.cpt32_image_height();
    const pixels = new Uint8ClampedArray(this.wasm.memory.buffer, ptr, width * height * 4).slice();
    return { width, height, pixels };
  }

  /** Interleaved stereo at 48 kHz (a view). */
  audio(frames) {
    return new Float32Array(this.wasm.memory.buffer, this.wasm.cpt32_audio(frames), frames * 2);
  }

  query(what, a = 0, b = 0) {
    this.wasm.cpt32_query(QUERIES[what], a, b);
    return JSON.parse(new TextDecoder().decode(this.#textBytes()));
  }

  uartTake() {
    return this.wasm.cpt32_uart_take() ? this.#textBytes() : new Uint8Array(0);
  }

  uartSend(bytes) {
    this.#withBytes(bytes, this.wasm.cpt32_uart_send);
  }

  /** False if this CPU has no breakpoints. */
  setBreakpoints(addresses) {
    const bytes = new Uint8Array(new Uint32Array(addresses).buffer);
    return this.#withBytes(bytes, (ptr) => this.wasm.cpt32_set_breakpoints(ptr, addresses.length)) !== 0;
  }
}
