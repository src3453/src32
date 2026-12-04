"""Foundation and the SLINK host tools together (doc/spec_SLINK.md §13).

Foundation runs on src32_testbench with its UART on TCP (--uart-tcp); slinkd
connects to it, and the test is the user of slinkd's terminal, AUX and file
ports and the other node of its CNET segment.

    python -m unittest discover -s foundation/tests/slink -v

Needs src32_testbench, Clang and localhost TCP/UDP. FND_MM=nommu also applies.
"""
import os
from pathlib import Path
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
for extra in (ROOT / 'tools/slink', ROOT / 'tools/fs2', HERE.parent / 'shell', HERE.parent / 'cnet'):
    sys.path.insert(0, str(extra))
import fs2  # noqa: E402
import slink  # noqa: E402
import slinkd  # noqa: E402
import slinkfs  # noqa: E402
import slinkinput  # noqa: E402
import test_cnet  # noqa: E402
import test_shell  # noqa: E402

FRAMES = 200000  # the test stops the machine itself
WAIT = 60.0
ANSI = re.compile(rb'\x1b\[[0-9;?]*[A-Za-z]')


class Stream:
    """Collects what a socket receives."""

    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=10)
        self.sock.settimeout(None)
        self.data = bytearray()
        self.seen = 0
        self.changed = threading.Condition()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        while True:
            try:
                more = self.sock.recv(4096)
            except OSError:
                more = b''
            if not more:
                return
            with self.changed:
                self.data += more
                self.changed.notify_all()

    def expect(self, needle, timeout=WAIT):
        """Waits for needle after the previous match; returns the text up to
        its end."""
        deadline = time.monotonic() + timeout
        with self.changed:
            while True:
                text = ANSI.sub(b'', bytes(self.data[self.seen:]))
                at = text.find(needle)
                if at >= 0:
                    self.seen = len(self.data)
                    return text
                if time.monotonic() >= deadline:
                    raise AssertionError(f'no {needle!r} in {bytes(self.data[-2000:])!r}')
                self.changed.wait(0.1)

    def send(self, data):
        self.sock.sendall(data)

    def close(self):
        self.sock.close()


class Machine:
    """One run of the testbench on a fresh copy of the disk."""

    def __init__(self, case):
        self.run = Path(tempfile.mkdtemp(dir=case.work))
        (self.run / 'disk.img').write_bytes(case.disk)
        (self.run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n', encoding='utf-8')
        command = [str(case.harness), str(case.image), '42', '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'),
                   '--frames', str(FRAMES), '--uart-tcp', '127.0.0.1:0']
        self.process = subprocess.Popen(command, cwd=self.run, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                        text=True, encoding='utf-8', errors='replace')
        self.errors = []
        for line in self.process.stderr:
            self.errors.append(line)
            match = re.search(r'UART TCP listening on [0-9.]+:(\d+)', line)
            if match:
                self.port = int(match.group(1))
                break
        else:
            raise AssertionError('the testbench did not listen: ' + ''.join(self.errors))
        threading.Thread(target=lambda: self.errors.extend(self.process.stderr), daemon=True).start()

    def close(self):
        self.process.kill()
        self.process.wait(timeout=30)
        self.process.stderr.close()


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.harness = test_shell.find_testbench()
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-slink-')
        cls.work = Path(cls.temp.name)
        command = [sys.executable, str(ROOT / 'foundation/boot/build.py'), str(cls.work)]
        clang = os.environ.get('CLANG') or shutil.which('clang')
        if clang:
            command += ['--clang', clang]
        result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=600)
        if result.returncode != 0:
            raise RuntimeError(result.stdout + result.stderr)
        cls.image = cls.work / 'foundation.wax'
        # The /dev/input checker of foundation/tests/input.
        guest = cls.work / 'inputcheck.wax'
        command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), str(HERE.parent / 'input/guest.c'),
                   '-I', str(ROOT / 'foundation/include'), '-I', str(ROOT / 'sdk/cpt32/include'),
                   '-O1', '--wax3', '--page-align', '--image-id', 'test.input',
                   '--import-wal', str(cls.work / 'root/lib/fnd.1.wal'),
                   '--origin', '0x800000', '--stack-top', '0xC00000', '-o', str(guest)]
        if os.environ.get('CLANG'):
            command += ['--clang', os.environ['CLANG']]
        subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        volume = fs2.Volume(bytearray((cls.work / 'foundation.img').read_bytes()))
        volume.put('/bin/inputcheck.wax', guest.read_bytes(), mode=0x3D)
        cls.disk = bytes(volume.img)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.machine = Machine(self)
        self.addCleanup(self.machine.close)


