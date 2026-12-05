// The server prints a URL with the token in its fragment, which never leaves the
// browser. It is kept for reloads of this tab.
const fragment = new URLSearchParams(location.hash.slice(1)).get('token');
if (fragment) {
  sessionStorage.setItem('slink-token', fragment);
  history.replaceState(null, '', location.pathname);
}
export const token = sessionStorage.getItem('slink-token') ?? '';

export async function request(path, { method = 'GET', json, body, query } = {}) {
  const url = query ? `${path}?${new URLSearchParams(query)}` : path;
  const headers = { 'X-SLINK-Token': token };
  if (json !== undefined) {
    headers['Content-Type'] = 'application/json';
    body = JSON.stringify(json);
  }
  const response = await fetch(url, { method, headers, body });
  if (!response.ok) {
    const detail = await response.json().then((r) => r.detail, () => null);
    throw new Error(typeof detail === 'string' ? detail : `HTTP ${response.status}`);
  }
  return response.headers.get('content-type')?.startsWith('application/json') ? response.json() : response.blob();
}

export function openSocket(path) {
  const socket = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}${path}`);
  socket.binaryType = 'arraybuffer';
  socket.addEventListener('open', () => socket.send(token), { once: true });
  return socket;
}

export function notice(message, error = true) {
  const target = document.getElementById('notice');
  target.textContent = message;
  target.className = error ? 'error' : '';
  clearTimeout(notice.timer);
  notice.timer = setTimeout(() => { target.textContent = ''; }, 8000);
}
