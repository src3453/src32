import { FitAddon } from '@xterm/addon-fit';
import { Terminal } from '@xterm/xterm';
import '@xterm/xterm/css/xterm.css';
import { openSocket } from './api.js';

// An xterm.js view of one of slinkd's byte ports ('term' or 'aux').
export class Stream {
  constructor(name, element, onChange = () => {}) {
    this.name = name;
    this.onChange = onChange;
    this.socket = null;
    this.terminal = new Terminal({
      fontFamily: 'Consolas, "Cascadia Mono", "MS Gothic", monospace',
      fontSize: 14,
      scrollback: 5000,
      theme: { background: '#0b0e11' },
    });
    const fit = new FitAddon();
    this.terminal.loadAddon(fit);
    this.terminal.open(element);
    new ResizeObserver(() => { if (element.clientWidth) fit.fit(); }).observe(element);
    const encoder = new TextEncoder();
    this.terminal.onData((data) => this.send(encoder.encode(data)));
    this.terminal.onBinary((data) => this.send(Uint8Array.from(data, (c) => c.charCodeAt(0))));
  }

  get connected() {
    return this.socket !== null;
  }

  send(bytes) {
    if (this.socket?.readyState === WebSocket.OPEN) this.socket.send(bytes);
  }

  connect() {
    if (this.socket) return;
    const socket = openSocket(`/ws/stream/${this.name}`);
    this.socket = socket;
    socket.addEventListener('message', (event) => this.terminal.write(new Uint8Array(event.data)));
    socket.addEventListener('close', () => {
      if (this.socket === socket) this.socket = null;
      this.onChange();
    });
    this.onChange();
  }

  disconnect() {
    this.socket?.close();
    this.socket = null;
    this.onChange();
  }
}
