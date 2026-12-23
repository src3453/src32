// The front panel: power, drives, screen, keyboard, sound.
import { Emulator } from './emulator.js';
import { HID } from './keys.js';
import { startDebugger } from './debugger.js';

const $ = (id) => document.getElementById(id);
const BAYS = [
  { label: 'HDD 0', kind: 'hdd' }, { label: 'HDD 1', kind: 'hdd' },
  { label: 'FDD 0', kind: 'fdd' }, { label: 'FDD 1', kind: 'fdd' },
];
const CHOICES = 'cpt32-machine';

const emulator = await Emulator.start($('screen')).catch((error) => {
  showMessage(`起動できません: ${error.message}`);
  throw error;
});
globalThis.cpt32 = emulator; // for the browser console and the tests

function showMessage(text) {
  $('message').textContent = text ?? '';
  $('message').hidden = !text;
}

/** Run an action of the user; show why it failed. */
export async function attempt(action) {
  try {
    showMessage(null);
    return await action();
  } catch (error) {
    showMessage(error.message);
    return undefined;
  }
}

async function download(path) {
  const response = await fetch(path);
  if (!response.ok) throw new Error(`${path}: HTTP ${response.status}`);
  return response;
}

function pickFile(accept) {
  const input = $('file');
  input.accept = accept;
  input.value = '';
  return new Promise((resolve) => {
    input.onchange = () => resolve(input.files[0]);
    input.oncancel = () => resolve(undefined);
    input.click();
  });
}

// ---- What to boot -------------------------------------------------------

const media = await download('media.json').then((response) => response.json())
  .catch(() => ({ bios: null, disks: [], programs: [] }));
/** Programs by the value of their <option>. */
const programs = new Map(media.programs.map((program) => [
  `program:${program.file}`,
  { name: program.name, load: async () => (await download(program.file)).arrayBuffer() },
]));

function fillBoot(selected) {
  const options = [...programs].map(([value, { name }]) => new Option(name, value));
  if (media.bios) options.unshift(new Option('ディスク（BIOS）', 'disk'));
  $('boot').replaceChildren(...options);
  $('boot').value = selected;
}

async function selectBoot() {
  const program = programs.get($('boot').value);
  if (program) await emulator.call('boot', { program: await program.load() });
  else await emulator.call('boot', { bios: await (await download(media.bios)).arrayBuffer() });
}

async function openProgram(file) {
  const value = `file:${file.name}`;
  programs.set(value, { name: file.name, load: () => file.arrayBuffer() });
  fillBoot(value);
  await selectBoot();
  await power(true);
}

// ---- Power --------------------------------------------------------------

let powered = false;
let paused = false;

async function power(on) {
  if (on) startAudio();
  await emulator.call('power', { on });
  if (on) $('screen').focus();
}

$('power').onclick = () => attempt(() => power(!powered));
$('reset').onclick = () => attempt(() => power(true));
$('boot').onchange = () => attempt(async () => {
  await selectBoot();
  await power(true);
});
$('open-program').onclick = async () => {
  const file = await pickFile('.bin,.wax');
  if (file) attempt(() => openProgram(file));
};

emulator.addEventListener('state', ({ detail: { state } }) => {
  powered = state !== 'off';
  paused = state === 'paused';
  $('power').setAttribute('aria-pressed', powered);
  $('lamp-power').classList.toggle('on', powered);
  if (!powered) {
    showSpeed(null);
    $('lcd').textContent = '';
  }
});
emulator.addEventListener('error', ({ detail }) => showMessage(detail.message));

// ---- Drives -------------------------------------------------------------

/** The disk in each bay: { name, blob, readOnly }. */
const inserted = [null, null, null, null];

const bays = BAYS.map(({ label, kind }, slot) => {
  const bay = document.createElement('div');
  bay.className = 'bay';
  bay.innerHTML = `
    <span class="name"></span><i class="lamp"></i>
    <button class="slot empty"></button>
    <span class="actions"><button class="eject" disabled>取り出す</button><button class="save" disabled>保存</button></span>`;
  const part = (name) => bay.querySelector(name);
  part('.name').textContent = label;
  part('.slot').title = 'イメージファイルを選ぶ（ここへドロップもできます）';
  part('.slot').onclick = async () => {
    const file = await pickFile('');
    if (file) attempt(() => insert(slot, file, file.name));
  };
  part('.eject').onclick = () => attempt(() => eject(slot));
  part('.save').title = '書き込みを反映したイメージをダウンロードする';
  part('.save').onclick = () => attempt(() => save(slot));
  bay.ondragover = (event) => event.preventDefault();
  bay.ondrop = (event) => {
    event.preventDefault();
    event.stopPropagation();
    const file = event.dataTransfer.files[0];
    if (file) attempt(() => insert(slot, file, file.name));
  };
  $('bays').append(bay);
  return { kind, lamp: part('.lamp'), slot: part('.slot'), eject: part('.eject'), save: part('.save') };
});

