// The worker of vpu.html.
import { Machine } from '/machine.js';
import { Disk } from '/disks.js';
import { GpuLink } from '/gpu-link.js';

const load = async (path) => new Uint8Array(await (await fetch(path)).arrayBuffer());
/** HID usages of the characters the commands use. */
const usage = (c) => (c === '\n' ? 40 : c === ' ' ? 44 : c === '-' ? 45 : c.charCodeAt(0) - 93);

/** Both runs see the same input in the same frames. */
function run(machine, frames) {
  for (let n = 0; n < frames; n++) machine.runFrame(0);
}

self.onmessage = async ({ data: { port, control } }) => {
  const link = new GpuLink(port, control);
  const [wasm, bios, image] = await Promise.all([load('/cpt32_web.wasm'), load('/bios.rom'), load('/foundation.img')]);
  for (const command of ['gldemo', 'gldemo -t', 'pbrdemo']) {
    const machines = [];
    for (const gpu of [link, null]) {
      const machine = await Machine.create(wasm.slice(), { gpu });
      machine.configure({ cpu: 'jit-relaxed', gpu: gpu !== null, realtime: false });
      machine.setBios(bios);
      machine.insertDisk(0, new Disk(image, { name: 'foundation', kind: 'hdd' }));
      machine.powerOn();
      run(machine, 330);
      for (const c of `${command}\n`) {
        machine.wasm.cpt32_key(usage(c), 1);
        run(machine, 1);
        machine.wasm.cpt32_key(usage(c), 0);
        run(machine, 1);
      }
      run(machine, 200);
      machines.push(machine);
    }
    let differing = 0;
    let largest = 0;
    let lit = 0;
    const SAMPLES = 5;
    for (let n = 0; n < SAMPLES; n++) {
      const [a, b] = machines.map((machine) => {
        run(machine, 7);
        const { pixels, width, height } = machine.screen();
        return { pixels: pixels.slice(), width, height };
      });
      if (a.width !== b.width) throw new Error('different screen modes');
      for (let at = 0; at < a.pixels.length; at += 4) {
        const difference = Math.max(...[0, 1, 2].map((c) => Math.abs(a.pixels[at + c] - b.pixels[at + c])));
        if (difference) differing++;
        largest = Math.max(largest, difference);
        if (a.pixels[at] + a.pixels[at + 1] + a.pixels[at + 2] > 150) lit++;
      }
    }
    const [onGpu, onCpu] = machines.map((machine) => machine.query('status').gpu);
    postMessage({ command, gpuDraws: onGpu.draws, cpuRunDraws: onCpu.draws, differing, largest, lit, lost: link.lost });
  }
  postMessage('done');
};
