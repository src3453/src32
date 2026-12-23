// Emulator worker: owns the machine, paces its frames and answers app.js.
// Messages from the page are { id?, type, ...arguments }; one with an id gets
// { id, result } or { id, error } back.
import { Machine } from './machine.js';
import { Disk } from './disks.js';
import { GpuLink } from './gpu-link.js';
import { createDisplay } from './display.js';

const FRAME_MS = 1000 / 60;
/** CPU time per frame when speed follows the host (the rest is drawing). */
const BUDGET_MS = 11;
const SAMPLES = 800;
const STATUS_MS = 200;

let machine;
let display;
let gpu = null;
let audioPort = null;
/** 'off', 'running' or 'paused'. */
let state = 'off';
let strict = false;
let breakpoints = [];
/** One-shot breakpoint of "step over" and "run to". */
let target = null;
let deadline = 0;
let timer = 0;
let lastStatus = { at: 0, cycles: 0, frames: 0, busy: 0 };
let busyMs = 0;

function setState(next, reason = null) {
  state = next;
  clearTimeout(timer);
  sendStatus();
  const halted = state === 'paused' && !machine.query('status').running;
  postMessage({ type: 'state', state, reason, halted });
  if (state === 'running') {
    deadline = performance.now();
    schedule();
  }
}

function schedule() {
  timer = setTimeout(tick, Math.max(0, deadline - performance.now()));
}

function tick() {
  const start = performance.now();
  // Skip what was missed after a long stall instead of catching up.
  deadline = Math.max(deadline + FRAME_MS, start - 3 * FRAME_MS);
  try {
    const hit = machine.runFrame(strict ? 0 : BUDGET_MS);
    present();
    if (hit) {
      const reached = target !== null && machine.query('status').pc === target;
      clearTarget();
      setState('paused', reached ? 'step' : 'breakpoint');
      return;
    }
    if (audioPort) {
      const block = machine.audio(SAMPLES).slice();
      audioPort.postMessage(block, [block.buffer]);
    }
  } catch (error) {
    fail(error);
    return;
  }
  busyMs += performance.now() - start;
  if (start - lastStatus.at >= STATUS_MS) sendStatus();
  schedule();
}

/** A trap in the emulator core leaves it unusable until the next power on. */
function fail(error) {
  console.error(error);
  setState('off');
  postMessage({ type: 'error', message: `エミュレータが停止しました: ${error.message}` });
}

function present() {
  display.show(machine.screen());
  gpu?.flush();
  const lamps = machine.wasm.cpt32_take_lamps();
  const serial = machine.uartTake();
  postMessage({ type: 'frame', lamps, serial });
}

function sendStatus() {
  const now = performance.now();
  const status = state === 'off' ? null : machine.query('status');
  const seconds = (now - lastStatus.at) / 1000;
  postMessage({
    type: 'status',
    status,
    mhz: status && state === 'running' ? Math.max(0, status.cycles - lastStatus.cycles) / seconds / 1e6 : 0,
    fps: status && state === 'running' ? Math.max(0, status.frames - lastStatus.frames) / seconds : 0,
    load: Math.min(1, (busyMs - lastStatus.busy) / 1000 / seconds),
    disks: status ? machine.query('disks') : [],
    dirty: machine.disks.map((disk) => disk?.modified ?? false),
    host: { compileMs: machine.jit.compileMs, gpuWaitMs: gpu?.waitMs ?? 0, memory: machine.wasm.memory.buffer.byteLength },
  });
  lastStatus = { at: now, cycles: status?.cycles ?? 0, frames: status?.frames ?? 0, busy: busyMs };
}

function applyBreakpoints() {
  const all = target === null ? breakpoints : [...new Set([...breakpoints, target])];
  return machine.setBreakpoints(all);
}

function clearTarget() {
  if (target !== null) {
    target = null;
    applyBreakpoints();
  }
}

function needMachine() {
  if (state === 'off') throw new Error('電源が入っていません');
}