class DaemonTests(Base):
    def start(self, *options):
        token = self.machine.run / 'token'
        args = slinkd.parser().parse_args(
            ['--port', f'tcp:127.0.0.1:{self.machine.port}', '--term', '0', '--aux', '0', '--api', '0', '--input', '0',
             '--token-file', str(token), '--log-file', str(self.machine.run / 'log.txt'), *options])
        daemon = slinkd.Daemon(args)
        self.token = token
        term = Stream(daemon.term.port)
        thread = threading.Thread(target=daemon.run, daemon=True)
        thread.start()

        def stop():
            daemon.stop.set()
            thread.join(timeout=10)
            term.close()
        self.addCleanup(stop)
        term.expect(b'Foundation shell 1.0')
        return daemon, term

    def files(self, daemon):
        return slinkfs.Client(slinkfs.ApiTransport(daemon.api.port, token_file=self.token))

    def command(self, term, line, expect):
        term.send(line.encode() + b'\r')
        return term.expect(expect)

    def test_legacy_terminal_then_switch_for_files(self):
        daemon, term = self.start()
        self.command(term, 'echo a$?b', b'a0b')
        self.assertEqual(daemon.session.mode, 'legacy')
        client = self.files(daemon)  # makes slinkd switch
        self.assertEqual(daemon.session.mode, 'slink')
        names = {name for name, _ in client.listdir('/')}
        self.assertIn('bin', names)
        self.assertFalse(names & {'dev', 'os', 'net'}, names)
        self.command(term, 'echo c$?d', b'c0d')
        # SLINK has flow control: a long input needs no pacing.
        long = 'x' * 600
        self.command(term, f'echo {long} e$?f', long.encode()[-20:] + b' e0f')
        client.close()

    def test_files_round_trip(self):
        daemon, term = self.start('--slink')
        client = self.files(daemon)
        data = random.Random(1).randbytes(70000)
        client.mkdir('/t')
        started = time.monotonic()
        client.write_file('/t/blob.bin', data)
        written = time.monotonic()
        self.assertEqual(client.read_file('/t/blob.bin'), data)
        print(f'\n    write {len(data) / (written - started) / 1024:.0f} KiB/s, '
              f'read {len(data) / (time.monotonic() - written) / 1024:.0f} KiB/s (emulator)')
        self.assertEqual(client.stat('/t/blob.bin')['size'], len(data))

        client.write_file('/t/note.txt', b'first\n')
        client.write_file('/t/note.txt', b'from the host\n')  # replaces it
        self.command(term, 'cat /t/note.txt', b'from the host')
        self.command(term, 'echo from the guest > /t/guest.txt; echo g$?h', b'g0h')
        self.assertEqual(client.read_file('/t/guest.txt'), b'from the guest\n')

        client.rename('/t/guest.txt', '/t/renamed.txt')
        self.assertEqual(sorted(n for n, _ in client.listdir('/t')), ['blob.bin', 'note.txt', 'renamed.txt'])
        many = [f'file-{i:03d}-with-a-longer-name.txt' for i in range(40)]  # READDIR needs several replies
        client.mkdir('/t/many')
        for name in many:
            client.write_file(f'/t/many/{name}', b'')
        self.assertEqual(sorted(n for n, _ in client.listdir('/t/many')), many)

        for path, code in (('/dev', 'NOT_FOUND'), ('/os/x', 'NOT_FOUND'), ('/NET', 'NOT_FOUND'),
                           ('/t/missing', 'NOT_FOUND'), ('/t/note.txt/x', 'NOT_DIR')):
            with self.assertRaises(slinkfs.FsError, msg=path) as caught:
                client.stat(path)
            self.assertEqual(caught.exception.code, code, path)
        with self.assertRaises(slinkfs.FsError) as caught:
            client.remove('/t', True)
        self.assertEqual(caught.exception.code, 'NOT_EMPTY')
        with self.assertRaises(slinkfs.FsError):
            client.mkdir('/dev')
        for name in many:
            client.remove(f'/t/many/{name}')
        client.remove('/t/many', True)
        client.remove('/t/renamed.txt')
        client.close()

        # A second client is a new CFP session.
        time.sleep(0.2)
        again = self.files(daemon)
        self.assertEqual(again.read_file('/t/note.txt'), b'from the host\n')
        again.close()
        self.machine.close()
        self.assertEqual(fs2.check_image(bytearray((self.machine.run / 'disk.img').read_bytes())), [])

    def keyboard(self, daemon):
        client = slinkinput.InputClient(daemon.input.port, token_file=self.token)
        self.addCleanup(client.close)
        return client

    def test_input_from_the_host(self):
        daemon, term = self.start('--slink')
        host = self.keyboard(daemon)
        usages = {'e': 8, 'c': 6, 'h': 11, 'o': 18, 'z': 29, ' ': 44, '\n': 40}

        def tap(client, text):
            for char in text:
                client.send(slinkinput.key(usages[char], True))
                client.send(slinkinput.key(usages[char], False))

        tap(host, 'echo zz\n')  # the console reads the host's keys
        term.expect(b'\nzz')
        host.send(slinkinput.key(225, True))  # Shift stays down as the client goes away
        host.close()
        time.sleep(0.3)
        host = self.keyboard(daemon)
        tap(host, 'echo ooh\n')
        term.expect(b'\nooh')

        # /dev/input sees keys, mouse and pad; the grabbed 'x' stays away from the shell.
        term.send(b'inputcheck\r')
        term.expect(b'inputcheck')
        time.sleep(1.5)
        word = slinkinput.event
        for message in (
                slinkinput.pad_plug(0, True),
                slinkinput.key(4, True), slinkinput.key(4, False),
                slinkinput.key(27, True), slinkinput.key(27, False),
                slinkinput.events([word(slinkinput.PAD_BUTTON, 2, 0, 1)]),
                slinkinput.events([word(slinkinput.PAD_AXIS, 2, 0, -1234)]),
                slinkinput.mouse_position(100, 50), slinkinput.mouse_move(5, -3),
                slinkinput.mouse_button(0, True), slinkinput.mouse_wheel(120)):
            host.send(message)
        time.sleep(0.5)
        host.send(slinkinput.events([word(slinkinput.PAD_BUTTON, 2, 0, 0)]))
        term.expect(b'input passed')
        self.command(term, 'echo q$?r', b'q0r')

    def test_the_clock_is_set(self):
        daemon, term = self.start('--slink')
        self.command(term, 'echo x > /stamp; echo s$?t', b's0t')
        client = self.files(daemon)
        fid = client.walk('/stamp')
        stat = client.call(slinkfs.T_STAT, struct.pack('>I', fid))[16:80]
        client.close()
        modified = struct.unpack('>Q', stat[36:44])[0]
        self.assertLess(abs(modified - time.time()), 60, modified)

    def test_aux_is_dev_uart0(self):
        daemon, term = self.start()
        aux = Stream(daemon.aux.port)
        self.addCleanup(aux.close)
        deadline = time.monotonic() + WAIT
        while daemon.session.mode != 'slink':
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        self.command(term, 'echo out-over-aux > /dev/uart0; echo i$?j', b'i0j')
        aux.expect(b'out-over-aux')
        term.send(b'cat /dev/uart0\r')
        time.sleep(1)
        aux.send(b'in-over-aux\n')
        term.expect(b'in-over-aux')
        term.send(b'\x03')
        self.command(term, 'echo k$?l', b'l')

    def test_cnet_over_slink(self):
        peer = test_cnet.Peer()
        port = test_cnet.free_udp_port()
        peer.target = port
        peer.thread.start()
        self.addCleanup(peer.close)
        daemon, term = self.start('--bind', f'127.0.0.1:{port}', '--peer', f'127.0.0.1:{peer.port}',
                                  '--segment-id', str(test_cnet.SEGMENT_ID), '--net', '1', '--node', '10')
        deadline = time.monotonic() + WAIT
        while daemon.session.mode != 'slink':
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        self.command(term, 'cnet', b'link up, address 0001.0010')
        self.command(term, 'cnet ping 0001.0020 3', b'3/3 replies')
        self.command(term, 'cnet send 1.20:100 hello world; echo m$?n', b'm0n')
        texts = [r for r in peer.received if r[3] == 0x64]
        self.assertEqual([(r[0], r[1], r[4], r[5]) for r in texts],
                         [(test_cnet.NET, 0x10, 0x80, b'hello world')])
        peer.push = test_cnet.link_frame(0x10, test_cnet.PEER_NODE, 0x01,
                                         test_cnet.datagram(0x10, 0x64, 0x99, 0x80, b'hi foundation'))
        self.command(term, 'cnet recv 100', b'from 0001.0020:153: hi foundation')
        peer.push = None
        self.assertEqual(peer.bad, [])


