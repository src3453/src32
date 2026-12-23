// The debugger pane. Each tab redraws itself from `emulator.call('query')`
// while it is visible.

const $ = (id) => document.getElementById(id);
const hex = (value, digits = 8) => (value >>> 0).toString(16).toUpperCase().padStart(digits, '0');
const kib = (bytes) => (bytes >= 1 << 20 ? `${(bytes / (1 << 20)).toFixed(1)} MiB` : `${Math.round(bytes / 1024)} KiB`);
const count = (value) => Math.round(value).toLocaleString('ja-JP');

/** Element with properties and children. */
function el(tag, props = {}, ...children) {
  const element = Object.assign(document.createElement(tag), props);
  element.append(...children);
  return element;
}

function table(headings, rows) {
  const cell = (tag) => (value) => el(tag, { textContent: value, className: typeof value === 'number' ? 'num' : '' });
  const line = (tag, values) => el('tr', {}, ...values.map(cell(tag)));
  return el('table', {}, ...(headings ? [line('th', headings)] : []), ...rows.map((row) => line('td', row)));
}

function facts(rows) {
  return el('table', {}, ...rows.map(([name, value]) => (
    el('tr', {}, el('th', { textContent: name }), el('td', { textContent: value })))));
}

const heading = (text) => el('h2', { textContent: text });

