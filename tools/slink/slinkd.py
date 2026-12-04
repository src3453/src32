#!/usr/bin/env python3
"""slinkd: the one program that opens the board's serial line (doc/spec_SLINK.md §11.4).

    python tools/slink/slinkd.py --port COM5 --interactive
    python tools/slink/slinkd.py --port tcp:127.0.0.1:5700 --slink --peer 127.0.0.1:32032

It starts in legacy UART mode and switches to SLINK only when something needs
it (--slink, a CNET option, an AUX or file client). Everything it serves is
bound to 127.0.0.1:

    terminal   TCP (--term): raw terminal bytes in either mode
    AUX        TCP (--aux): /dev/uart0
    files      TCP (--api): CFP messages for tools/slink/slinkfs.py. The
               client first sends the token (--token-file) and a newline and
               reads "OK\\n"; then each message is u16 length + CFP message.
    CNET       a node on a UDP segment (--peer / --multicast)
    input      TCP (--input): keyboard, mouse and pads for the board, used by
               tools/slink/slinkinput.py; same login as the file port, then
               u16 length + PERIPH message (spec §7.4)
It also sets the board's clock (UTC) on every connection unless --no-time.
"""
import argparse
import os
from pathlib import Path
import queue
import random
import secrets
import socket
import struct
import sys
import threading
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'l3p'))
import slink  # noqa: E402

CNET_QUEUE = 64
DEFAULT_TOKEN = Path.home() / '.cpt32' / 'slinkd.token'


def log(*args):
    print(time.strftime('%H:%M:%S'), *args, file=sys.stderr, flush=True)


# ---- the line ----

class TcpLine:
    """The emulator's UART (--uart-tcp)."""

    def __init__(self, host, port, timeout=10.0):
        deadline = time.monotonic() + timeout
        while True:
            try:
                self.sock = socket.create_connection((host, port), timeout=1)
                break
            except OSError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.05)
        self.sock.settimeout(None)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def read(self):
        return self.sock.recv(4096)

    def write(self, data):
        self.sock.sendall(data)

    def close(self):
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()


class SerialLine:
    def __init__(self, port, baud):
        import serial  # pyserial

        line = serial.Serial()
        line.port, line.baudrate, line.timeout = port, baud, 0.05
        # Asserting DTR or RTS clears the FPGA configuration: keep both low
        # from before the port is opened.
        line.dtr = False
        line.rts = False
        line.open()
        self.line = line
        self.closed = False

    def read(self):
        while not self.closed:
            data = self.line.read(max(1, self.line.in_waiting))
            if data:
                return data
        return b''

    def write(self, data):
        self.line.write(data)

    def close(self):
        self.closed = True
        time.sleep(0.1)
        self.line.close()


def open_line(spec, baud):
    if spec.startswith('tcp:'):
        host, _, port = spec[4:].rpartition(':')
        return TcpLine(host or '127.0.0.1', int(port))
    return SerialLine(spec, baud)


# ---- local TCP services ----

class Client:
    """One accepted connection with its own writer thread, so a slow client
    never stalls the line."""

    def __init__(self, sock):
        self.sock = sock
        self.pending = queue.Queue(maxsize=4096)
        self.thread = threading.Thread(target=self._write, daemon=True)
        self.thread.start()

    def send(self, data):
        try:
            self.pending.put_nowait(data)
        except queue.Full:
            self.close()

    def _write(self):
        while True:
            data = self.pending.get()
            if data is None:
                break
            try:
                self.sock.sendall(data)
            except OSError:
                break
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()

    def close(self):
        try:
            self.pending.put_nowait(None)
        except queue.Full:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


class Server:
    """Accepts on 127.0.0.1 and posts ('open'|'data'|'close', server, client, bytes)."""

    def __init__(self, name, port, events):
        self.name = name
        self.events = events
        self.sock = socket.socket()
        try:
            if os.name != 'nt':  # a restart must not wait for TIME_WAIT
                self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.sock.bind(('127.0.0.1', port))
            self.sock.listen()
        except BaseException:
            self.sock.close()
            raise
        self.port = self.sock.getsockname()[1]
        self.clients = []
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                sock, _ = self.sock.accept()
            except OSError:
                return
            client = Client(sock)
            self.events.put(('open', self, client, b''))
            threading.Thread(target=self._read, args=(client,), daemon=True).start()

    def _read(self, client):
        while True:
            try:
                data = client.sock.recv(4096)
            except OSError:
                data = b''
            if not data:
                break
            self.events.put(('data', self, client, data))
        self.events.put(('close', self, client, b''))

    def broadcast(self, data):
        for client in self.clients:
            client.send(data)

    def close(self):
        self.sock.close()
        for client in self.clients:
            client.close()


