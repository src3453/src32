#!/usr/bin/env python3
"""Files on a running board, through slinkd (doc/spec_SLINK.md §10).

    python tools/slink/slinkfs.py ls /
    python tools/slink/slinkfs.py put game.wax /home/game.wax
    python tools/slink/slinkfs.py get /home/save.dat save.dat

Paths are the board's absolute paths. The messages are CFP's
(doc/spec_NET_FP.md); ``Client`` can be used from other host programs.
"""
import argparse
from pathlib import Path
import socket
import struct
import sys

DEFAULT_TOKEN = Path.home() / '.cpt32' / 'slinkd.token'
IOUNIT = 960
WINDOW = 4

T_HELLO = 0x01
T_ATTACH, T_WALK, T_CLUNK, T_OPEN, T_CREATE, T_READ, T_WRITE, T_READDIR = range(0x10, 0x18)
T_STAT, T_SETATTR, T_REMOVE, T_RENAME, T_SYNC, T_STATFS = range(0x18, 0x1E)
R_ERROR = 0xFF

O_READ, O_WRITE = 0x01, 0x02
FILE, DIR = 1, 2
MODE_DEFAULT = 0xFFFFFFFF

ERRORS = {-2: 'BAD_ARG', -3: 'BAD_HANDLE', -4: 'ACCESS', -5: 'NO_MEMORY', -6: 'LIMIT', -8: 'TIMEOUT',
          -10: 'NOT_FOUND', -11: 'EXISTS', -12: 'FORMAT', -13: 'UNSUPPORTED', -16: 'IO',
          -17: 'NO_MEDIA', -18: 'READ_ONLY', -19: 'BUSY', -64: 'NOT_DIR', -65: 'IS_DIR',
          -66: 'NOT_EMPTY', -67: 'BAD_PATH', -68: 'NAME_TOO_LONG', -69: 'NO_SPACE',
          -70: 'CROSS_DEVICE', -73: 'STALE'}


class FsError(Exception):
    def __init__(self, code, message=''):
        self.code = ERRORS.get(code, str(code))
        super().__init__(f'{self.code}{": " + message if message else ""}')


def _name(text):
    raw = text.encode('utf-8')
    return struct.pack('>H', len(raw)) + raw


def parse_stat(data):
    kind, mode, uid, flags, high, low = struct.unpack('>IIIIII', data[:24])
    return {'kind': kind, 'mode': mode, 'uid': uid, 'flags': flags, 'size': high << 32 | low}


def split_path(path):
    parts = [p for p in path.split('/') if p and p != '.']
    return parts


class ApiTransport:
    """CFP messages over slinkd's file port."""

    def __init__(self, port=5762, token=None, token_file=DEFAULT_TOKEN, timeout=30.0):
        token = token or Path(token_file).read_text().strip()
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=timeout)
        self.sock.sendall(token.encode() + b'\n')
        reply = bytearray()
        while not reply.endswith(b'\n'):
            reply += self._exact(1)
        if reply != b'OK\n':
            reasons = {b'NOFS\n': 'the board has no file server', b'BUSY\n': 'another file client is connected'}
            raise ConnectionError(reasons.get(bytes(reply), 'slinkd refused the connection'))

    def _exact(self, count):
        data = bytearray()
        while len(data) < count:
            more = self.sock.recv(count - len(data))
            if not more:
                raise ConnectionError('the connection to the board was lost')
            data += more
        return bytes(data)

    def send(self, message):
        self.sock.sendall(struct.pack('>H', len(message)) + message)

    def receive(self):
        return self._exact(struct.unpack('>H', self._exact(2))[0])

    def close(self):
        self.sock.close()


