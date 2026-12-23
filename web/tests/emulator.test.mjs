// node --test web/tests/emulator.test.mjs (after web/build.py; the guests
// need target/foundation-boot/foundation.img and skip without it).
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import { Disk } from '../www/disks.js';
import { Machine } from '../www/machine.js';
import { FOUNDATION, WASM, at, bootDisk, has, runFrames, screenText, type } from './guest.mjs';

const BENCH = at('build/web-bench/foundation.img');
const foundation = { skip: !has(WASM, FOUNDATION) && 'needs web/build.py and the Foundation image' };

test('a disk keeps writes apart from its image', async () => {
  const image = new Uint8Array(200 * 1024).fill(1);
  const disk = new Disk(image, { name: 'a', kind: 'fdd' });
  const written = new Uint8Array(1024).fill(7);
  // Across the edge of two cached chunks.
  disk.write(64 * 1024 - 512, written);
  assert.equal(disk.modified, true);
  const read = new Uint8Array(2048);
  disk.read(64 * 1024 - 1024, read);
  assert.deepEqual([read[0], read[512], read[1535], read[1536]], [1, 7, 7, 1]);
  assert.ok(image.every((byte) => byte === 1));
  const saved = new Uint8Array(await disk.toBlob().arrayBuffer());
  assert.equal(saved.length, image.length);
  assert.equal(saved.filter((byte) => byte === 7).length, 1024);
});

test('the WebAssembly JIT runs Foundation like the interpreter', foundation, async () => {
  const screens = [];
  for (const cpu of ['jit-relaxed', 'cached-relaxed']) {
    const machine = await bootDisk(FOUNDATION, { cpu, realtime: false });
    runFrames(machine, 330);
    type(machine, 'ls /bin\n');
    runFrames(machine, 60);
    type(machine, 'cp /bin/cat.wax /copy.wax\n');
    runFrames(machine, 60);
    type(machine, 'hexdump /copy.wax\n');
    runFrames(machine, 240);
    screens.push(screenText(machine));
    const { jit } = machine.query('status');
    if (cpu === 'jit-relaxed') {
      assert.ok(jit.compilations > 500, 'the JIT was used');
      assert.equal(jit.failures, 0);
    }
    assert.equal(machine.disks[0].modified, true);
  }
  assert.ok(screens[0].some((line) => /^[0-9A-F]{8}  /.test(line)), screens[0].join('\n'));
  assert.deepEqual(screens[0], screens[1]);
});

test('bench_emu computes its checksum on the JIT', { skip: !has(BENCH) && 'needs build/web-bench (web/README.md)' }, async () => {
  const machine = await bootDisk(BENCH, { cpu: 'jit-relaxed' });
  runFrames(machine, 330);
  type(machine, 'bench_emu\n');
  runFrames(machine, 1500);
  assert.match(new TextDecoder().decode(machine.uartTake()), /BENCH_EMU 9974D800/);
});

test('a breakpoint stops in front of its instruction', foundation, async () => {
  const machine = await bootDisk(FOUNDATION, { cpu: 'jit-relaxed' });
  runFrames(machine, 330);
  const { pc } = machine.query('registers');
  assert.equal(machine.setBreakpoints([pc]), true);
  let hit = false;
  for (let n = 0; n < 10 && !hit; n++) hit = machine.runFrame();
  assert.equal(hit, true);
  assert.equal(machine.query('registers').pc, pc);
});