function showBay(slot, dirty = false) {
  const disk = inserted[slot];
  const bay = bays[slot];
  bay.slot.textContent = disk ? disk.name + (dirty ? '（変更あり）' : '') : '空';
  bay.slot.classList.toggle('empty', !disk);
  bay.eject.disabled = !disk;
  bay.save.disabled = !dirty;
  bay.dirty = dirty;
}

async function insert(slot, blob, name) {
  if (!confirmLoss(slot)) return;
  await emulator.call('insert', { slot, blob, name, kind: bays[slot].kind, readOnly: false });
  inserted[slot] = { name };
  showBay(slot);
}

async function eject(slot) {
  if (!confirmLoss(slot)) return;
  await emulator.call('eject', { slot });
  inserted[slot] = null;
  showBay(slot);
}

function confirmLoss(slot) {
  return !bays[slot].dirty || confirm(`${inserted[slot].name} への書き込みは保存されていません。破棄しますか？`);
}

async function save(slot) {
  const link = document.createElement('a');
  link.href = URL.createObjectURL(await emulator.call('save', { slot }));
  link.download = inserted[slot].name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 60_000);
}

window.addEventListener('beforeunload', (event) => {
  if (bays.some((bay) => bay.dirty)) event.preventDefault();
});
window.addEventListener('dragover', (event) => event.preventDefault());
window.addEventListener('drop', (event) => {
  event.preventDefault();
  const file = event.dataTransfer.files[0];
  if (file && /\.(bin|wax)$/i.test(file.name)) attempt(() => openProgram(file));
  else if (file) attempt(() => insert(0, file, file.name));
});

// ---- Status -------------------------------------------------------------

const SEGMENTS = ['5 3h8v2h-8z', '14 5h2v9h-2z', '14 16h2v9h-2z', '5 25h8v2h-8z', '2 16h2v9h-2z', '2 5h2v9h-2z', '5 14h8v2h-8z'];
/** Lit segments of each digit, bit n = SEGMENTS[n]. */
const DIGITS = [0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f];
$('mhz').innerHTML = [0, 1, 2].map((digit) => (
  `<g transform="translate(${3 + digit * 21})">${SEGMENTS.map((d) => `<path class="seg" d="M${d}"/>`).join('')}</g>`
)).join('');
const segments = [...$('mhz').querySelectorAll('g')].map((digit) => [...digit.children]);

function showSpeed(mhz) {
  const text = mhz === null ? '   ' : String(Math.min(999, Math.round(mhz))).padStart(3);
  $('mhz').setAttribute('aria-label', mhz === null ? '消灯' : `${text.trim()} MHz`);
  segments.forEach((digit, place) => {
    const lit = text[place] === ' ' ? 0 : DIGITS[Number(text[place])];
    digit.forEach((segment, bit) => segment.classList.toggle('on', ((lit >> bit) & 1) !== 0));
  });
}
showSpeed(null);

/** What the LCD says about the last disk access. */
let access = '';

emulator.addEventListener('frame', ({ detail: { lamps } }) => {
  bays.forEach(({ lamp }, slot) => {
    const read = (lamps >> slot) & 1;
    const write = (lamps >> (slot + 4)) & 1;
    lamp.classList.toggle('on', Boolean(read | write));
    lamp.classList.toggle('write', Boolean(write));
  });
});

let previousDisks = [];
emulator.addEventListener('status', ({ detail }) => {
  detail.dirty.forEach((dirty, slot) => {
    if (inserted[slot] && dirty !== bays[slot].dirty) showBay(slot, dirty);
  });
  if (!detail.status) return;
  for (const disk of detail.disks) {
    const before = previousDisks.find(({ slot }) => slot === disk.slot);
    const wrote = disk.writing || disk.sectors_written > before?.sectors_written;
    const read = disk.busy || disk.sectors_read > before?.sectors_read;
    if (before && (wrote || read)) {
      const moved = (wrote ? disk.sectors_written : disk.sectors_read) / 2;
      const lba = disk.lba === null ? '' : ` LBA ${disk.lba}`;
      access = `${BAYS[disk.slot].label} ${wrote ? 'WRITE' : 'READ'} ${Math.round(moved)}K${lba}`;
    }
  }
  previousDisks = detail.disks;
  showSpeed(detail.mhz);
  const { running } = detail.status;
  const load = Math.round(detail.load * 100);
  $('lcd').textContent = `${paused ? 'STOP' : running ? 'RUN ' : 'HALT'} ${detail.fps.toFixed(0).padStart(2)}fps  HOST ${load}%\n${access}`;
});

