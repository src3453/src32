// Helpers for running guests in Node.
import { existsSync, readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { Machine } from '../www/machine.js';
import { Disk } from '../www/disks.js';

export const ROOT = new URL('../../', import.meta.url);
export const at = (path) => fileURLToPath(new URL(path, ROOT));
export const WASM = at('web/www/cpt32_web.wasm');
export const FOUNDATION = at('target/foundation-boot/foundation.img');
export const has = (...paths) => paths.every(existsSync);

/** A machine that boots a disk image through the BIOS, or `program` with it. */
export async function bootDisk(imagePath, options = {}, { program, ...host } = {}) {
  const machine = await Machine.create(readFileSync(WASM), host);
  machine.configure(options);
  if (program) machine.setProgram(readFileSync(program));
  else machine.setBios(readFileSync(at('assets/bios.rom')));
  const image = new Uint8Array(readFileSync(imagePath));
  machine.insertDisk(0, new Disk(image, { name: imagePath, kind: 'hdd' }));
  machine.powerOn();
  return machine;
}

export function runFrames(machine, count) {
  for (let n = 0; n < count; n++) machine.runFrame();
}

/** Rows of the PCG text screen, like src32_testbench --dump-pcg. */
export function screenText(machine) {
  const read = (address, count) => machine.query('memory', address, count);
  const [mode] = read(0x8000f003, 1);
  const [columns, cell] = mode === 0 ? [40, 8] : [80, mode === 3 ? 16 : 8];
  const [low, high] = read(0x8000f00e, 2);
  const top = Math.floor((low | (high << 8)) / cell);
  const cells = read(0x10000000, columns * 30);
  return Array.from({ length: 30 }, (_, row) => {
    const start = ((top + row) % 30) * columns;
    const line = cells.slice(start, start + columns);
    return line.map((c) => (c >= 0x20 && c < 0x7f ? String.fromCharCode(c) : ' ')).join('').trimEnd();
  });
}

const PLAIN = '1234567890\n\0\0\0 -=[]\\\0;\'`,./';
const SHIFTED = '!@#$%^&*()\0\0\0\0 _+{}|\0:"~<>?';

/** Type ASCII text on the US keyboard, a few frames per key. */
export function type(machine, text) {
  const key = (usage, down) => {
    machine.wasm.cpt32_key(usage, down);
    runFrames(machine, 1);
  };
  for (const c of text) {
    const letter = c.toLowerCase().charCodeAt(0) - 97;
    const isLetter = letter >= 0 && letter < 26;
    const shift = isLetter ? c !== c.toLowerCase() : !PLAIN.includes(c);
    const usage = isLetter ? 4 + letter : 30 + (shift ? SHIFTED : PLAIN).indexOf(c);
    if (shift) key(225, 1);
    key(usage, 1);
    key(usage, 0);
    if (shift) key(225, 0);
  }
}
