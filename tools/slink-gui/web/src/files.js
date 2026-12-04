import { notice, request } from './api.js';

const $ = (id) => document.getElementById(id);
const join = (dir, name) => `${dir.replace(/\/+$/, '')}/${name}`;
const parent = (path) => path.replace(/\/+$/, '').replace(/\/[^/]*$/, '') || '/';

let current = '/';
let working = false;

// One operation at a time: the board has one file session.
async function run(label, action) {
  if (working) return notice('前の操作が終わるまで待ってください');
  working = true;
  $('files').classList.add('working');
  $('busy').textContent = `${label}…`;
  try {
    await action();
  } catch (error) {
    notice(`${label}: ${error.message}`);
  } finally {
    working = false;
    $('files').classList.remove('working');
    $('busy').textContent = '';
  }
}

async function load(path) {
  const entries = await request('/api/files', { query: { path } });
  current = path;
  $('path').value = path;
  $('entries').replaceChildren(...entries.map(row));
}

function button(text, onClick) {
  const element = document.createElement('button');
  element.textContent = text;
  element.addEventListener('click', onClick);
  return element;
}

// File names come from the board: they only ever become text.
function row(entry) {
  const path = join(current, entry.name);
  const line = document.createElement('tr');
  const name = line.insertCell();
  const size = line.insertCell();
  const actions = line.insertCell();
  size.className = 'size';
  actions.className = 'actions';
  if (entry.dir) {
    name.append(button(`${entry.name}/`, () => run('読み込み', () => load(path))));
    name.firstChild.className = 'link';
  } else {
    name.textContent = entry.name;
    size.textContent = entry.size.toLocaleString();
    actions.append(button('保存', () => download(path, entry.name)));
  }
  actions.append(
    button('名前変更', () => {
      const next = prompt('新しい名前またはパス', entry.name);
      if (!next || next === entry.name) return;
      run('名前変更', async () => {
        await request('/api/files/rename', {
          method: 'POST', json: { old: path, new: next.startsWith('/') ? next : join(current, next) },
        });
        await load(current);
      });
    }),
    button('削除', () => {
      if (!confirm(`ボードの ${path} を削除します。元に戻せません。`)) return;
      run('削除', async () => {
        await request('/api/files', { method: 'DELETE', query: { path, directory: entry.dir } });
        await load(current);
      });
    }),
  );
  return line;
}

function download(path, name) {
  run(`${name} を取得`, async () => {
    const blob = await request('/api/files/content', { query: { path } });
    const link = document.createElement('a');
    link.href = URL.createObjectURL(blob);
    link.download = name;
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  });
}

function upload(list) {
  const files = [...list];
  if (!files.length) return;
  const into = current;
  run('アップロード', async () => {
    const existing = new Set((await request('/api/files', { query: { path: into } })).map((e) => e.name));
    for (const [index, file] of files.entries()) {
      if (existing.has(file.name) && !confirm(`${join(into, file.name)} を上書きします。`)) continue;
      $('busy').textContent = `アップロード ${index + 1}/${files.length}: ${file.name}`;
      await request('/api/files/content', { method: 'PUT', query: { path: join(into, file.name) }, body: file });
    }
    await load(into);
  });
}

export const refresh = () => run('読み込み', () => load(current));

export function setupFiles() {
  $('refresh').addEventListener('click', refresh);
  $('up').addEventListener('click', () => run('読み込み', () => load(parent(current))));
  $('go').addEventListener('submit', (event) => {
    event.preventDefault();
    run('読み込み', () => load($('path').value || '/'));
  });
  $('mkdir').addEventListener('click', () => {
    const name = prompt('フォルダ名');
    if (name) {
      run('フォルダ作成', async () => {
        await request('/api/files/mkdir', { method: 'POST', json: { path: join(current, name) } });
        await load(current);
      });
    }
  });
  $('upload').addEventListener('change', (event) => {
    upload(event.target.files);
    event.target.value = '';
  });
  $('drop').addEventListener('dragover', (event) => event.preventDefault());
  $('drop').addEventListener('drop', (event) => {
    event.preventDefault();
    upload(event.dataTransfer.files);
  });
}