class SessionTests(Base):
    """The line without slinkd: the switch to SLINK and back."""

    def setUp(self):
        super().setUp()
        self.sock = socket.create_connection(('127.0.0.1', self.machine.port), timeout=10)
        self.sock.settimeout(0.005)
        self.addCleanup(self.sock.close)
        self.session = slink.HostSession(want=False)
        self.terminal = bytearray()
        self.session.on_terminal = self.terminal.extend

    def pump(self, until, timeout=WAIT):
        deadline = time.monotonic() + timeout
        while not until():
            self.assertLess(time.monotonic(), deadline, bytes(self.terminal[-1000:]))
            try:
                data = self.sock.recv(4096)
                self.assertTrue(data, 'the machine closed the line')
                self.session.feed(data)
            except socket.timeout:
                pass
            self.session.tick()
            data = self.session.output()
            if data:
                self.sock.sendall(data)

    def type(self, line, expect):
        start = len(self.terminal)
        self.session.write_terminal(line + b'\r')
        self.pump(lambda: expect in ANSI.sub(b'', bytes(self.terminal[start:])))

    def test_bye_returns_to_legacy_and_reconnects(self):
        self.pump(lambda: b'Foundation shell 1.0' in self.terminal)
        for turn in range(2):
            self.type(b'echo a$?b', b'a0b')
            self.session.want = True
            self.pump(lambda: self.session.mode == 'slink')
            self.type(b'echo c$?d', b'c0d')
            self.session.close()  # BYE
            data = self.session.output()
            self.sock.sendall(data)
            self.session = slink.HostSession(want=False)
            self.session.on_terminal = self.terminal.extend
            time.sleep(0.3)
            self.type(b'echo e$?f', b'e0f')

    def test_a_silent_host_returns_the_board_to_legacy(self):
        self.pump(lambda: b'Foundation shell 1.0' in self.terminal)
        self.session.want = True
        self.pump(lambda: self.session.mode == 'slink')
        time.sleep(7)  # no BYE: the board gives up after 5 s
        self.session = slink.HostSession(want=False)
        self.session.on_terminal = self.terminal.extend
        start = len(self.terminal)
        self.sock.sendall(b'echo g$?h\r')
        self.pump(lambda: b'g0h' in self.terminal[start:])


if __name__ == '__main__':
    unittest.main()
