"""Host tests of SLINK (doc/spec_SLINK.md §13): codec, link, switch, slinkd.

    python -m unittest discover -s tools/slink -v

The board here is a Python stand-in; foundation/tests/slink runs the same
tools against the kernel in the emulator.
"""
import os
from pathlib import Path
import random
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest

HERE = Path(__file__).resolve().parent
for path in (HERE, HERE.parent / 'l3p', HERE.parent / 'cfp-server'):
    sys.path.insert(0, str(path))
import slink  # noqa: E402
import slinkd  # noqa: E402
import slinkfs
import slinkinput  # noqa: E402


class Clock:
    def __init__(self):
        self.now = 100.0

    def __call__(self):
        return self.now


class Codec(unittest.TestCase):
    def test_cobs_round_trip_at_the_block_boundaries(self):
        for size in (0, 1, 253, 254, 255, 508, 1060):
            for data in (bytes(size), b'x' * size, os.urandom(size)):
                encoded = slink.cobs_encode(data)
                self.assertNotIn(0, encoded)
                self.assertEqual(slink.cobs_decode(encoded), data)

    def test_frames(self):
        self.assertEqual(slink.crc16(b'123456789'), 0x29B1)
        payload = bytes(slink.MTU)
        wire = slink.encode_frame(slink.DATA, 3, 7, 9, payload)
        self.assertLessEqual(len(wire), slink.MAX_WIRE)
        self.assertEqual(slink.decode_frame(wire[1:-1]), (slink.DATA, 3, 7, 9, payload))
        with self.assertRaises(ValueError):
            slink.encode_frame(slink.DATA, 3, 0, 0, bytes(slink.MTU + 1))
        broken = bytearray(wire[1:-1])
        broken[len(broken) // 2] ^= 0x40
        self.assertIsNone(slink.decode_frame(bytes(broken)))
        self.assertIsNone(slink.decode_frame(b'plain text\r\n'))


class Pair:
    """A host Link and a board Link joined by a lossy line."""

    def __init__(self, loss=0.0, seed=1):
        self.clock = Clock()
        self.random = random.Random(seed)
        self.loss = loss
        self.host = slink.Link(clock=self.clock)
        self.board = slink.Link(role=slink.ROLE_FOUNDATION, rxbuf=4096, clock=self.clock)
        self.got = {'host': [], 'board': []}
        self.down = []
        self.host.on_data = lambda c, p: self.got['host'].append((c, p))
        self.board.on_data = lambda c, p: self.got['board'].append((c, p))
        self.host.on_down = self.down.append
        self.board.listen()
        self.host.start()
        self.in_flight = []

    def run(self, seconds, step=0.01):
        for _ in range(int(seconds / step)):
            self.clock.now += step
            for source, target in ((self.host, self.board), (self.board, self.host)):
                source.tick()
                data = source.output()
                # Lose, damage or deliver each frame on its own.
                for chunk in data.split(b'\x00'):
                    if not chunk:
                        continue
                    roll = self.random.random()
                    if roll < self.loss:
                        continue
                    if roll < self.loss * 1.5:
                        chunk = chunk[:-1]
                    target.feed(b'\x00' + chunk + b'\x00')


class LinkTests(unittest.TestCase):
    def test_everything_arrives_once_and_in_order_despite_loss(self):
        pair = Pair(loss=0.1)
        pair.run(1)
        self.assertTrue(pair.host.up and pair.board.up)
        sent = [(random.choice((slink.CH_CNET, slink.CH_FILE)), struct.pack('>I', i) + bytes(i % 700))
                for i in range(600)]  # SEQ wraps twice
        for chan, payload in sent:
            self.assertTrue(pair.host.send(chan, payload))
            pair.board.send(chan, payload)
        pair.run(60)
        for side in ('host', 'board'):
            for chan in (slink.CH_CNET, slink.CH_FILE):
                self.assertEqual([p for c, p in pair.got[side] if c == chan],
                                 [p for c, p in sent if c == chan], (side, chan))
        self.assertEqual(pair.down, [])

    def test_window_respects_the_receive_buffer(self):
        pair = Pair()
        pair.run(0.5)
        for _ in range(40):
            pair.host.send(slink.CH_CNET, bytes(1000))
        self.assertLessEqual(len(pair.host.output()), 4096 - slink.ACK_SPACE)
        for _ in range(100):
            pair.host.send(slink.CH_CNET, b'')
        self.assertLessEqual(len(pair.host.unacked), slink.WINDOW_FRAMES)

    def test_console_credit_stops_the_sender_until_the_receiver_advances_it(self):
        pair = Pair()
        pair.board._send_ack = lambda: None  # the board never advances the limit
        pair.host.start()
        pair.board.listen()
        for _ in range(30):
            pair.clock.now += 0.01
            pair.host.tick()
            pair.board.feed(pair.host.output())
            pair.host.feed(pair.board.output())
        self.assertTrue(pair.host.up)
        for _ in range(8):
            pair.host.send(slink.CH_CONSOLE, bytes(200))
        pair.host.send(slink.CH_CNET, b'other channels move on')
        self.assertEqual(pair.host.sent_bytes[slink.CH_CONSOLE], 1000)
        self.assertEqual(pair.host.queued(slink.CH_CNET), 0)
        self.assertEqual(pair.host.queued(slink.CH_CONSOLE), 3)

    def test_a_silent_peer_is_lost_after_five_seconds(self):
        pair = Pair()
        pair.run(0.5)
        for _ in range(60):
            pair.clock.now += 0.1
            pair.host.tick()
        self.assertEqual(pair.down, ['link lost'])

    def test_unframed_text_ends_the_link(self):
        pair = Pair()
        pair.run(0.5)
        text = []
        pair.host.on_text = text.append
        pair.host.feed(b'SRC32 BIOS\r\nboot> ')
        pair.clock.now += 0.3
        pair.host.tick()
        self.assertFalse(pair.host.up)
        self.assertEqual(text, [b'SRC32 BIOS\r\nboot> '])


class SwitchTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.session = slink.HostSession(clock=self.clock)
        self.terminal = bytearray()
        self.session.on_terminal = self.terminal.extend

    def test_no_frame_is_sent_without_a_reply(self):
        self.session.tick()
        self.assertEqual(self.session.output(), slink.SWITCH)
        self.session.feed(b'old board\r\n\x00\x1b_sli')
        for _ in range(60):
            self.clock.now += 0.01
            self.session.tick()
            self.assertEqual(self.session.output(), b'')
        self.assertEqual(self.session.mode, 'legacy')
        self.assertEqual(bytes(self.terminal), b'old board\r\n\x00\x1b_sli')

    def test_reply_split_across_reads_then_hello(self):
        self.session.tick()
        self.session.output()
        for byte in b'ok> ' + slink.SWITCH_REPLY:
            self.session.feed(bytes([byte]))
        self.assertEqual(self.session.mode, 'hello')
        self.assertEqual(bytes(self.terminal), b'ok> ')
        self.session.tick()
        frame = slink.decode_frame(self.session.output().strip(b'\x00'))
        self.assertEqual(frame[0], slink.HELLO)

    def test_legacy_input_is_paced(self):
        self.session.want = False
        self.session.write_terminal(b'abc')
        sent = []
        for _ in range(40):
            self.clock.now += 0.001
            self.session.tick()
            if data := self.session.output():
                sent.append((self.clock.now, data))
        self.assertEqual(b''.join(d for _, d in sent), b'abc')
        self.assertTrue(all(len(d) == 1 for _, d in sent))
        self.assertGreaterEqual(sent[1][0] - sent[0][0], 0.0099)


class InputMessages(unittest.TestCase):
    def test_events_use_the_pec_encoding(self):
        self.assertEqual(slinkinput.mouse_move(5, -3), bytes.fromhex('00 21000005 2101fffd'.replace(' ', '')))
        self.assertEqual(slinkinput.mouse_wheel(-120), bytes.fromhex('0031' + '00ff88'))
        self.assertEqual(slinkinput.mouse_position(700, -4), bytes.fromhex('01027f0000'))
        self.assertEqual(slinkinput.pad_plug(1, True), bytes([2, 1, 7]))

    def test_xinput_state_becomes_changes(self):
        idle = (0, (0,) * 6)
        state = slinkinput.pad_values(0x1000 | 0x0010, 255, 0, 100, 32767, -32768, -32768)
        self.assertEqual(state, (1 | 1 << 9, (100, -32767, -32768, 32767, 65535, 0)))
        words, sent = slinkinput.pad_changes(2, idle, state)
        self.assertIn(slinkinput.event(slinkinput.PAD_BUTTON, 4, 0, 1), words)
        self.assertIn(slinkinput.event(slinkinput.PAD_AXIS, 4, 4, 65535), words)
        self.assertEqual(sent[1][0], 0)  # below the dead zone: not sent, still pending
        self.assertEqual(slinkinput.pad_changes(2, sent, state), ([], sent))

    def test_key_tables_use_distinct_positions(self):
        for table in (slinkinput.windows_keys(), slinkinput.x11_keys()):
            letters = sorted(v for v in table.values() if 4 <= v <= 39)
            self.assertEqual(sorted(set(letters)), list(range(4, 40)))
            self.assertTrue(all(0 < v < 256 for v in table.values()))


class FakeBoard(threading.Thread):
    """Legacy echo until the switch command, then a Foundation-like link whose
    console echoes in upper case and whose FILE channel is a CfpServer."""

    def __init__(self, root):
        super().__init__(daemon=True)
        import cfp_server

        self.cfp = cfp_server
        self.server = cfp_server.CfpServer([cfp_server.Export('root', cfp_server.HostDir(root))])
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen()
        self.port = self.listener.getsockname()[1]
        self.link = slink.Link(role=slink.ROLE_FOUNDATION, rxbuf=4096)
        self.link.on_data = self.data
        self.slink_mode = False
        self.received = []
        self.byes = 0
        self.link.on_bye = self.bye
        self.session = None
        self.start()

    def bye(self):
        self.byes += 1
        self.slink_mode = False

    def data(self, chan, payload):
        self.received.append((chan, payload))
        if chan == slink.CH_CONSOLE:
            self.link.send(chan, b'\x00' + payload[1:].upper())
        elif chan == slink.CH_FILE:
            class Assoc:
                user, name = self.session, 'host'
            if payload[0] == self.cfp.T_HELLO:  # a new session (spec_SLINK §10)
                self.server.on_close(Assoc, None)
                Assoc.user = self.cfp.Session()
            reply = self.server.on_request(Assoc, payload)
            self.session = Assoc.user
            self.link.send(chan, reply)
        elif chan in (slink.CH_CNET, slink.CH_AUX):
            self.link.send(chan, payload)

    def run(self):
        sock, _ = self.listener.accept()
        self.listener.close()
        with sock:
            self.serve(sock)

    def serve(self, sock):
        sock.settimeout(0.005)
        legacy = bytearray()
        while True:
            try:
                data = sock.recv(4096)
                if not data:
                    return
            except socket.timeout:
                data = b''
            except OSError:
                return
            out = b''
            if self.slink_mode:
                self.link.feed(data)
                self.link.tick()
                out = self.link.output()
            else:
                legacy += data
                if slink.SWITCH in legacy:
                    legacy.clear()
                    self.slink_mode = True
                    self.link.listen()
                    out = slink.SWITCH_REPLY
                elif b'\x00' not in legacy:
                    out = bytes(legacy)
                    legacy.clear()
            if out:
                sock.sendall(out)


def read_until(sock, marker, timeout=5):
    sock.settimeout(timeout)
    data = bytearray()
    while marker not in data:
        more = sock.recv(4096)
        if not more:
            raise AssertionError(f'closed after {bytes(data)!r}')
        data += more
    return bytes(data)


class DaemonTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name) / 'root'
        self.root.mkdir()
        self.board = FakeBoard(self.root)
        self.token_file = Path(self.tmp.name) / 'token'

    def daemon(self, *extra):
        args = slinkd.parser().parse_args(
            ['--port', f'tcp:127.0.0.1:{self.board.port}', '--term', '0', '--aux', '0', '--api', '0',
             '--input', '0', '--token-file', str(self.token_file), *extra])
        daemon = slinkd.Daemon(args)
        thread = threading.Thread(target=daemon.run, daemon=True)
        thread.start()

        def stop():
            daemon.stop.set()
            thread.join(5)

        self.addCleanup(stop)
        return daemon, stop

    def connect(self, port):
        sock = socket.create_connection(('127.0.0.1', port), timeout=5)
        self.addCleanup(sock.close)
        return sock

    def test_legacy_until_a_file_client_then_bye_on_exit(self):
        daemon, stop = self.daemon()
        term = self.connect(daemon.term.port)
        term.sendall(b'hi')
        self.assertIn(b'hi', read_until(term, b'hi'))
        self.assertFalse(self.board.slink_mode)

        client = slinkfs.Client(slinkfs.ApiTransport(daemon.api.port, token_file=self.token_file))
        self.assertTrue(self.board.slink_mode)
        term.sendall(b'abc')
        read_until(term, b'ABC')

        data = os.urandom(20000)
        client.mkdir('/d')
        client.write_file('/d/f.bin', data)
        self.assertEqual((self.root / 'd/f.bin').read_bytes(), data)
        client.write_file('/d/f.bin', data[::-1])  # replaces it
        self.assertEqual(client.read_file('/d/f.bin'), data[::-1])
        self.assertEqual([n for n, _ in client.listdir('/d')], ['f.bin'])
        client.rename('/d/f.bin', '/g.bin')
        self.assertEqual(client.stat('/g.bin')['size'], len(data))
        client.remove('/g.bin')
        with self.assertRaisesRegex(slinkfs.FsError, 'NOT_FOUND'):
            client.read_file('/g.bin')
        client.close()
        stop()
        time.sleep(0.1)
        self.assertEqual(self.board.byes, 1)

    def test_input_and_clock_go_to_the_board(self):
        def received():
            return [p for c, p in self.board.received if c == slink.CH_PERIPH]

        def wait_for(count):
            deadline = time.monotonic() + 5
            while len(received()) < count:
                self.assertLess(time.monotonic(), deadline, received())
                time.sleep(0.01)

        daemon, _ = self.daemon()
        client = slinkinput.InputClient(daemon.input.port, token_file=self.token_file)
        client.send(slinkinput.key(4, True))
        client.send(slinkinput.mouse_position(10, 20))
        wait_for(3)
        kind, seconds, nanoseconds = struct.unpack('>BQI', received()[0])
        self.assertEqual(kind, 4)
        self.assertLess(abs(seconds - time.time()), 10)
        self.assertLess(nanoseconds, 10**9)
        self.assertEqual(received()[1:], [bytes.fromhex('0000040001'), bytes.fromhex('01000a0014')])
        client.close()
        wait_for(4)
        self.assertEqual(received()[3], slinkinput.RESET_ALL)  # nothing stays held

    def test_bad_token_is_refused(self):
        daemon, _ = self.daemon()
        sock = self.connect(daemon.api.port)
        sock.sendall(b'POST / HTTP/1.1\r\n\r\n')
        self.assertEqual(sock.recv(100), b'')
        self.assertFalse(self.board.slink_mode)

    def test_cnet_frames_cross_between_udp_and_the_line(self):
        import l3p

        peer = l3p.Segment(('127.0.0.1', 0))
        seen = []
        peer.on_frame = seen.append
        peer.start()
        self.addCleanup(peer.close)
        daemon, _ = self.daemon('--bind', '127.0.0.1:0', '--peer', f'127.0.0.1:{peer.port}', '--net', '1')
        deadline = time.monotonic() + 5
        while not any(c == slink.CH_CNET for c, _ in self.board.received):
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        info = next(p for c, p in self.board.received if c == slink.CH_CNET)
        self.assertEqual(struct.unpack('>BBBHiI', info)[:5], (1, 1, 0, 1, -1))
        peer.peers = [('127.0.0.1', daemon.segment.port)]
        frame = l3p.link_frame(0xFFFF, 0x1234, l3p.LINK_DATAGRAM, os.urandom(1040))
        peer.send(frame)  # the fake board echoes it back
        while frame not in seen:
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        self.assertEqual(daemon.board_node, 0x1234)

    def test_aux(self):
        daemon, _ = self.daemon()
        aux = self.connect(daemon.aux.port)
        deadline = time.monotonic() + 5
        while daemon.session.mode != 'slink':
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        aux.sendall(b'\x00\x01binary')
        read_until(aux, b'\x00\x01binary')


if __name__ == '__main__':
    unittest.main()