class Client:
    """A CFP session on the board's single export. ``transport`` has
    send(message), receive() and close()."""

    ROOT = 0

    def __init__(self, transport, name='slinkfs'):
        self.transport = transport
        self.next_fid = 1
        self.call(T_HELLO, struct.pack('>IHH', 1, len(name), 0) + name.encode())
        self.call(T_ATTACH, struct.pack('>IIHH', self.ROOT, 0, 4, 0) + b'root')

    def _reply(self, kind):
        reply = self.transport.receive()
        if len(reply) < 4:
            raise ConnectionError('short reply')
        if reply[0] == R_ERROR:
            code, length = struct.unpack('>iH', reply[4:10])
            raise FsError(code, reply[12:12 + length].decode('utf-8', 'replace'))
        if reply[0] != kind | 0x80:
            raise ConnectionError('unexpected reply')
        return reply[4:]

    def _request(self, kind, body):
        self.transport.send(struct.pack('>BBH', kind, 0, 0) + body)

    def call(self, kind, body):
        self._request(kind, body)
        return self._reply(kind)

    def close(self):
        try:
            self.call(T_CLUNK, struct.pack('>I', self.ROOT))
        except (OSError, FsError):
            pass
        self.transport.close()

    # -- fids --

    def walk(self, path):
        """A new fid at ``path``; the caller clunks it."""
        parts = split_path(path)
        fid = self.next_fid
        self.next_fid += 1
        start = self.ROOT
        while True:
            names, parts = parts[:16], parts[16:]
            body = struct.pack('>IIHH', start, fid, len(names), 0) + b''.join(map(_name, names))
            reply = self.call(T_WALK, body)
            count, _, status = struct.unpack('>HHi', reply[:8])
            if status:
                if start == fid:
                    self.clunk(fid)
                raise FsError(status, path)
            start = fid
            if not parts:
                return fid

    def clunk(self, fid):
        self.call(T_CLUNK, struct.pack('>I', fid))

    def _parent(self, path):
        parts = split_path(path)
        if not parts:
            raise FsError(-67, path)
        return self.walk('/'.join(parts[:-1])), parts[-1]

    # -- operations --

    def stat(self, path):
        fid = self.walk(path)
        try:
            return parse_stat(self.call(T_STAT, struct.pack('>I', fid))[16:80])
        finally:
            self.clunk(fid)

    def listdir(self, path):
        """[(name, stat)] of a directory."""
        fid = self.walk(path)
        try:
            self.call(T_OPEN, struct.pack('>II', fid, O_READ))
            entries, cookie = [], 0
            while True:
                reply = self.call(T_READDIR, struct.pack('>IIHH', fid, cookie, 980, 0))
                cookie, count, _ = struct.unpack('>IHH', reply[:8])
                if not count:
                    return entries
                at = 8
                for _ in range(count):
                    stat = parse_stat(reply[at:at + 64])
                    size = struct.unpack('>H', reply[at + 64:at + 66])[0]
                    entries.append((reply[at + 68:at + 68 + size].decode('utf-8'), stat))
                    at += (68 + size + 3) & ~3
        finally:
            self.clunk(fid)

    def read_file(self, path):
        fid = self.walk(path)
        try:
            self.call(T_OPEN, struct.pack('>II', fid, O_READ))
            data = bytearray()
            while True:
                reply = self.call(T_READ, struct.pack('>IQHH', fid, len(data), IOUNIT, 0))
                count = struct.unpack('>H', reply[:2])[0]
                data += reply[4:4 + count]
                if count < IOUNIT:
                    return bytes(data)
        finally:
            self.clunk(fid)

    def _create(self, parent, name, kind, flags):
        raw = name.encode('utf-8')
        self.call(T_CREATE, struct.pack('>IBBHII', parent, kind, 0, len(raw), flags, MODE_DEFAULT) + raw)

    def mkdir(self, path):
        fid, name = self._parent(path)
        try:
            self._create(fid, name, DIR, 0)
        finally:
            self.clunk(fid)

    def remove(self, path, is_dir=False):
        fid = self.walk(path)
        self.call(T_REMOVE, struct.pack('>II', fid, 1 if is_dir else 0))  # drops the fid

    def rename(self, old, new):
        old_dir, old_name = self._parent(old)
        new_dir, new_name = self._parent(new)
        try:
            a, b = old_name.encode(), new_name.encode()
            self.call(T_RENAME, struct.pack('>IIHH', old_dir, new_dir, len(a), len(b)) + a + b)
        finally:
            self.clunk(old_dir)
            self.clunk(new_dir)

    def _write_new(self, parent, name, data):
        """CREATE, WRITE (up to WINDOW requests in flight), SYNC, CLUNK."""
        fid = self.walk_clone(parent)
        try:
            self._create(fid, name, FILE, O_WRITE)
            offsets = list(range(0, len(data), IOUNIT))
            sent = done = 0
            while done < len(offsets):
                while sent < len(offsets) and sent - done < WINDOW:
                    piece = data[offsets[sent]:offsets[sent] + IOUNIT]
                    self._request(T_WRITE, struct.pack('>IQHH', fid, offsets[sent], len(piece), 0) + piece)
                    sent += 1
                self._reply(T_WRITE)
                done += 1
            self.call(T_SYNC, struct.pack('>I', fid))
        finally:
            self.clunk(fid)

    def walk_clone(self, fid):
        clone = self.next_fid
        self.next_fid += 1
        self.call(T_WALK, struct.pack('>IIHH', fid, clone, 0, 0))
        return clone

    def write_file(self, path, data):
        """Replace ``path`` without destroying it on the way (spec_SLINK §10.2):
        write a temporary file, remove the old one, rename."""
        parent, name = self._parent(path)
        temporary = f'.slink-{id(self) & 0xFFFF:04x}.tmp'
        try:
            try:
                self._write_new(parent, temporary, data)
            except FsError as error:
                if error.code != 'EXISTS':
                    raise
                self._remove_in(parent, temporary)
                self._write_new(parent, temporary, data)
            try:
                self._remove_in(parent, name)
            except FsError as error:
                if error.code != 'NOT_FOUND':
                    self._remove_in(parent, temporary)
                    raise
            a, b = temporary.encode(), name.encode()
            try:
                self.call(T_RENAME, struct.pack('>IIHH', parent, parent, len(a), len(b)) + a + b)
            except FsError as error:
                raise FsError(-16, f'{path}: the data is left in {temporary} ({error})') from None
        finally:
            self.clunk(parent)

    def _remove_in(self, parent, name):
        fid = self.next_fid
        self.next_fid += 1
        self.call(T_WALK, struct.pack('>IIHH', parent, fid, 1, 0) + _name(name))
        self.call(T_REMOVE, struct.pack('>II', fid, 0))

    def statfs(self):
        return self.call(T_STATFS, struct.pack('>I', self.ROOT))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--api', type=int, default=5762, help="slinkd's file port")
    p.add_argument('--token-file', default=str(DEFAULT_TOKEN))
    sub = p.add_subparsers(dest='command', required=True)
    for name, params in (('ls', ['path']), ('cat', ['path']), ('stat', ['path']), ('get', ['remote', 'local']),
                         ('put', ['local', 'remote']), ('mkdir', ['path']), ('rm', ['path']),
                         ('rmdir', ['path']), ('mv', ['old', 'new'])):
        command = sub.add_parser(name)
        for param in params:
            command.add_argument(param)
    args = p.parse_args(argv)
    try:
        client = Client(ApiTransport(args.api, token_file=args.token_file))
        try:
            if args.command == 'ls':
                for name, stat in sorted(client.listdir(args.path)):
                    print(f'{stat["size"]:10d}  {name}{"/" if stat["kind"] == DIR else ""}')
            elif args.command == 'cat':
                sys.stdout.buffer.write(client.read_file(args.path))
            elif args.command == 'stat':
                print(client.stat(args.path))
            elif args.command == 'get':
                Path(args.local).write_bytes(client.read_file(args.remote))
            elif args.command == 'put':
                client.write_file(args.remote, Path(args.local).read_bytes())
            elif args.command == 'mkdir':
                client.mkdir(args.path)
            elif args.command in ('rm', 'rmdir'):
                client.remove(args.path, args.command == 'rmdir')
            else:
                client.rename(args.old, args.new)
        finally:
            client.close()
    except (OSError, FsError) as error:
        print(f'slinkfs: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
