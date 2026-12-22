"""Tests of the 9P2000.L server (doc/spec_NET_IP.md §6.2) with a client made of raw messages.

    python -m unittest discover -s tools/cnet-gateway -v
"""
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cnet_gateway as gw  # noqa: E402
import hostshare  # noqa: E402
from hostshare import LINUX, string  # noqa: E402
import test_cnet_gateway  # noqa: E402

RDONLY, WRONLY, RDWR = 0, 1, 2


class Error(Exception):
    pass


class Client:
    def __init__(self, share, *more, version=b'9P2000.L'):
        self.session = hostshare.Session([share, *more])
        self.next = 1
        self.reply = self.call(100, struct.pack('<I', 1 << 20) + string(version))

    def call(self, kind, body):
        reply = self.session.answer(struct.pack('<BH', kind, 9) + body)
        got, tag = struct.unpack('<BH', reply[:3])
        assert tag == 9
        if got == 7:
            raise Error(struct.unpack('<I', reply[3:])[0])
        assert got == kind + 1
        return reply[3:]

    def attach(self, name=b''):
        self.next += 1
        self.call(104, struct.pack('<II', self.next, 0xFFFFFFFF) + string(b'root') + string(name) + bytes(4))
        self.root = self.next
        return self

    def walk(self, path, start=None):
        names = [n for n in path.encode().split(b'/') if n] if isinstance(path, str) else path
        self.next += 1
        got = self.call(110, struct.pack('<IIH', self.root if start is None else start, self.next, len(names))
                        + b''.join(map(string, names)))
        if struct.unpack('<H', got[:2])[0] != len(names):
            raise Error(LINUX['ENOENT'])
        return self.next

    def open(self, path, flags=RDONLY):
        fid = self.walk(path)
        self.call(12, struct.pack('<II', fid, flags))
        return fid

    def create(self, name, flags=RDWR, mode=0o644, directory=''):
        fid = self.walk(directory)
        self.call(14, struct.pack('<I', fid) + string(name.encode()) + struct.pack('<III', flags, mode, 0))
        return fid

    def write(self, fid, data, offset=0):
        return struct.unpack('<I', self.call(118, struct.pack('<IQI', fid, offset, len(data)) + data))[0]

    def read(self, fid, offset=0, count=60000):
        return self.call(116, struct.pack('<IQI', fid, offset, count))[4:]

    def clunk(self, fid):
        self.call(120, struct.pack('<I', fid))

    def getattr(self, fid):
        got = self.call(24, struct.pack('<IQ', fid, 0x7FF))
        assert len(got) == 153
        mode, uid, gid, nlink, _, size, _, _, _, _, mtime, mtime_ns = struct.unpack('<III9Q', got[21:105])
        return dict(mode=mode, uid=uid, gid=gid, nlink=nlink, size=size, mtime=mtime * 10**9 + mtime_ns, qid=got[8:21])

    def setattr(self, fid, valid, mode=0, size=0, atime=0, mtime=0):
        self.call(26, struct.pack('<IIIIIQQQQQ', fid, valid, mode, 0, 0, size, *divmod(atime, 10**9),
                                  *divmod(mtime, 10**9)))

    def readdir(self, path='', count=60000):
        fid, names, offset = self.open(path), {}, 0
        while True:
            got = self.call(40, struct.pack('<IQI', fid, offset, count))
            if len(got) == 4:
                return names
            at = 4
            while at < len(got):
                offset, kind, size = struct.unpack('<QBH', got[at + 13:at + 24])
                names[got[at + 24:at + 24 + size].decode()] = kind
                at += 24 + size

    def rename(self, old, new, old_dir='', new_dir=''):
        self.call(74, struct.pack('<I', self.walk(old_dir)) + string(old.encode())
                  + struct.pack('<I', self.walk(new_dir)) + string(new.encode()))

    def unlink(self, name, flags=0, directory=''):
        self.call(76, struct.pack('<I', self.walk(directory)) + string(name.encode()) + struct.pack('<I', flags))

    def mkdir(self, name, directory=''):
        self.call(72, struct.pack('<I', self.walk(directory)) + string(name.encode()) + struct.pack('<II', 0o755, 0))


