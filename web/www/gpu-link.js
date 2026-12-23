// The emulator worker's end of the GPU worker (gpu.js): queues commands and
// blocks for readbacks. Needs SharedArrayBuffer (a cross-origin isolated page).

/** Commands are handed over when this many bytes are queued. */
const BATCH_BYTES = 4 << 20;
/** The device counts as lost if a readback takes longer. */
const TIMEOUT_MS = 10_000;

export class GpuLink {
  constructor(port, control) {
    this.port = port;
    this.control = control;
    this.commands = [];
    this.bytes = 0;
    this.shared = new SharedArrayBuffer(640 * 480 * 4);
    this.waitMs = 0;
  }

  get lost() {
    return Atomics.load(this.control, 1) !== 0;
  }

  command(words, data) {
    this.commands.push([words, data]);
    this.bytes += data.length;
    if (this.bytes > BATCH_BYTES) this.flush();
  }

  flush(request = {}) {
    if (!this.commands.length && request.read === undefined) return;
    const transfer = this.commands.flatMap(([words, data]) => [words.buffer, data.buffer]);
    this.port.postMessage({ commands: this.commands, ...request }, transfer);
    this.commands = [];
    this.bytes = 0;
  }

  read(surface, out) {
    if (this.lost) return false;
    if (this.shared.byteLength < out.length) this.shared = new SharedArrayBuffer(out.length);
    const start = performance.now();
    const before = Atomics.load(this.control, 0);
    this.flush({ read: surface, out: this.shared });
    while (Atomics.load(this.control, 0) === before && !this.lost) {
      if (Atomics.wait(this.control, 0, before, 1000) === 'timed-out'
        && performance.now() - start > TIMEOUT_MS) {
        Atomics.store(this.control, 1, 1);
      }
    }
    this.waitMs += performance.now() - start;
    if (this.lost) return false;
    out.set(new Uint8Array(this.shared, 0, out.length));
    return true;
  }
}
