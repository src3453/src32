"""The GUI server against the Python stand-in board of tools/slink/test_slink.py.

    tools/slink-gui/.venv/Scripts/python -m unittest discover -s tools/slink-gui -v
"""
import asyncio
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'slink'))

try:
    import uvicorn
    from websockets.exceptions import ConnectionClosed, InvalidStatus
    from websockets.sync.client import connect
    import bridge
    import server
except ImportError as error:  # requirements.txt is not installed
    raise unittest.SkipTest(f'slink-gui: {error}')

from manager import Manager, arguments  # noqa: E402
import slink  # noqa: E402
import slinkinput  # noqa: E402
import test_slink  # noqa: E402

TOKEN = 'test-token'


def free_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def wait_until(condition, timeout=10):
    deadline = time.monotonic() + timeout
    while not condition():
        if time.monotonic() >= deadline:
            raise AssertionError('timed out')
        time.sleep(0.02)


class Messages(unittest.TestCase):
    def test_command_line(self):
        argv = arguments({'port': 'COM5', 'peer': ['a:1', 'b:2'], 'slink': False, 'no_time': True})
        self.assertIn('--port=COM5', argv)
        self.assertEqual([a for a in argv if a.startswith('--peer')], ['--peer=a:1', '--peer=b:2'])
        self.assertIn('--no-time', argv)
        self.assertNotIn('--slink', argv)
        with self.assertRaises(ValueError):
            arguments({})

    def test_input_messages(self):
        encoder = bridge.InputEncoder()
        self.assertEqual(encoder.encode({'t': 'key', 'code': 'KeyA', 'down': True}), [slinkinput.key(4, True)])
        self.assertEqual(encoder.encode({'t': 'key', 'code': 'NoSuchKey', 'down': True}), [])
        self.assertEqual(encoder.encode({'t': 'button', 'button': 2, 'down': True}),
                         [slinkinput.mouse_button(1, True)])
        pad = {'t': 'pad', 'slot': 1, 'connected': True, 'buttons': [1] + [0] * 5 + [1.0] + [0] * 9,
               'axes': [0, -1, 0, 0]}
        plug, events = encoder.encode(pad)
        self.assertEqual(plug, slinkinput.pad_plug(1, True))
        expected, _ = slinkinput.pad_changes(1, (0, (0,) * 6), (1, (0, -32767, 0, 0, 65535, 0)))
        self.assertEqual(events, slinkinput.events(expected))
        self.assertEqual(encoder.encode(pad), [])  # nothing changed
        self.assertEqual(encoder.encode({'t': 'pad', 'slot': 1, 'connected': False}),
                         [slinkinput.pad_plug(1, False)])
        for bad in ({}, {'t': 'nope'}, {'t': 'key'}, {'t': 'pad', 'slot': 9}, []):
            with self.assertRaises(ValueError, msg=bad):
                encoder.encode(bad)

    def test_key_codes_agree_with_the_window_tool(self):
        self.assertLessEqual(set(slinkinput.windows_keys().values()), set(bridge.KEY_USAGES.values()))


class ServerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name) / 'root'
        self.root.mkdir()
        self.board = test_slink.FakeBoard(self.root)
        self.manager = Manager(token_file=Path(self.tmp.name) / 'token')
        self.port = free_port()
        app = server.create_app(self.manager, TOKEN, self.port)
        self.server = uvicorn.Server(uvicorn.Config(app, host='127.0.0.1', port=self.port, log_level='warning',
                                                    timeout_graceful_shutdown=1))
        thread = threading.Thread(target=lambda: asyncio.run(self.server.serve()), daemon=True)
        thread.start()

        def stop():
            self.server.should_exit = True
            thread.join(10)
            self.manager.stop()

        self.addCleanup(stop)
        wait_until(lambda: self.server.started)

    def call(self, method, route, body=None, token=TOKEN, headers=None, **query):
        url = f'http://127.0.0.1:{self.port}{route}'
        if query:
            url += '?' + urllib.parse.urlencode(query)
        headers = {'X-SLINK-Token': token, **(headers or {})}
        if isinstance(body, dict):
            body = json.dumps(body).encode()
            headers['Content-Type'] = 'application/json'
        request = urllib.request.Request(url, data=body, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=20) as response:
                data = response.read()
                kind = response.headers.get_content_type()
                return response.status, json.loads(data) if kind == 'application/json' else data
        except urllib.error.HTTPError as error:
            with error:
                return error.code, json.loads(error.read())

    def socket(self, path, token=TOKEN, origin=None):
        origin = origin or f'http://127.0.0.1:{self.port}'
        sock = self.enterContext(connect(f'ws://127.0.0.1:{self.port}{path}', origin=origin))
        sock.send(token)
        return sock

    def config(self, **changes):
        return {'port': f'tcp:127.0.0.1:{self.board.port}', 'slink': False,
                'term': 0, 'aux': 0, 'api': 0, 'input': 0, **changes}

    def start(self, **changes):
        status, reply = self.call('POST', '/api/daemon/start', self.config(**changes))
        self.assertEqual(status, 200, reply)
        return reply

    def read_until(self, sock, marker):
        data = bytearray()
        while marker not in data:
            data += sock.recv(timeout=10)
        return data

    def test_only_this_page_with_the_token(self):
        self.assertEqual(self.call('GET', '/api/status', token='wrong')[0], 401)
        self.assertEqual(self.call('GET', '/api/status', headers={'Origin': 'http://evil.example'})[0], 403)
        self.assertEqual(self.call('GET', '/api/status', headers={'Host': 'evil.example'})[0], 403)
        self.assertEqual(self.call('GET', '/api/status')[0], 200)
        with self.assertRaises(ConnectionClosed):
            self.socket('/ws/events', token='wrong').recv(timeout=10)
        with self.assertRaises(InvalidStatus):
            self.socket('/ws/events', origin='http://evil.example')

    def test_daemon_lifecycle_and_terminal(self):
        self.assertEqual(self.call('GET', '/api/files', path='/')[0], 409)
        self.assertFalse(self.start()['config']['slink'])
        self.assertEqual(self.call('POST', '/api/daemon/start', self.config())[0], 400)  # already running

        events = self.socket('/ws/events')
        self.assertTrue(json.loads(events.recv(timeout=10))['status']['running'])
        term = self.socket('/ws/stream/term')
        time.sleep(0.3)  # slinkd takes the client
        term.send(b'hi')
        self.read_until(term, b'hi')
        self.assertEqual(self.call('GET', '/api/status')[1]['mode'], 'legacy')

        self.assertEqual(self.call('POST', '/api/daemon/switch')[0], 200)
        wait_until(lambda: self.call('GET', '/api/status')[1]['mode'] == 'slink')
        status = self.call('GET', '/api/status')[1]
        self.assertEqual(status['role'], 'Foundation')
        self.assertIn('FILE', status['channels'])
        term.send(b'abc')
        self.read_until(term, b'ABC')

        self.assertFalse(self.call('POST', '/api/daemon/stop')[1]['running'])
        wait_until(lambda: self.board.byes == 1)
        logs = [line['text'] for line in self.manager.journal.after(0)]
        self.assertTrue(any('slink mode' in text for text in logs), logs)

    def test_traffic_counts_per_channel(self):
        events = self.socket('/ws/events')
        self.start()
        term = self.socket('/ws/stream/term')
        time.sleep(0.3)
        term.send(b'hi')
        self.read_until(term, b'hi')
        traffic = self.manager.traffic
        self.assertEqual(traffic['UART'], [2, 2])  # legacy mode: only the line itself
        self.assertEqual(traffic['CONSOLE'], [0, 0])

        self.call('POST', '/api/daemon/switch')
        wait_until(lambda: self.call('GET', '/api/status')[1]['mode'] == 'slink')
        term.send(b'abc')
        self.read_until(term, b'ABC')
        for name in ('LINK', 'CONSOLE'):
            self.assertTrue(all(traffic[name]), (name, traffic))
        self.assertEqual(traffic['AUX'], [0, 0])
        self.assertEqual(traffic['PERIPH'][1], 0)  # the clock goes one way
        self.assertGreater(traffic['PERIPH'][0], 0)

        deadline = time.monotonic() + 5
        while json.loads(events.recv(timeout=5))['traffic']['CONSOLE'] != traffic['CONSOLE']:
            self.assertLess(time.monotonic(), deadline)
        self.call('POST', '/api/daemon/stop')
        self.board = test_slink.FakeBoard(self.root)  # it takes one connection
        self.start()
        self.assertEqual(self.manager.traffic['CONSOLE'], [0, 0])  # counted anew

    def test_files(self):
        self.start(slink=True)
        wait_until(lambda: self.call('GET', '/api/status')[1]['mode'] == 'slink')
        data = os.urandom(20000)
        self.assertEqual(self.call('POST', '/api/files/mkdir', {'path': '/d'})[0], 200)
        self.assertEqual(self.call('PUT', '/api/files/content', data, path='/d/f.bin')[1], {'size': len(data)})
        self.assertEqual((self.root / 'd/f.bin').read_bytes(), data)
        self.assertEqual(self.call('GET', '/api/files/content', path='/d/f.bin')[1], data)
        self.assertEqual(self.call('GET', '/api/files', path='/d')[1],
                         [{'name': 'f.bin', 'dir': False, 'size': len(data)}])
        self.assertEqual(self.call('POST', '/api/files/rename', {'old': '/d/f.bin', 'new': '/g.bin'})[0], 200)
        self.assertEqual(self.call('DELETE', '/api/files', path='/g.bin')[0], 200)
        status, reply = self.call('GET', '/api/files/content', path='/g.bin')
        self.assertEqual(status, 400)
        self.assertIn('NOT_FOUND', reply['detail'])
        self.assertEqual(self.call('DELETE', '/api/files', path='/', directory='true')[0], 400)
        self.assertEqual(self.call('DELETE', '/api/files', path='/d', directory='true')[0], 200)

    def test_input(self):
        self.start(slink=True, no_time=True)
        wait_until(lambda: self.call('GET', '/api/status')[1]['mode'] == 'slink')
        sock = self.socket('/ws/input')
        self.assertEqual(sock.recv(timeout=10), 'ready')
        sock.send(json.dumps({'t': 'key', 'code': 'KeyA', 'down': True}))

        def received():
            return [p for c, p in self.board.received if c == slink.CH_PERIPH]

        wait_until(lambda: len(received()) == 1)
        sock.close()
        wait_until(lambda: len(received()) == 2)
        self.assertEqual(received(), [slinkinput.key(4, True), slinkinput.RESET_ALL])

    def test_a_failed_start_releases_the_line_and_ports(self):
        with socket.socket() as busy:
            busy.bind(('127.0.0.1', 0))
            busy.listen()
            free = free_port()
            status, reply = self.call('POST', '/api/daemon/start',
                                      self.config(term=free, aux=busy.getsockname()[1]))
            self.assertEqual(status, 502, reply)
        with socket.socket() as again:
            again.bind(('127.0.0.1', free))  # the terminal port was given back
        status = self.call('GET', '/api/status')[1]
        self.assertFalse(status['running'])
        self.assertTrue(status['error'])


if __name__ == '__main__':
    unittest.main()
