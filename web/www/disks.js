// Disk images behind the drives, read synchronously by the emulator worker.
// The opened file is never changed: writes stay in memory until the user
// saves a copy.

const CHUNK = 64 * 1024;
/** Unmodified chunks kept per disk (32 MiB). */
const MAX_CLEAN = 512;

/** A disk over `source`, a Blob (in a worker) or a Uint8Array. */
export class Disk {
  constructor(source, { name, kind, readOnly = false }) {
    this.source = source;
    this.name = name;
    this.kind = kind;
    this.readOnly = readOnly;
    this.size = source instanceof Uint8Array ? source.length : source.size;
    /** Chunk number -> bytes, least recently used first. */
    this.clean = new Map();
    this.dirty = new Map();
  }

  get modified() {
    return this.dirty.size > 0;
  }

  #load(number) {
    const start = number * CHUNK;
    if (this.source instanceof Uint8Array) {
      return this.source.slice(start, start + CHUNK);
    }
    return new Uint8Array(new FileReaderSync().readAsArrayBuffer(this.source.slice(start, start + CHUNK)));
  }

  #chunk(number) {
    const dirty = this.dirty.get(number);
    if (dirty) return dirty;
    let chunk = this.clean.get(number);
    if (chunk) {
      this.clean.delete(number);
    } else {
      chunk = this.#load(number);
      if (this.clean.size >= MAX_CLEAN) this.clean.delete(this.clean.keys().next().value);
    }
    this.clean.set(number, chunk);
    return chunk;
  }

  /** Call `use(chunk, start in chunk, start in the transfer, length)`. */
  #each(offset, length, use) {
    for (let done = 0; done < length;) {
      const at = offset + done;
      const inside = at % CHUNK;
      const count = Math.min(CHUNK - inside, length - done);
      use(Math.floor(at / CHUNK), inside, done, count);
      done += count;
    }
  }

  read(offset, out) {
    if (offset + out.length > this.size) return false;
    this.#each(offset, out.length, (number, inside, done, count) => {
      out.set(this.#chunk(number).subarray(inside, inside + count), done);
    });
    return true;
  }

  write(offset, data) {
    if (this.readOnly || offset + data.length > this.size) return false;
    this.#each(offset, data.length, (number, inside, done, count) => {
      const chunk = this.#chunk(number);
      this.clean.delete(number);
      this.dirty.set(number, chunk);
      chunk.set(data.subarray(done, done + count), inside);
    });
    return true;
  }

  /** The image with the writes applied. */
  toBlob() {
    const parts = [];
    let start = 0;
    for (const number of [...this.dirty.keys()].sort((a, b) => a - b)) {
      const at = number * CHUNK;
      if (at > start) parts.push(this.source.slice(start, at));
      parts.push(this.dirty.get(number).slice());
      start = at + this.dirty.get(number).length;
    }
    if (start < this.size) parts.push(this.source.slice(start, this.size));
    return new Blob(parts, { type: 'application/octet-stream' });
  }
}