const handlers = {
  async init({ canvas, port, control }) {
    if (port) gpu = new GpuLink(port, control);
    const [wasm, shown] = await Promise.all([
      fetch(new URL('cpt32_web.wasm', import.meta.url)).then((response) => {
        if (!response.ok) throw new Error(`cpt32_web.wasm: HTTP ${response.status}`);
        return response.arrayBuffer();
      }),
      createDisplay(canvas),
    ]);
    display = shown;
    machine = await Machine.create(wasm, { gpu });
    return { crt: display.hasCrt };
  },
  configure({ options }) {
    const { strict: exact, ...rest } = options;
    if (exact !== undefined) strict = exact;
    machine.configure(rest);
  },
  /** `bios` or `program`: what runs at power on. */
  boot({ bios = null, program = null }) {
    machine.setBios(new Uint8Array(bios ?? []));
    machine.setProgram(new Uint8Array(program ?? []));
  },
  power({ on }) {
    clearTimeout(timer);
    clearTarget();
    if (on) {
      state = 'off';
      machine.powerOn();
      lastStatus = { at: performance.now(), cycles: 0, frames: 0, busy: busyMs };
      setState('running');
    } else {
      machine.powerOff();
      display.show({ width: 320, height: 240, pixels: new Uint8ClampedArray(320 * 240 * 4) });
      setState('off');
    }
  },
  pause() {
    if (state === 'running') setState('paused', 'user');
  },
  resume() {
    needMachine();
    if (state === 'paused') setState('running');
  },
  step({ count = 1 }) {
    needMachine();
    if (state === 'running') setState('paused', 'user');
    machine.wasm.cpt32_step(count);
    present();
    setState('paused', 'step');
  },
  frame() {
    needMachine();
    const hit = machine.runFrame(0);
    present();
    setState('paused', hit ? 'breakpoint' : 'step');
  },
  runTo({ address }) {
    needMachine();
    target = address;
    if (!applyBreakpoints()) {
      target = null;
      throw new Error('この CPU 方式ではブレークポイントを使えません');
    }
    setState('running');
  },
  breakpoints({ addresses }) {
    breakpoints = addresses;
    return applyBreakpoints();
  },
  insert({ slot, blob, name, kind, readOnly }) {
    machine.insertDisk(slot, new Disk(blob, { name, kind, readOnly }));
  },
  eject({ slot }) {
    machine.ejectDisk(slot);
  },
  save({ slot }) {
    return machine.disks[slot].toBlob();
  },
  query({ what, a, b }) {
    return state === 'off' ? null : machine.query(what, a, b);
  },
  image({ what, imageId }) {
    return state === 'off' ? null : machine.image(what, imageId);
  },
  poke({ kind, address, value }) {
    needMachine();
    machine.wasm.cpt32_poke(kind, address, value);
  },
  key({ usage, down }) {
    machine.wasm.cpt32_key(usage, down ? 1 : 0);
  },
  pointer({ x, y }) {
    machine.wasm.cpt32_mouse_position(x, y);
  },
  button({ button, down }) {
    machine.wasm.cpt32_mouse_button(button, down ? 1 : 0);
  },
  wheel({ vertical, horizontal }) {
    machine.wasm.cpt32_mouse_wheel(vertical, horizontal);
  },
  serial({ bytes }) {
    machine.uartSend(bytes);
  },
  audio({ port }) {
    audioPort = port;
  },
  resize({ width, height }) {
    display.resize(width, height);
  },
  crt({ on }) {
    display.crt = on;
    if (state !== 'running' && display.last) display.show(machine.screen());
  },
};

let ready = null;
self.onmessage = async ({ data }) => {
  const { id, type } = data;
  try {
    if (type !== 'init') await ready;
    const pending = handlers[type](data);
    if (type === 'init') ready = pending;
    const result = await pending;
    if (id !== undefined) postMessage({ type: 'reply', id, result });
  } catch (error) {
    if (id !== undefined) postMessage({ type: 'reply', id, error: error.message });
    else console.error(type, error);
  }
};