class ShareCase(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.top = Path(temp.name).resolve()
        self.dir = self.top / 'shared'
        self.dir.mkdir()
        (self.top / 'secret').write_bytes(b'secret')
        self.share = hostshare.Share('s', self.dir)
        self.c = self.client()

    def client(self, **kw):
        client = Client(self.share, **kw)
        self.addCleanup(client.session.close)
        return client.attach()

    def fails(self, name, function, *args, **kw):
        with self.assertRaises(Error) as caught:
            function(*args, **kw)
        self.assertEqual(caught.exception.args[0], LINUX[name])


class FileTests(ShareCase):
    def test_version(self):
        self.assertEqual(self.c.reply, struct.pack('<I', hostshare.MSIZE) + string(b'9P2000.L'))
        self.assertEqual(Client(self.share, version=b'9P2000.u').reply[4:], string(b'unknown'))

    def test_shares(self):
        other = hostshare.Share('t', self.top)
        client = Client(self.share, other)
        self.addCleanup(client.session.close)
        self.fails('ENOENT', client.attach)
        self.fails('ENOENT', client.attach, b'u')
        self.assertIn('secret', client.attach(b't').readdir())
        self.assertNotIn('secret', client.attach(b's').readdir())
        text = f'a={self.dir}:ro'
        parsed = hostshare.Share.parse(text)
        self.assertEqual((parsed.name, parsed.read_only, parsed.root), ('a', True, self.share.root))
        self.assertEqual(hostshare.Share.parse(str(self.dir)).name, 'shared')
        with self.assertRaises(ValueError):
            hostshare.Share.parse(str(self.top / 'secret'))

    def test_files(self):
        c = self.c
        fid = c.create('new.txt', mode=0o640)
        self.assertEqual(c.write(fid, b'hello\r\nworld\n\x1a'), 14)
        self.assertEqual(c.write(fid, b'J'), 1)
        self.assertEqual(c.getattr(fid)['size'], 14)  # while it is open
        self.assertEqual((self.dir / 'new.txt').read_bytes(), b'Jello\r\nworld\n\x1a')
        self.assertEqual(c.read(fid, 7, 5), b'world')
        self.assertEqual(c.read(fid, 100), b'')
        got = c.getattr(c.walk('new.txt'))
        self.assertEqual((got['uid'], got['gid'], got['nlink']), (0, 0, 1))
        self.assertEqual(got['mode'], stat.S_IFREG | (0o755 if hostshare.WINDOWS else 0o640))
        c.clunk(fid)
        self.fails('EBADF', c.read, fid)

        fid = c.open('new.txt', WRONLY | hostshare.APPEND)
        c.write(fid, b'!', 0)
        self.assertEqual((self.dir / 'new.txt').read_bytes()[-2:], b'\x1a!')
        c.open('new.txt', RDWR | hostshare.TRUNCATE)
        self.assertEqual((self.dir / 'new.txt').stat().st_size, 0)
        self.fails('EEXIST', c.create, 'new.txt', flags=RDWR | hostshare.EXCLUSIVE)
        c.create('new.txt')
        self.fails('ENOENT', c.walk, 'none')
        self.fails('EISDIR', c.open, '', RDWR)

    def test_large_file(self):
        data, c = os.urandom(300000), self.c
        fid = c.create('big')
        for at in range(0, len(data), 60000):
            self.assertEqual(c.write(fid, data[at:at + 60000], at), min(60000, len(data) - at))
        self.assertEqual((self.dir / 'big').read_bytes(), data)
        self.assertEqual(len(c.read(fid, 0, 1 << 20)), hostshare.MSIZE - hostshare.READ_OVERHEAD)
        # beyond 4 GiB, without writing that much
        c.setattr(fid, hostshare.SET_SIZE, size=1000)
        self.assertEqual(c.getattr(fid)['size'], 1000)

    def test_attributes(self):
        c = self.c
        fid = c.create('f')
        when = 1_600_000_000_123456700
        c.setattr(fid, 0x1B0, atime=when, mtime=when)
        self.assertEqual(c.getattr(fid)['mtime'], when)
        self.assertEqual((self.dir / 'f').stat().st_mtime_ns, when)
        c.setattr(fid, hostshare.SET_MTIME)
        self.assertGreater(c.getattr(fid)['mtime'], when)
        c.setattr(fid, hostshare.SET_MODE, mode=0o4444)
        self.assertEqual(c.getattr(fid)['mode'] & 0o7222, 0)
        c.unlink('f')  # read-only and open
        self.assertEqual(os.listdir(self.dir), [])

    def test_directories(self):
        c = self.c
        names = {f'file {n}' for n in range(300)}
        for name in names:
            (self.dir / name).touch()
        c.mkdir('sub')
        for count in (200, 60000):
            got = c.readdir(count=count)
            self.assertEqual(set(got), names | {'.', '..', 'sub'})
            self.assertEqual((got['sub'], got['file 1']), (4, 8))
        c.mkdir('deep', 'sub')
        self.fails('EEXIST', c.mkdir, 'sub')
        self.fails('ENOTEMPTY', c.unlink, 'sub', hostshare.AT_REMOVEDIR)
        self.fails('EISDIR', c.unlink, 'sub')
        self.fails('ENOTDIR', c.unlink, 'file 1', hostshare.AT_REMOVEDIR)
        self.fails('ENOTDIR', c.walk, 'x', c.walk('file 1'))
        c.unlink('deep', hostshare.AT_REMOVEDIR, 'sub')
        c.unlink('sub', hostshare.AT_REMOVEDIR)
        self.assertNotIn('sub', c.readdir())

    def test_rename_and_open_files(self):
        c, other = self.c, self.client()
        a, b = c.create('a'), other.create('b')
        c.write(a, b'aaa')
        other.write(b, b'b')
        c.rename('a', 'b')  # over an open file, as editors do
        self.assertEqual((self.dir / 'b').read_bytes(), b'aaa')
        self.assertEqual(other.read(b), b'b')
        self.assertEqual(other.getattr(b)['size'], 1)
        c.write(a, b'more', 3)
        self.assertEqual(c.getattr(a)['size'], 7)
        c.unlink('b')
        self.assertEqual(os.listdir(self.dir), [])
        self.assertEqual(c.read(a), b'aaamore')
        c.create('b')  # another file of that name
        self.assertEqual(c.getattr(a)['size'], 7)

        c.mkdir('d')
        c.mkdir('e')
        below = c.walk('d')
        c.clunk(c.create('x', directory='d'))
        file = c.walk('d/x')
        c.rename('d', 'e')
        self.assertEqual(sorted(os.listdir(self.dir)), ['b', 'e'])
        self.assertEqual(c.getattr(file)['size'], 0)
        c.walk('x', below)
        c.rename('x', 'y', 'e', '')
        c.rename('y', 'Y')
        self.assertIn('Y', os.listdir(self.dir))
        c.getattr(file)

    def test_hard_link(self):
        c = self.c
        c.write(c.create('a'), b'data')
        c.call(70, struct.pack('<II', c.root, c.walk('a')) + string(b'b'))
        self.assertEqual((self.dir / 'b').read_bytes(), b'data')
        self.assertEqual(c.getattr(c.walk('b'))['nlink'], 2)
        self.assertEqual(c.getattr(c.walk('b'))['qid'], c.getattr(c.walk('a'))['qid'])

    def test_read_only(self):
        (self.dir / 'f').write_bytes(b'data')
        self.share.read_only = True
        c = self.c
        self.assertEqual(c.read(c.open('f')), b'data')
        for function, *args in ((c.open, 'f', RDWR), (c.open, 'f', hostshare.TRUNCATE), (c.create, 'g'),
                                (c.mkdir, 'd'), (c.unlink, 'f'), (c.rename, 'f', 'g'),
                                (c.setattr, c.walk('f'), hostshare.SET_SIZE)):
            self.fails('EROFS', function, *args)
        self.fails('EROFS', c.call, 122, struct.pack('<I', c.walk('f')))
        self.assertEqual((self.dir / 'f').read_bytes(), b'data')

    def test_names(self):
        c = self.c
        names = ['日本語 ファイル.txt', 'a:b', 'c\\d', 'what?*"<>|', 'end.', 'end ', 'tab\t', 'aux.c', 'nul', 'x' * 200]
        for name in names:
            c.write(c.create(name), name.encode())
        self.assertEqual(set(c.readdir()), {'.', '..', *names})
        for name in names:
            self.assertEqual(c.read(c.open(name)), name.encode())
        self.assertIn(names[0], os.listdir(self.dir))
        self.assertEqual(len(os.listdir(self.dir)), len(names))
        for name in names:
            c.unlink(name)
        self.assertEqual(os.listdir(self.dir), [])


class EscapeTests(ShareCase):
    def test_names(self):
        c = self.c
        root = c.getattr(c.root)['qid']
        for path in ([b'..'], [b'..', b'..']):
            self.assertEqual(c.getattr(c.walk(path))['qid'], root)
        self.fails('ENOENT', c.walk, [b'..', b'secret'])
        for name in ('../secret', '..', '.', '', 'a/b', '/x', 'a\0b'):
            self.fails('EINVAL', c.create, name)
            self.fails('EINVAL', c.mkdir, name)
            self.fails('EINVAL', c.rename, name, 'x')
        for name in (b'../secret', b'/', b'', b'.', b'a\0'):
            self.fails('EINVAL', c.walk, [name])
        # What only Windows reads as a path is a plain name.
        for name in ('..\\secret', 'C:\\x', '\\\\server\\x', 'f::$DATA'):
            self.fails('ENOENT', c.walk, [name.encode()])
            c.create(name)
            self.assertIn(name, c.readdir())
        self.assertEqual(sorted(os.listdir(self.top)), ['secret', 'shared'])
        self.assertEqual((self.top / 'secret').read_bytes(), b'secret')

    def link(self, name, target):
        """A link made on the host; a junction where symbolic links need rights."""
        try:
            os.symlink(target, self.dir / name, target_is_directory=target.is_dir())
        except OSError:
            if not hostshare.WINDOWS or not target.is_dir():
                self.skipTest('no symbolic links here')
            subprocess.run(['cmd', '/c', 'mklink', '/J', str(self.dir / name), str(target)], check=True,
                           stdout=subprocess.DEVNULL)

    def test_links_are_not_followed(self):
        c = self.c
        self.link('out', self.top)
        self.assertEqual(c.readdir()['out'], 10)
        fid = c.walk('out')
        self.assertEqual(c.getattr(fid)['mode'], stat.S_IFLNK | 0o777)
        size, = struct.unpack('<H', (got := c.call(22, struct.pack('<I', fid)))[:2])
        self.assertEqual(got[2:], str(self.top).replace('\\', '/').encode())
        self.assertEqual(c.getattr(fid)['size'], size)
        self.fails('ENOENT', c.walk, 'out/secret')
        self.fails('ENOTDIR', c.walk, 'secret', fid)
        self.fails('ELOOP', c.open, 'out')
        self.fails('ENOTDIR', c.call, 14, struct.pack('<I', fid) + string(b'x') + struct.pack('<III', 2, 0o644, 0))
        self.fails('EOPNOTSUPP', c.setattr, fid, hostshare.SET_MODE)
        c.unlink('out')  # the link, not what it names
        self.assertEqual(sorted(os.listdir(self.top)), ['secret', 'shared'])

    def test_directory_that_became_a_link(self):
        c = self.c
        c.mkdir('d')
        below = c.walk('d')
        c.clunk(c.create('secret', directory='d'))
        file = c.walk('d/secret')
        (self.dir / 'd/secret').unlink()
        (self.dir / 'd').rmdir()
        self.link('d', self.top)
        self.fails('ENOTDIR', c.getattr, file)
        self.fails('ENOTDIR', c.call, 12, struct.pack('<II', file, RDONLY))
        self.fails('ENOTDIR', c.walk, 'secret', below)

    def test_no_links_from_the_guest(self):
        body = struct.pack('<I', self.c.root) + string(b'l') + string(b'/etc/passwd') + bytes(4)
        self.fails('EPERM', self.c.call, 16, body)

    def test_bad_messages(self):
        for kind in range(256):
            for body in (b'', b'\xff' * 5, b'\xff' * 80):
                self.c.session.answer(struct.pack('<BH', kind, 1) + body)
        self.assertEqual(os.listdir(self.dir), [])


class GatewayTests(test_cnet_gateway.Case):
    """The server at the gateway's address, over the guest's TCP."""
    allow_any = False

    def setUp(self):
        super().setUp()
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        Path(temp.name, 'file').write_bytes(b'from the host')
        self.gateway.shares = [hostshare.Share('s', temp.name)]

    def tcp(self, *args, **kw):
        remote = test_cnet_gateway.REMOTE
        test_cnet_gateway.REMOTE = test_cnet_gateway.GATEWAY
        try:
            super().tcp(*args, **kw)
        finally:
            test_cnet_gateway.REMOTE = remote

    def test_mount(self):
        ours, theirs = self.connect(hostshare.PORT)

        def call(kind, body):
            nonlocal ours, theirs
            message = struct.pack('<IBH', 7 + len(body), kind, 5) + body
            self.tcp(hostshare.PORT, ours, theirs, gw.ACK | gw.PSH, message)
            ours += len(message)
            reply = b''
            while len(reply) < 4 or len(reply) < struct.unpack('<I', reply[:4])[0]:
                seq, _, _, _, data = self.get_tcp()
                if data:
                    self.assertEqual(seq, theirs)
                    theirs = (theirs + len(data)) & 0xFFFFFFFF
                    reply += data
                    self.tcp(hostshare.PORT, ours, theirs, gw.ACK)
            self.assertEqual(reply[4], kind + 1)
            return reply[7:]

        call(100, struct.pack('<I', 65536) + string(b'9P2000.L'))
        call(104, struct.pack('<II', 1, 0xFFFFFFFF) + string(b'root') + string(b's') + bytes(4))
        call(110, struct.pack('<IIH', 1, 2, 1) + string(b'file'))
        call(12, struct.pack('<II', 2, 0))
        self.assertEqual(call(116, struct.pack('<IQI', 2, 0, 100))[4:], b'from the host')
        self.tcp(hostshare.PORT, ours, theirs, gw.ACK | gw.FIN)
        while not self.get_tcp()[2] & gw.FIN:
            pass

    def test_other_ports_and_no_share(self):
        self.tcp(80, 1, 0, gw.SYN)
        self.assertTrue(self.get_tcp()[2] & gw.RST)
        self.gateway.shares = []
        self.tcp(hostshare.PORT, 1, 0, gw.SYN)
        self.assertTrue(self.get_tcp()[2] & gw.RST)


if __name__ == '__main__':
    unittest.main()