// ---- Keyboard, mouse, sound, picture ------------------------------------

const screen = $('screen');
const held = new Set();
screen.addEventListener('keydown', (event) => {
  const usage = HID[event.code];
  if (usage === undefined || event.metaKey) return;
  event.preventDefault();
  if (!event.repeat) {
    held.add(usage);
    emulator.send('key', { usage, down: true });
  }
});
screen.addEventListener('keyup', (event) => {
  const usage = HID[event.code];
  if (held.delete(usage)) emulator.send('key', { usage, down: false });
});
screen.addEventListener('blur', () => {
  held.forEach((usage) => emulator.send('key', { usage, down: false }));
  held.clear();
});

/** The guest's pointer moves on 640x480 in every video mode. */
function movePointer(event) {
  const box = screen.getBoundingClientRect();
  const place = (value, size, limit) => Math.max(0, Math.min(limit - 1, Math.floor((value / size) * limit)));
  emulator.send('pointer', {
    x: place(event.clientX - box.left, box.width, 640),
    y: place(event.clientY - box.top, box.height, 480),
  });
}
/** DOM button -> PeC button (left, right, middle). */
const BUTTONS = [0, 2, 1, 3, 4];
screen.addEventListener('pointermove', movePointer);
screen.addEventListener('pointerdown', (event) => {
  startAudio();
  screen.setPointerCapture(event.pointerId);
  movePointer(event);
  emulator.send('button', { button: BUTTONS[event.button], down: true });
});
screen.addEventListener('pointerup', (event) => {
  emulator.send('button', { button: BUTTONS[event.button], down: false });
});
screen.addEventListener('contextmenu', (event) => event.preventDefault());
screen.addEventListener('wheel', (event) => {
  event.preventDefault();
  emulator.send('wheel', { vertical: -Math.sign(event.deltaY), horizontal: Math.sign(event.deltaX) });
}, { passive: false });

let volume = null;
/** Browsers allow sound only after a click or key press. */
async function startAudio() {
  if (volume || !navigator.userActivation?.hasBeenActive) return;
  const context = new AudioContext({ sampleRate: 48000 });
  volume = context.createGain();
  volume.gain.value = $('volume').value / 100;
  await context.audioWorklet.addModule(new URL('audio.js', import.meta.url));
  const node = new AudioWorkletNode(context, 'cpt32-audio', { numberOfInputs: 0, outputChannelCount: [2] });
  node.connect(volume).connect(context.destination);
  const { port1, port2 } = new MessageChannel();
  node.port.postMessage(port1, [port1]);
  emulator.send('audio', { port: port2 }, [port2]);
}
$('volume').oninput = () => {
  if (volume) volume.gain.value = $('volume').value / 100;
};

new ResizeObserver(([entry]) => {
  const width = Math.round(entry.contentRect.width * devicePixelRatio);
  if (width) emulator.send('resize', { width, height: Math.round((width * 3) / 4) });
}).observe(screen);
$('crt').disabled = !emulator.features.crt;
$('crt').onchange = () => emulator.send('crt', { on: $('crt').checked });
$('fullscreen').onclick = () => {
  screen.parentElement.requestFullscreen();
  screen.focus();
};

// ---- Start --------------------------------------------------------------

/** Machine options, kept for the next visit. */
export const machine = {
  cpu: 'jit-relaxed', clockMhz: 48, ramMib: 16, gpu: true, gpuTiming: false, strict: false,
  ...JSON.parse(localStorage.getItem(CHOICES) ?? '{}'),
};
export async function configure(changes) {
  await emulator.call('configure', { options: changes });
  Object.assign(machine, changes);
  localStorage.setItem(CHOICES, JSON.stringify(machine));
}

startDebugger(emulator, { attempt, machine, configure });
await attempt(() => configure(machine));
BAYS.forEach((_, slot) => showBay(slot));
await attempt(async () => {
  for (const { file, name, slot } of media.disks) {
    await insert(slot, await (await download(file)).blob(), name);
  }
  if (!media.bios && !programs.size) {
    fillBoot('');
    return;
  }
  fillBoot(media.bios && media.disks.length ? 'disk' : programs.keys().next().value ?? 'disk');
  await selectBoot();
  await power(true);
});
