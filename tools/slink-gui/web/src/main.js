import { notice, openSocket, request, token } from './api.js';
import { refresh, setupFiles } from './files.js';
import { setupInput } from './input.js';
import { showTraffic } from './lamps.js';
import { Stream } from './terminal.js';
import './style.css';

const $ = (id) => document.getElementById(id);
const form = $('config');
const NUMBERS = ['baud', 'term', 'aux', 'api', 'input', 'segment_id'];
const SAVED = 'slink-config';

let status = { running: false };
let filesLoaded = false;
let lines = [];

// ---- configuration ----

function readConfig() {
  const config = {};
  for (const field of form.elements) {
    if (!field.name) continue;
    config[field.name] = field.type === 'checkbox' ? field.checked : field.value.trim();
  }
  for (const name of NUMBERS) config[name] = Number(config[name]);
  config.peer = config.peer.split(/\s+/).filter(Boolean);
  return config;
}

function writeConfig(config) {
  for (const field of form.elements) {
    if (!field.name || !(field.name in config)) continue;
    const value = config[field.name];
    if (field.type === 'checkbox') field.checked = value;
    else field.value = Array.isArray(value) ? value.join('\n') : value;
  }
}

async function scanPorts() {
  const ports = await request('/api/ports');
  $('ports').replaceChildren(...ports.map((p) => new Option(p.description, p.device)));
  return ports;
}

async function daemon(action, json) {
  try {
    await request(`/api/daemon/${action}`, { method: 'POST', json });
  } catch (error) {
    notice(error.message);
  }
}

// ---- status ----

const terminal = new Stream('term', document.querySelector('#term .terminal'));
const aux = new Stream('aux', document.querySelector('#aux .terminal'), () => {
  $('aux-toggle').textContent = aux.connected ? '切断' : '接続';
});

function apply(next) {
  const wasRunning = status.running;
  status = next;
  const linked = status.mode === 'slink';
  const [label, kind] = !status.running ? ['停止', 'off']
    : linked ? ['SLINK', 'slink']
      : status.mode === 'legacy' ? ['互換 UART', 'legacy'] : ['接続中', 'legacy'];
  $('state').textContent = label;
  $('state').className = `badge ${kind}`;
  $('detail').textContent = status.running ? status.config.port : status.error;
  $('start').textContent = status.running ? '再起動' : '起動';
  $('stop').disabled = !status.running;
  $('switch').disabled = !status.running || linked;

  const rows = [];
  if (status.running) {
    if (linked) rows.push(['相手', status.role], ['チャネル', status.channels.join(' ')]);
    const p = status.ports;
    rows.push(['端末', p.term], ['AUX', p.aux], ['ファイル', p.api], ['入力', p.input]);
  }
  $('info').replaceChildren(...rows.flatMap(([name, value]) => {
    const dt = document.createElement('dt');
    const dd = document.createElement('dd');
    dt.textContent = name;
    dd.textContent = value;
    return [dt, dd];
  }));

  if (status.running) terminal.connect();
  else if (wasRunning) {
    terminal.disconnect();
    aux.disconnect();
  }
  $('aux-toggle').disabled = !status.running;
  $('input-toggle').disabled = !linked;
  for (const element of document.querySelectorAll('#files button, #files input')) element.disabled = !linked;
  if (!linked) filesLoaded = false;
  else showFiles();
}

function showFiles() {
  if (!filesLoaded && status.mode === 'slink' && $('files').classList.contains('active')) {
    filesLoaded = true;
    refresh();
  }
}

// ---- log ----

function drawLog() {
  const shown = new Set([...document.querySelectorAll('#log [data-source]:checked')].map((c) => c.dataset.source));
  const view = $('lines');
  const follow = view.scrollTop + view.clientHeight >= view.scrollHeight - 4;
  view.textContent = lines.filter((l) => shown.has(l.source))
    .map((l) => `${l.time} [${l.source}] ${l.text}`).join('\n');
  if (follow) view.scrollTop = view.scrollHeight;
}

function watch() {
  const socket = openSocket('/ws/events');
  let first = true;
  socket.addEventListener('message', (event) => {
    const { status: next, logs, traffic } = JSON.parse(event.data);
    if (first) {
      first = false;
      lines = [];
      if (next.running) writeConfig(next.config);
    }
    if (logs.length) {
      lines = lines.concat(logs).slice(-2000);
      drawLog();
    }
    apply(next);
    showTraffic(traffic, next);
  });
  socket.addEventListener('close', () => {
    apply({ running: false, error: 'サーバーに接続できません' });
    setTimeout(watch, 1000);
  });
}

// ---- wiring ----

form.addEventListener('submit', (event) => {
  event.preventDefault();
  const config = readConfig();
  localStorage.setItem(SAVED, JSON.stringify(config));
  daemon(status.running ? 'restart' : 'start', config);
});
$('stop').addEventListener('click', () => daemon('stop'));
$('switch').addEventListener('click', () => daemon('switch'));
$('rescan').addEventListener('click', () => scanPorts().catch((error) => notice(error.message)));
$('aux-toggle').addEventListener('click', () => (aux.connected ? aux.disconnect() : aux.connect()));
$('clear-log').addEventListener('click', () => { lines = []; drawLog(); });
for (const box of document.querySelectorAll('#log [data-source]')) box.addEventListener('change', drawLog);

for (const tab of document.querySelectorAll('nav button')) {
  tab.addEventListener('click', () => {
    for (const element of document.querySelectorAll('nav button, main section')) element.classList.remove('active');
    tab.classList.add('active');
    $(tab.dataset.tab).classList.add('active');
    showFiles();
    if (tab.dataset.tab === 'log') $('lines').scrollTop = $('lines').scrollHeight;
  });
}

setupFiles();
setupInput();

try {
  writeConfig(JSON.parse(localStorage.getItem(SAVED) ?? '{}'));
} catch {
  localStorage.removeItem(SAVED);
}

if (token) {
  scanPorts().catch((error) => notice(error.message));
  watch();
} else {
  notice('サーバーが表示した URL（#token= 付き）を開いてください');
}