/** Terminal control sequences and carriage returns. */
const ESCAPES = /\x1b\[[0-9;?]*[A-Za-z]|\r/g;

/** An address typed by the user (hexadecimal, 0x optional), or null. */
function parseAddress(text) {
  const digits = text.trim().replace(/^0x/i, '').replaceAll('_', '');
  return /^[0-9a-f]{1,8}$/i.test(digits) ? parseInt(digits, 16) : null;
}

export function startDebugger(emulator, { attempt, machine, configure }) {
  const query = (what, a = 0, b = 0) => emulator.call('query', { what, a, b });
  let state = 'off';
  let status = null;
  const breakpoints = new Set();
  /** First disassembled address, or null to follow the PC. */
  let codeAt = null;
  let memoryAt = 0;
  let previousRegisters = [];
  let serial = '';
  const decoder = new TextDecoder();

  const sendBreakpoints = async () => {
    const supported = await emulator.call('breakpoints', { addresses: [...breakpoints] });
    if (!supported && breakpoints.size) throw new Error('pipeline ではブレークポイントは働きません');
  };

  // ---- Tabs: each returns the nodes to show, or null for "nothing new" ----

  /** Lines around the PC: enough of them stay put while stepping. */
  let codeStart = 0;

  async function code(registers) {
    const { pc } = registers;
    const bytes = registers.short ? 2 : 4;
    const from = codeAt ?? (pc >= codeStart && pc < codeStart + 20 * bytes ? codeStart : pc - 4 * bytes);
    codeStart = from >>> 0;
    const lines = await query('disassembly', codeStart, 26);
    return el('div', { className: 'code' }, ...(lines ?? []).map(({ a, t }) => {
      const line = el('div', { title: 'クリックでブレークポイント' }, el('span', { className: 'at', textContent: hex(a) }), t);
      line.classList.toggle('here', a === pc);
      line.classList.toggle('break', breakpoints.has(a));
      line.onclick = () => attempt(async () => {
        if (!breakpoints.delete(a)) breakpoints.add(a);
        try {
          await sendBreakpoints();
        } finally {
          refresh(true);
        }
      });
      return line;
    }));
  }

  async function cpu() {
    const registers = await query('registers');
    if (!registers) return [el('p', { textContent: '電源が入っていません。' })];
    const cells = registers.r.map((value, n) => {
      const changed = previousRegisters.length && previousRegisters[n] !== value;
      return el('span', { className: changed ? 'changed' : '' }, el('b', { textContent: `R${n}`.padEnd(4) }), hex(value));
    });
    previousRegisters = registers.r;
    const mode = `${registers.user ? 'User' : 'Supervisor'}${registers.short ? '、短縮命令' : ''}`;
    const [pending, enabled] = registers.irqc;
    const irqs = (mask) => Array.from({ length: 16 }, (_, n) => n).filter((n) => (mask >> n) & 1).join(', ') || 'なし';
    const list = [...breakpoints].sort((a, b) => a - b).map((address) => {
      const remove = el('button', { textContent: hex(address), title: '消す' });
      remove.onclick = () => {
        breakpoints.delete(address);
        attempt(sendBreakpoints).then(() => refresh(true));
      };
      return remove;
    });
    return [
      el('div', { className: 'registers' }, ...cells),
      el('h2', { textContent: `PC ${hex(registers.pc)}　${mode}${registers.running ? '' : '　HALT'}` }),
      await code(registers),
      ...(list.length ? [heading('ブレークポイント'), el('div', { className: 'bar' }, ...list)] : []),
      heading('割り込みとアドレス変換'),
      facts([
        ['割り込み許可', registers.ie ? 'あり' : 'なし'],
        ['保留中の IRQ', irqs(pending)],
        ['有効な IRQ', irqs(enabled)],
        ['直前の要因', `${registers.cause_text}（EPC ${hex(registers.epc)}）`],
        ['アドレス変換', registers.translating ? `有効（PTBR ${hex(registers.ptbr)}）` : '無効'],
      ]),
    ];
  }

  async function memory() {
    const bytes = await query('memory', memoryAt, 512);
    if (!bytes) return [el('p', { textContent: '電源が入っていません。' })];
    const rows = [];
    for (let at = 0; at < bytes.length; at += 16) {
      const row = bytes.slice(at, at + 16);
      const data = row.map((b, n) => (b === null ? '--' : hex(b, 2)) + (n % 4 === 3 ? ' ' : '')).join(' ');
      const text = row.map((b) => (b >= 0x20 && b < 0x7f ? String.fromCharCode(b) : '.')).join('');
      rows.push(`${hex(memoryAt + at)}  ${data} ${text}`);
    }
    const place = await query('translate', memoryAt);
    const map = await query('memoryMap');
    const regions = map.sort((a, b) => a.start - b.start).map(({ start, size, name }) => {
      const go = el('button', { textContent: hex(start) });
      go.onclick = () => showMemory(start);
      return el('tr', {}, el('td', {}, go), el('td', { textContent: kib(size) }), el('td', { textContent: name }));
    });
    return [
      el('pre', { textContent: rows.join('\n') }),
      el('p', { className: 'mono', textContent: place.error ? `変換できません（${place.error}）` : `物理 ${hex(place.physical)}` }),
      heading('メモリマップ'),
      el('table', {}, ...regions),
    ];
  }

  function showMemory(address) {
    memoryAt = (address & ~15) >>> 0;
    refresh(true);
  }

  async function picture(what, caption, imageId = 0) {
    const image = await emulator.call('image', { what, imageId });
    if (!image) return null;
    const canvas = el('canvas', { width: image.width, height: image.height });
    // Alpha is data here, so show the colors opaque.
    for (let n = 3; n < image.pixels.length; n += 4) image.pixels[n] = 255;
    canvas.getContext('2d').putImageData(new ImageData(image.pixels, image.width, image.height), 0, 0);
    return el('figure', {}, canvas, el('figcaption', { textContent: caption }));
  }

  let capture = false;

  function commandLog(log) {
    if (!log?.length) return el('p', { textContent: capture ? '記録したコマンドはありません。' : '記録していません。' });
    return table(['#', 'コマンド', '語'], log.slice(-60).reverse().map(({ seq, name, words, total, ok }) => (
      [seq, ok ? name : `${name}（エラー）`, words.slice(1, 7).map((w) => hex(w)).join(' ') + (total > 7 ? ' …' : '')])));
  }

  async function graphics() {
    const vpu = await query('vpu');
    if (!vpu) return [el('p', { textContent: '電源が入っていません。' })];
    const sgc = await query('sgc');
    const pictures = await Promise.all([
      picture('vpuColor', 'VPU 描画先'), picture('vpuDepth', 'VPU 深度（明るいほど手前）'),
      picture('sgcDisplay', 'SGC 表示面'),
      ...vpu.textures.slice(0, 12).map((t) => picture('texture', `テクスチャ ${t.id}　${t.width}×${t.height}`, t.id)),
    ]);
    const { gpu } = status ?? {};
    const program = (id) => (id === null ? '固定' : hex(id));
    const drawing = !vpu.gpu ? 'CPU' : gpu?.available ? `WebGPU（${emulator.gpu.adapter || '名称不明'}）` : `CPU（${emulator.gpu.reason ?? 'WebGPU が停止しました'}）`;
    return [
      heading('VPU（3D）'),
      facts([
        ['DRAW_V2 の実行', drawing],
        ['GPU 描画 / 読み戻し', gpu ? `${count(gpu.draws)} / ${count(gpu.readbacks)}` : ''],
        ['描画先', `${vpu.target.width}×${vpu.target.height}、色 ${hex(vpu.target.color, 6)}、深度 ${hex(vpu.target.depth, 6)}`],
        ['プログラム', `頂点 ${program(vpu.programs[0])}、画素 ${program(vpu.programs[1])}（登録 ${vpu.shaders.length}）`],
        ['テクスチャ', String(vpu.textures.length)],
        ['STATUS', hex(vpu.status)],
      ]),
      heading('SGC（2D）'),
      facts([
        ['出力', sgc.enabled ? sgc.resolution.join('×') : '停止'],
        ['スプライト', String(sgc.sprites)],
        ['STATUS', hex(sgc.status)],
      ]),
      heading('画像'),
      el('div', { className: 'pictures' }, ...pictures.filter(Boolean)),
      heading('VPU コマンド'), commandLog(vpu.log),
      heading('SGC コマンド'), commandLog(sgc.log),
    ];
  }

  async function disks() {
    const list = await query('disks');
    if (!list?.length) return [el('p', { textContent: 'ディスクが入っていません。' })];
    return [table(
      ['', '容量', '読み', '書き', 'エラー', '稼働率', '現在位置'],
      list.map((d) => [
        `${d.kind.toUpperCase()} dd${d.slot}`, kib(d.sectors * 512),
        `${count(d.reads)} 回 ${kib(d.sectors_read * 512)}`, `${count(d.writes)} 回 ${kib(d.sectors_written * 512)}`,
        d.errors, `${(d.busy_ratio * 100).toFixed(1)}%`, d.lba === null ? '' : `LBA ${d.lba}`,
      ]),
    )];
  }

  async function performanceTab() {
    if (!status) return [el('p', { textContent: '電源が入っていません。' })];
    const { jit, instructions, cycles, running_cycles: running, spin_skipped: skipped } = status;
    const { host } = lastStatus;
    return [
      facts([
        ['CPU 方式', status.cpu],
        ['進んだ速度', `${lastStatus.mhz.toFixed(1)} MHz / ${(status.clock_hz / 1e6).toFixed(0)} MHz`],
        ['フレーム', `${lastStatus.fps.toFixed(1)} fps（計 ${count(status.frames)}）`],
        ['実行命令', `${count(instructions)}（待ちループの省略 ${count(skipped)}）`],
        ['サイクル', `${count(cycles)}（停止中 ${(100 - (running / Math.max(1, cycles)) * 100).toFixed(1)}%）`],
        ['ホストの負荷', `${Math.round(lastStatus.load * 100)}%`],
        ['使用メモリ', kib(host.memory)],
        ['GPU の待ち時間', `${host.gpuWaitMs.toFixed(0)} ms`],
      ]),
      ...(jit ? [heading('JIT'), facts([
        ['変換した範囲', `${count(jit.blocks)}（${kib(jit.code_bytes)}）`],
        ['変換回数', `${count(jit.compilations)}（失敗 ${count(jit.failures)}）`],
        ['変換時間', `生成 ${jit.compile_ms.toFixed(0)} ms、ブラウザ ${host.compileMs.toFixed(0)} ms`],
        ['変換後の命令で実行', `${((jit.native_instructions / Math.max(1, instructions - skipped)) * 100).toFixed(1)}%`],
        ['無効化', count(jit.invalidations)],
        ['低速経路のメモリアクセス', count(jit.memory_helper_calls)],
      ])] : []),
    ];
  }

  // ---- Tabs with controls keep them outside the part that is redrawn -----

  function addressBar(label, submit, extra = []) {
    const input = el('input', { type: 'text', placeholder: '16 進アドレス', ariaLabel: label });
    const form = el('form', { className: 'bar' }, input, el('button', { textContent: '表示' }), ...extra);
    form.onsubmit = (event) => {
      event.preventDefault();
      const address = parseAddress(input.value);
      input.setCustomValidity(address === null ? '16 進数で入力してください' : '');
      if (form.reportValidity()) submit(address);
    };
    input.oninput = () => input.setCustomValidity('');
    return form;
  }

  function cpuControls() {
    const follow = el('button', { type: 'button', textContent: 'PC を追う' });
    follow.onclick = () => {
      codeAt = null;
      refresh(true);
    };
    return addressBar('逆アセンブルの開始アドレス', (address) => {
      codeAt = address & ~1;
      refresh(true);
    }, [follow]);
  }

  function captureControls() {
    const box = el('input', { type: 'checkbox', checked: capture });
    box.onchange = async () => {
      capture = box.checked;
      await query('capture', capture ? 1 : 0);
      refresh(true);
    };
    return el('label', { className: 'bar' }, box, 'コマンドを記録する');
  }

  function serialControls() {
    const input = el('input', { type: 'text', ariaLabel: '送る文字列' });
    const form = el('form', { className: 'bar' }, input, el('button', { textContent: '送る' }));
    form.onsubmit = (event) => {
      event.preventDefault();
      emulator.send('serial', { bytes: new TextEncoder().encode(`${input.value}\n`) });
      input.value = '';
    };
    return form;
  }

  function machineControls() {
    const field = (label, name, options, restart) => {
      const select = el('select', {}, ...options.map(([value, text]) => new Option(text, value)));
      select.value = String(machine[name]);
      select.onchange = () => attempt(() => configure({ [name]: options.find(([v]) => String(v) === select.value)[0] }));
      return el('tr', {}, el('th', { textContent: label }), el('td', {}, select), el('td', { textContent: restart ? '次の電源投入から' : '' }));
    };
    const onOff = [[true, '使う'], [false, '使わない']];
    return el(
      'table', {},
      field('CPU 方式', 'cpu', [
        ['jit-relaxed', 'JIT（最速）'], ['cached-relaxed', 'インタプリタ'], ['cached', 'インタプリタ（サイクル精密）'],
        ['scalar', 'スカラー'], ['pipeline', 'パイプライン（低速）'],
      ], true),
      field('クロック', 'clockMhz', [10, 24, 48, 96, 200].map((mhz) => [mhz, `${mhz} MHz`]), true),
      field('RAM', 'ramMib', [16, 32, 64].map((mib) => [mib, `${mib} MiB`]), true),
      field('遅いときの動作', 'strict', [[false, 'CPU を遅らせて画面と音を保つ'], [true, '全体を遅らせる']], false),
      field('VPU に WebGPU', 'gpu', onOff, false),
      field('描画時間の再現', 'gpuTiming', onOff, true),
    );
  }

  const serialOutput = el('pre', { className: 'serial' });
  const TABS = [
    { name: 'CPU', draw: cpu, controls: cpuControls },
    { name: 'メモリ', draw: memory, controls: () => addressBar('メモリのアドレス', showMemory) },
    { name: '画像', draw: graphics, controls: captureControls, slow: true },
    { name: 'ディスク', draw: disks },
    { name: 'シリアル', draw: async () => {
      if (serialOutput.textContent === serial && serialOutput.isConnected) return null;
      serialOutput.textContent = serial;
      return [serialOutput];
    }, controls: serialControls },
    { name: '性能', draw: performanceTab },
    { name: '構成', draw: async () => (live.childElementCount ? null : [machineControls()]) },
  ];
  const live = el('div');
  let tab = TABS[0];
  let drawing = false;
  let again = false;
  let lastDraw = 0;

  function select(next) {
    tab = next;
    live.replaceChildren();
    $('view').replaceChildren(...(tab.controls ? [tab.controls()] : []), live);
    for (const button of $('tabs').children) button.setAttribute('aria-selected', button.textContent === tab.name);
    refresh(true);
  }

  async function refresh(now = false) {
    if (!now && performance.now() - lastDraw < (tab.slow ? 1000 : 180)) return;
    if (drawing) {
      again ||= now;
      return;
    }
    // Leave the text alone while the user is selecting it.
    if (!now && !document.getSelection().isCollapsed && live.contains(document.getSelection().anchorNode)) return;
    drawing = true;
    lastDraw = performance.now();
    const drawn = tab;
    try {
      const nodes = await tab.draw();
      if (nodes && drawn === tab) live.replaceChildren(...nodes);
    } finally {
      drawing = false;
    }
    if (again) {
      again = false;
      refresh(true);
    }
  }

  for (const item of TABS) {
    const button = el('button', { textContent: item.name, role: 'tab' });
    button.onclick = () => select(item);
    $('tabs').append(button);
  }

  // ---- Run control -------------------------------------------------------

  const REASONS = { breakpoint: 'ブレークポイントで停止', step: '停止中', user: '停止中' };
  let lastStatus = null;
  emulator.addEventListener('state', ({ detail }) => {
    ({ state } = detail);
    const off = state === 'off';
    $('run').textContent = state === 'paused' ? '再開' : '停止';
    for (const id of ['run', 'step', 'over', 'frame']) $(id).disabled = off;
    $('state').textContent = off ? '電源オフ' : state === 'paused' ? REASONS[detail.reason] + (detail.halted ? '（HALT：割り込み待ち）' : '') : '';
    // A new machine starts without the log.
    if (state === 'running' && capture) query('capture', 1);
    refresh(true);
  });
  emulator.addEventListener('status', ({ detail }) => {
    lastStatus = detail;
    ({ status } = detail);
    if (state === 'running') refresh();
  });
  emulator.addEventListener('frame', ({ detail }) => {
    if (detail.serial.length) serial = (serial + decoder.decode(detail.serial, { stream: true })).replace(ESCAPES, '').slice(-100_000);
  });

  $('run').onclick = () => attempt(() => emulator.call(state === 'paused' ? 'resume' : 'pause'));
  $('step').onclick = () => attempt(() => emulator.call('step'));
  $('frame').onclick = () => attempt(() => emulator.call('frame'));
  $('over').onclick = () => attempt(async () => {
    const { pc } = await query('registers');
    const [line] = await query('disassembly', pc, 1);
    // Only calls come back to the next instruction.
    if (/^(JAL|SYSCALL)/.test(line.t)) await emulator.call('runTo', { address: pc + line.n });
    else await emulator.call('step');
  });
  select(tab);
}