# ---- the daemon ----

class Daemon:
    def __init__(self, args):
        self.args = args
        self.events = queue.Queue(maxsize=1024)
        self.stop = threading.Event()
        self.line = open_line(args.port, args.baud)
        try:
            self._setup()
        except BaseException:
            # A program that embeds the daemon lives on: give the line and the
            # ports back.
            for name in ('term', 'aux', 'api', 'input', 'segment', 'log_file'):
                resource = getattr(self, name, None)
                if resource:
                    resource.close()
            self.line.close()
            raise

    def _setup(self):
        args = self.args
        cnet = bool(args.peer or args.multicast)
        self.session = slink.HostSession(want=args.slink or cnet)
        self.session.on_terminal = self._terminal
        self.session.on_log = self._log
        self.session.on_mode = self._mode
        self.session.on_up = self._up
        self.session.on_down = self._down
        self.session.on_data = self._data
        self.session.link.on_garbage = lambda chunk: log(f'[slink] {len(chunk)} undecodable bytes')
        self.term = Server('term', args.term, self.events)
        self.aux = Server('aux', args.aux, self.events)
        self.api = Server('api', args.api, self.events)
        self.token = secrets.token_hex(16)
        token_file = Path(args.token_file)
        token_file.parent.mkdir(parents=True, exist_ok=True)
        token_file.write_text(self.token + '\n')
        try:
            os.chmod(token_file, 0o600)
        except OSError:
            pass
        self.api_client = None
        self.api_ready = False
        self.api_buffer = bytearray()
        self.log_file = open(args.log_file, 'ab') if args.log_file else None
        self.console_out = None  # set by the interactive terminal
        self.input = Server('input', args.input, self.events)
        self.input_client = None
        self.input_ready = False  # None until the token line has arrived
        self.input_buffer = bytearray()
        self.segment = None
        self.cnet_pending = []
        self.cnet_lock = threading.Lock()
        self.board_node = None
        if cnet:
            self._open_segment()

    def _open_segment(self):
        import l3p

        args = self.args
        self.segment = l3p.Segment(
            l3p.parse_hostport(args.bind, 32032), segment_id=args.segment_id,
            multicast=l3p.parse_hostport(args.multicast) if args.multicast else None,
            peers=[l3p.parse_hostport(p) for p in args.peer])
        self.net = l3p.parse_node(args.net)
        self.node = l3p.parse_node(args.node) if args.node else -1
        self.seed = random.getrandbits(32)
        self.segment.on_frame = self._from_segment
        self.segment.start()

    # -- CNET --

    def _from_segment(self, frame):  # the segment's thread
        if len(frame) < 8:
            return
        dst = struct.unpack('>H', frame[:2])[0]
        if dst != 0xFFFF and self.board_node is not None and dst != self.board_node:
            return
        with self.cnet_lock:
            if len(self.cnet_pending) < CNET_QUEUE:
                self.cnet_pending.append(frame)

    def _pump_cnet(self):
        # One DATA frame waits in the link at a time; the rest stay here, where
        # they can be dropped when the board does not keep up.
        while self.session.mode == 'slink' and not self.session.link.queued(slink.CH_CNET):
            with self.cnet_lock:
                if not self.cnet_pending:
                    return
                frame = self.cnet_pending.pop(0)
            if not self.session.send(slink.CH_CNET, b'\x00' + frame):
                return

    # -- session callbacks --

    def _terminal(self, data):
        self.term.broadcast(data)
        if self.console_out:
            self.console_out(data)

    def _log(self, payload):
        if self.log_file:
            self.log_file.write(payload)
            self.log_file.flush()
        text = b'[log] ' + payload.rstrip(b'\r\n') + b'\r\n'
        self.term.broadcast(text)
        if self.console_out:
            self.console_out(text)
        elif self.args.verbose:
            log('[log]', payload.decode('utf-8', 'replace').rstrip())

    def _mode(self, mode, reason):
        if mode in ('slink', 'legacy'):
            log(f'[slink] {mode} mode' + (f' ({reason})' if reason else ''))

    def _up(self, role, channels):
        log(f'[slink] connected: role {role}, channels 0x{channels:X}')
        if self.segment:
            self.board_node = None
            self.session.send(slink.CH_CNET, b'\x01' + struct.pack(
                '>BBHiI', 1, 0, self.net, self.node, self.seed))
        self._api_start()
        if not self.args.no_time:
            self.send_time()
        self._input_start()

    def send_time(self):
        now = time.time_ns()
        self.session.send(slink.CH_PERIPH, b'\x04' + struct.pack('>QI', now // 10**9, now % 10**9))

    def _down(self, reason):
        self.board_node = None
        with self.cnet_lock:
            self.cnet_pending.clear()
        if self.api_client:
            self.api_client.close()
        if self.input_client and self.input_ready:
            self.input_client.close()

    def _data(self, chan, payload):
        if chan == slink.CH_CNET:
            if self.segment and payload[:1] == b'\x00' and len(payload) >= 9:
                frame = payload[1:]
                source = struct.unpack('>H', frame[2:4])[0]
                if source not in (0, 0xFFFF):
                    self.board_node = source
                self.segment.send(frame)
        elif chan == slink.CH_FILE:
            if self.api_client and self.api_ready:
                self.api_client.send(struct.pack('>H', len(payload)) + payload)
        elif chan == slink.CH_AUX:
            self.aux.broadcast(payload)

    # -- clients --

    def _want(self):
        self.session.want = True

    def _api_start(self):
        client = self.api_client
        if not client or self.api_ready is None or self.api_ready or self.session.mode != 'slink':
            return
        if not self.session.link.peer_channels >> slink.CH_FILE & 1:
            client.send(b'NOFS\n')
            client.close()
            return
        self.api_ready = True
        client.send(b'OK\n')
        self._api_forward()

    def _api_data(self, client, data):
        if client is not self.api_client:
            return
        self.api_buffer += data
        if self.api_ready is None:  # the token line
            line, newline, rest = bytes(self.api_buffer).partition(b'\n')
            if not newline and len(line) <= 64:
                return
            if not newline or not secrets.compare_digest(line.strip(), self.token.encode()):
                log('[slink] file client refused: bad token')
                client.close()
                return
            self.api_buffer = bytearray(rest)
            self.api_ready = False
            self._want()
            self._api_start()
        elif self.api_ready:
            self._api_forward()

    def _api_forward(self):
        while len(self.api_buffer) >= 2:
            size = struct.unpack('>H', self.api_buffer[:2])[0]
            if size > slink.MTU:
                self.api_client.close()
                return
            if len(self.api_buffer) < 2 + size:
                return
            message = bytes(self.api_buffer[2:2 + size])
            del self.api_buffer[:2 + size]
            self.session.send(slink.CH_FILE, message)

    # -- input --

    def _input_start(self):
        client = self.input_client
        if not client or self.input_ready is None or self.input_ready or self.session.mode != 'slink':
            return
        if not self.session.link.peer_channels >> slink.CH_PERIPH & 1:
            client.send(b'NOCH\n')
            client.close()
            return
        self.input_ready = True
        client.send(b'OK\n')
        self._input_forward()

    def _input_data(self, client, data):
        if client is not self.input_client:
            return
        self.input_buffer += data
        if self.input_ready is None:  # the token line
            line, newline, rest = bytes(self.input_buffer).partition(b'\n')
            if not newline and len(line) <= 64:
                return
            if not newline or not secrets.compare_digest(line.strip(), self.token.encode()):
                log('[slink] input client refused: bad token')
                client.close()
                return
            self.input_buffer = bytearray(rest)
            self.input_ready = False
            self._want()
            self._input_start()
        elif self.input_ready:
            self._input_forward()

    def _input_forward(self):
        while len(self.input_buffer) >= 2:
            size = struct.unpack('>H', self.input_buffer[:2])[0]
            if not size or size > slink.MTU:
                self.input_client.close()
                return
            if len(self.input_buffer) < 2 + size:
                return
            message = bytes(self.input_buffer[2:2 + size])
            del self.input_buffer[:2 + size]
            self.session.send(slink.CH_PERIPH, message)

    def _event(self, kind, server, client, data):
        if server is None:  # the line
            if kind == 'data':
                self.session.feed(data)
            else:
                log('[slink] the line closed')
                self.stop.set()
            return
        if kind == 'open':
            if server is self.api:
                if self.api_client:
                    client.send(b'BUSY\n')
                    client.close()
                    return
                self.api_client, self.api_ready = client, None
                self.api_buffer.clear()
            elif server is self.input:
                if self.input_client:
                    client.send(b'BUSY\n')
                    client.close()
                    return
                self.input_client, self.input_ready = client, None
                self.input_buffer.clear()
            server.clients.append(client)
            if server is self.aux:
                self._want()
        elif kind == 'close':
            client.close()
            if client in server.clients:
                server.clients.remove(client)
            if client is self.api_client:
                self.api_client, self.api_ready = None, False
                self.api_buffer.clear()
            if client is self.input_client:
                if self.input_ready:  # nothing stays held down
                    self.session.send(slink.CH_PERIPH, b'\x03')
                self.input_client, self.input_ready = None, False
                self.input_buffer.clear()
        elif server is self.term:
            self.session.write_terminal(data)
        elif server is self.aux:
            for at in range(0, len(data), 512):
                self.session.send(slink.CH_AUX, data[at:at + 512])
        elif server is self.api:
            self._api_data(client, data)
        elif server is self.input:
            self._input_data(client, data)

    def _read_line(self):
        while not self.stop.is_set():
            try:
                data = self.line.read()
            except OSError:
                data = b''
            self.events.put(('data' if data else 'close', None, None, data))
            if not data:
                return

    def run(self):
        threading.Thread(target=self._read_line, daemon=True).start()
        try:
            while not self.stop.is_set():
                try:
                    self._event(*self.events.get(timeout=0.002))
                    for _ in range(256):
                        self._event(*self.events.get_nowait())
                except queue.Empty:
                    pass
                self._pump_cnet()
                self.session.tick()
                data = self.session.output()
                if data:
                    try:
                        self.line.write(data)
                    except OSError:
                        break
        finally:
            self.shutdown()

    def shutdown(self):
        self.stop.set()
        self.session.close()
        try:
            data = self.session.output()
            if data:
                self.line.write(data)
        except OSError:
            pass
        for server in (self.term, self.aux, self.api, self.input):
            server.close()
        if self.segment:
            self.segment.close()
        if self.log_file:
            self.log_file.close()
        self.line.close()


def interactive(daemon):
    """The built-in terminal: this console's keys and screen. Ctrl+] quits."""
    out = sys.stdout.buffer

    def write(data):
        out.write(data)
        out.flush()

    daemon.console_out = write

    def key(data):
        daemon.events.put(('data', daemon.term, None, data))

    if os.name == 'nt':
        import msvcrt

        os.system('')  # enables ANSI sequences
        arrows = {'H': b'\x1b[A', 'P': b'\x1b[B', 'M': b'\x1b[C', 'K': b'\x1b[D',
                  'G': b'\x1b[H', 'O': b'\x1b[F', 'S': b'\x1b[3~'}

        def read():
            while not daemon.stop.is_set():
                char = msvcrt.getwch()
                if char == '\x1d':
                    daemon.stop.set()
                elif char in ('\x00', '\xe0'):
                    key(arrows.get(msvcrt.getwch(), b''))
                else:
                    key(char.encode('utf-8', 'replace'))

        threading.Thread(target=read, daemon=True).start()
        daemon.run()
    else:
        import termios
        import tty

        saved = termios.tcgetattr(sys.stdin)
        tty.setraw(sys.stdin)

        def read():
            while not daemon.stop.is_set():
                data = os.read(sys.stdin.fileno(), 256)
                if not data or b'\x1d' in data:
                    daemon.stop.set()
                else:
                    key(data)

        threading.Thread(target=read, daemon=True).start()
        try:
            daemon.run()
        finally:
            termios.tcsetattr(sys.stdin, termios.TCSADRAIN, saved)


def parser():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--port', required=True, help='serial port, or tcp:HOST:PORT for the emulator')
    p.add_argument('--baud', type=int, default=3_000_000)
    p.add_argument('--slink', action='store_true', help='switch to SLINK mode at once')
    p.add_argument('--interactive', action='store_true', help='use this console as the terminal (Ctrl+] quits)')
    p.add_argument('--term', type=int, default=5760, help='terminal TCP port (0: any)')
    p.add_argument('--aux', type=int, default=5761, help='/dev/uart0 TCP port (0: any)')
    p.add_argument('--api', type=int, default=5762, help='file API TCP port (0: any)')
    p.add_argument('--input', type=int, default=5763, help='input TCP port (0: any)')
    p.add_argument('--no-time', action='store_true', help="do not set the board's clock")
    p.add_argument('--token-file', default=str(DEFAULT_TOKEN))
    p.add_argument('--log-file')
    p.add_argument('--verbose', action='store_true')
    p.add_argument('--bind', default='0.0.0.0:32032', help='CNET UDP address')
    p.add_argument('--multicast', help='CNET multicast GROUP:PORT')
    p.add_argument('--peer', action='append', default=[], help='CNET unicast peer HOST:PORT')
    p.add_argument('--segment-id', type=int, default=0)
    p.add_argument('--net', default='0', help='network number (hex, ! for decimal)')
    p.add_argument('--node', help='fixed node number for the board')
    return p


def main(argv=None):
    args = parser().parse_args(argv)
    daemon = Daemon(args)
    log(f'term 127.0.0.1:{daemon.term.port}  aux 127.0.0.1:{daemon.aux.port}  '
        f'api 127.0.0.1:{daemon.api.port}  input 127.0.0.1:{daemon.input.port}  token {args.token_file}')
    try:
        if args.interactive:
            interactive(daemon)
        else:
            daemon.run()
    except KeyboardInterrupt:
        daemon.shutdown()


if __name__ == '__main__':
    main()
