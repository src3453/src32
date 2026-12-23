// Speed of the wasm build in Node:
//   node web/tests/bench.mjs [cpu,cpu...] [frames]
// Runs foundation/tests/perf/bench_emu.c on Foundation (web/README.md says how
// to build build/web-bench/foundation.img).
import { at, bootDisk, runFrames, type } from './guest.mjs';

const [kinds = 'jit-relaxed,cached-relaxed', frames = '180'] = process.argv.slice(2);
for (const cpu of kinds.split(',')) {
  const machine = await bootDisk(at('build/web-bench/foundation.img'), { cpu });
  const bootStart = performance.now();
  runFrames(machine, 420);
  const bootMs = performance.now() - bootStart;
  type(machine, 'bench_emu\n');
  const before = machine.query('status');
  const start = performance.now();
  runFrames(machine, Number(frames));
  const ms = performance.now() - start;
  const after = machine.query('status');
  const native = after.jit && after.jit.native_instructions - before.jit.native_instructions;
  const executed = after.instructions - before.instructions;
  console.log(
    `${cpu}: boot ${bootMs.toFixed(0)} ms, busy ${ms.toFixed(0)} ms for ${frames} frames,`
      + ` ${(executed / ms / 1000).toFixed(1)} MIPS, ${((after.running_cycles - before.running_cycles) / ms / 1000).toFixed(1)} MHz`,
    after.jit ? `native ${((native / executed) * 100).toFixed(1)}% ${JSON.stringify(after.jit)}` : '',
  );
}
