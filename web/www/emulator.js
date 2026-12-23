// The page's handle on the workers: requests with replies, and events.
export class Emulator extends EventTarget {
  #replies = new Map();
  #next = 1;

  static async start(canvas) {
    const emulator = new Emulator();
    emulator.worker = new Worker(new URL('worker.js', import.meta.url), { type: 'module' });
    emulator.worker.onmessage = ({ data }) => emulator.#receive(data);
    emulator.worker.onerror = (event) => emulator.#receive({ type: 'error', message: event.message });
    emulator.gpu = await startGpu();
    const { port, control } = emulator.gpu;
    const offscreen = canvas.transferControlToOffscreen();
    emulator.features = await emulator.call('init', { canvas: offscreen, port, control }, [offscreen, ...(port ? [port] : [])]);
    return emulator;
  }

  #receive(data) {
    if (data.type === 'reply') {
      const { resolve, reject } = this.#replies.get(data.id);
      this.#replies.delete(data.id);
      if (data.error) reject(new Error(data.error));
      else resolve(data.result);
    } else {
      this.dispatchEvent(new CustomEvent(data.type, { detail: data }));
    }
  }

  /** Ask the worker and wait for the answer. */
  call(type, args = {}, transfer = []) {
    const id = this.#next++;
    this.worker.postMessage({ ...args, id, type }, transfer);
    return new Promise((resolve, reject) => this.#replies.set(id, { resolve, reject }));
  }

  /** Tell the worker something that needs no answer. */
  send(type, args = {}, transfer = []) {
    this.worker.postMessage({ ...args, type }, transfer);
  }
}

/** { port, control, adapter } of a running GPU worker, or { reason }. */
async function startGpu() {
  if (!navigator.gpu) return { reason: 'このブラウザは WebGPU に対応していません' };
  if (!crossOriginIsolated) return { reason: 'ページが cross-origin isolated ではありません（web/serve.py で配信してください）' };
  const worker = new Worker(new URL('gpu.js', import.meta.url), { type: 'module' });
  const { port1, port2 } = new MessageChannel();
  const control = new Int32Array(new SharedArrayBuffer(8));
  const answer = await new Promise((resolve) => {
    worker.onmessage = ({ data }) => resolve(data);
    worker.onerror = (event) => resolve({ ready: false, reason: event.message });
    worker.postMessage({ port: port1, control }, [port1]);
  });
  if (!answer.ready) return { reason: answer.reason };
  return { port: port2, control, adapter: answer.adapter };
}
