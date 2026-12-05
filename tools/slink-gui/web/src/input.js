import { notice, openSocket } from './api.js';

const $ = (id) => document.getElementById(id);
const WIDTH = 640;
const HEIGHT = 480;

let socket = null;
let ready = false;
let pointer = null;
const held = new Set();
const pads = new Map(); // slot -> last state sent

function send(message) {
  if (ready && socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify(message));
}

// Everything held on the board is let go.
function release() {
  held.clear();
  pads.clear();
  pointer = null;
  send({ t: 'reset' });
}

function position(event) {
  const box = $('pad').getBoundingClientRect();
  const clamp = (v, max) => Math.max(0, Math.min(max - 1, Math.round(v)));
  return {
    x: clamp(((event.clientX - box.left) * WIDTH) / box.width, WIDTH),
    y: clamp(((event.clientY - box.top) * HEIGHT) / box.height, HEIGHT),
  };
}

function move(event) {
  const now = position(event);
  const dx = pointer ? now.x - pointer.x : 0;
  const dy = pointer ? now.y - pointer.y : 0;
  pointer = now;
  send({ t: 'move', ...now, dx, dy });
}

function key(event, down) {
  event.preventDefault();
  if (down === held.has(event.code)) return; // auto-repeat
  if (down) held.add(event.code); else held.delete(event.code);
  send({ t: 'key', code: event.code, down });
}

function pollPads() {
  if (!ready) return;
  if (document.activeElement === $('pad') && document.hasFocus()) {
    const found = new Set();
    for (const gamepad of navigator.getGamepads()) {
      if (!gamepad || gamepad.mapping !== 'standard' || gamepad.index > 3) continue;
      found.add(gamepad.index);
      const message = {
        t: 'pad', slot: gamepad.index, connected: true,
        buttons: gamepad.buttons.map((b) => Math.round(b.value * 256) / 256),
        axes: gamepad.axes.map((a) => Math.round(a * 128) / 128),
      };
      const state = JSON.stringify(message);
      if (pads.get(gamepad.index) !== state) {
        pads.set(gamepad.index, state);
        send(message);
      }
    }
    for (const slot of pads.keys()) {
      if (!found.has(slot)) {
        pads.delete(slot);
        send({ t: 'pad', slot, connected: false });
      }
    }
  }
  requestAnimationFrame(pollPads);
}

function stop() {
  socket?.close();
}

function start() {
  const opened = openSocket('/ws/input');
  socket = opened;
  $('input-toggle').textContent = '終了';
  $('input-state').textContent = '接続中…';
  opened.addEventListener('message', (event) => {
    if (event.data !== 'ready') return;
    ready = true;
    $('input-state').textContent = '送信中。下の領域にフォーカスがある間だけ送ります。';
    $('pad').focus();
    pollPads();
  });
  opened.addEventListener('close', (event) => {
    ready = false;
    socket = null;
    held.clear();
    pads.clear();
    $('input-toggle').textContent = '開始';
    $('input-state').textContent = '停止中';
    if (event.reason) notice(`入力: ${event.reason}`);
  });
}

export function setupInput() {
  const area = $('pad');
  $('input-toggle').addEventListener('click', () => (socket ? stop() : start()));
  area.addEventListener('keydown', (event) => key(event, true));
  area.addEventListener('keyup', (event) => key(event, false));
  area.addEventListener('pointermove', move);
  area.addEventListener('pointerleave', () => { pointer = null; });
  area.addEventListener('pointerdown', (event) => {
    event.preventDefault();
    area.focus();
    area.setPointerCapture(event.pointerId);
    move(event);
    send({ t: 'button', button: event.button, down: true });
  });
  area.addEventListener('pointerup', (event) => {
    move(event);
    send({ t: 'button', button: event.button, down: false });
  });
  area.addEventListener('contextmenu', (event) => event.preventDefault());
  area.addEventListener('auxclick', (event) => event.preventDefault());
  area.addEventListener('wheel', (event) => {
    event.preventDefault();
    // PeC: 120 per notch, positive away from the user (or to the right).
    if (event.deltaY) send({ t: 'wheel', amount: -Math.sign(event.deltaY) * 120 });
    if (event.deltaX) send({ t: 'wheel', amount: Math.sign(event.deltaX) * 120, horizontal: true });
  }, { passive: false });
  area.addEventListener('blur', release);
  window.addEventListener('blur', release);
}
