"""Tests for the CNET HTTP bridge (doc/spec_NET_http.md).

    python -m unittest discover -s tools/http-bridge -v

A Python client stands in for Foundation's http command: a CNET node on the
far end of a localhost UDP segment that opens an L3P stream to the bridge.
The web server is http.server on localhost, run in this process.
"""
import gzip
import http.server
import socket
import sys
import threading
import unittest
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'l3p'))
import http_bridge as hb  # noqa: E402
import l3p  # noqa: E402

NET = 1
CLIENT_NODE = 0x0010

JA = 'こんにちは、世界'
PAGE = '<!doctype html><title>t</title><p>' + JA + '</p>'


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    seen = []

    def log_message(self, *args):
        pass

    def reply(self, status, body, headers=()):
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        if not any(n.lower() == 'content-length' for n, _ in headers) and not any(
                n.lower() == 'transfer-encoding' for n, _ in headers):
            self.send_header('Content-Length', str(len(body)))
        self.send_header('Connection', 'close')
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        Handler.seen.append((self.command, self.path, dict(self.headers)))
        path = self.path
        if path == '/':
            self.reply(200, PAGE.encode('utf-8'), [('Content-Type', 'text/html; charset=utf-8')])
        elif path == '/sjis':
            self.reply(200, PAGE.encode('shift_jis'), [('Content-Type', 'text/html; charset=Shift_JIS')])
        elif path == '/meta':
            body = b'<html><head><meta charset="euc-jp"></head><body>' + JA.encode('euc-jp')
            self.reply(200, body, [('Content-Type', 'text/html')])
        elif path == '/latin':
            self.reply(200, b'caf\xe9', [('Content-Type', 'text/plain')])
        elif path == '/gz':
            self.reply(200, gzip.compress(PAGE.encode()), [('Content-Type', 'text/html'), ('Content-Encoding', 'gzip')])
        elif path == '/deflate':
            self.reply(200, zlib.compress(PAGE.encode()), [('Content-Type', 'text/html'), ('Content-Encoding', 'deflate')])
        elif path == '/chunked':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Transfer-Encoding', 'chunked')
            self.send_header('Connection', 'close')
            self.end_headers()
            data = PAGE.encode()
            for i in range(0, len(data), 7):
                piece = data[i:i + 7]
                self.wfile.write(b'%x\r\n%s\r\n' % (len(piece), piece))
            self.wfile.write(b'0\r\n\r\n')
        elif path == '/redir':
            self.reply(302, b'', [('Location', '/')])
        elif path == '/loop':
            self.reply(302, b'', [('Location', '/loop')])
        elif path == '/offsite':
            self.reply(302, b'', [('Location', 'http://forbidden.invalid/')])
        elif path == '/big':
            self.reply(200, b'x' * 5000, [('Content-Type', 'application/octet-stream')])
        elif path == '/image':
            self.reply(200, bytes(range(256)) * 8, [('Content-Type', 'image/png')])
        elif path == '/missing':
            self.reply(404, b'<h1>nope</h1>', [('Content-Type', 'text/html')])
        elif path == '/slow':
            threading.Event().wait(2.0)
            self.reply(200, b'late', [('Content-Type', 'text/plain')])
        else:
            self.reply(404, b'', [])

    def do_POST(self):
        length = int(self.headers.get('Content-Length', 0))
        data = self.rfile.read(length)
        Handler.seen.append((self.command, self.path, dict(self.headers), data))
        if self.path == '/redir':
            self.reply(303, b'', [('Location', '/')])
        else:
            self.reply(200, b'got ' + data, [('Content-Type', 'text/plain')])


class Client:
    def __init__(self, bridge_port):
        self.segment = l3p.Segment(('127.0.0.1', 0), peers=[('127.0.0.1', bridge_port)])
        self.node = l3p.Node(self.segment, NET, CLIENT_NODE)
        self.segment.start()
        self.endpoint = l3p.Endpoint(self.node)

    def close(self):
        self.endpoint.close()
        self.segment.close()

    def request(self, raw, timeout=20):
        """Sends raw, returns (status, headers {lower: value}, body)."""
        assoc = self.endpoint.open_stream(NET, hb.BRIDGE_NODE, hb.BRIDGE_SOCKET)
        assoc.write(raw)
        data = bytearray()
        while True:
            chunk = assoc.read(timeout=timeout)
            if not chunk:
                break
            data += chunk
        assoc.close()
        return parse_response(bytes(data))

    def get(self, url, extra=''):
        return self.request(f'GET {url} HTTP/1.0\r\n{extra}\r\n'.encode())


def parse_response(data):
    head, _, body = data.partition(b'\r\n\r\n')
    lines = head.decode('utf-8').split('\r\n')
    status = int(lines[0].split(' ')[1])
    headers = {}
    for line in lines[1:]:
        name, _, value = line.partition(': ')
        headers[name.lower()] = value
    return status, headers, body


class BridgeTests(unittest.TestCase):
    allow = ['127.0.0.1']
    max_body = 1 << 20
    timeout = 10.0

    @classmethod
    def setUpClass(cls):
        cls.web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        cls.web_port = cls.web.server_address[1]
        threading.Thread(target=cls.web.serve_forever, daemon=True).start()
        cls.segment = l3p.Segment(('127.0.0.1', 0))
        cls.node = l3p.Node(cls.segment, NET, hb.BRIDGE_NODE)
        cls.bridge = hb.Bridge(cls.node, hb.Config(cls.allow, False, cls.max_body, cls.timeout))
        cls.segment.start()
        cls.client = Client(cls.segment.port)

    @classmethod
    def tearDownClass(cls):
        cls.client.close()
        cls.bridge.close()
        cls.segment.close()
        cls.web.shutdown()
        cls.web.server_close()

    def url(self, path):
        return f'http://127.0.0.1:{self.web_port}{path}'

    def test_get_html(self):
        status, headers, body = self.client.get(self.url('/'), 'Accept: text/html\r\n')
        self.assertEqual(status, 200)
        self.assertEqual(headers['content-type'], 'text/html; charset=utf-8')
        self.assertEqual(headers['content-length'], str(len(body)))
        self.assertEqual(headers['content-location'], self.url('/'))
        self.assertEqual(body.decode('utf-8'), PAGE)
        seen = Handler.seen[-1]
        self.assertEqual(seen[2]['Accept'], 'text/html')
        self.assertEqual(seen[2]['User-Agent'], hb.USER_AGENT)
        self.assertEqual(seen[2]['Connection'], 'close')

    def test_charsets(self):
        for path in ('/sjis', '/meta'):
            status, headers, body = self.client.get(self.url(path))
            self.assertEqual(status, 200, path)
            self.assertTrue(headers['content-type'].endswith('charset=utf-8'), path)
            self.assertIn(JA, body.decode('utf-8'), path)
        status, headers, body = self.client.get(self.url('/latin'))
        self.assertEqual(body.decode('utf-8'), 'café')
        self.assertEqual(headers['content-type'], 'text/plain; charset=utf-8')

    def test_compression_and_chunking(self):
        for path in ('/gz', '/deflate', '/chunked'):
            status, headers, body = self.client.get(self.url(path))
            self.assertEqual(status, 200, path)
            self.assertEqual(body.decode('utf-8'), PAGE, path)
            self.assertEqual(headers['content-length'], str(len(body)), path)

    def test_redirects(self):
        status, headers, body = self.client.get(self.url('/redir'))
        self.assertEqual(status, 200)
        self.assertEqual(headers['content-location'], self.url('/'))
        self.assertEqual(body.decode('utf-8'), PAGE)
        status, _, body = self.client.get(self.url('/loop'))
        self.assertEqual(status, 502)
        self.assertIn(b'redirects', body)

    def test_redirect_target_is_checked(self):
        status, _, body = self.client.get(self.url('/offsite'))
        self.assertEqual(status, 403)
        self.assertIn(b'forbidden.invalid', body)

    def test_not_allowed(self):
        status, headers, body = self.client.get('http://example.invalid/')
        self.assertEqual(status, 403)
        self.assertEqual(headers['content-type'], 'text/plain; charset=utf-8')

    def test_error_status_is_passed(self):
        status, headers, body = self.client.get(self.url('/missing'))
        self.assertEqual(status, 404)
        self.assertEqual(body, b'<h1>nope</h1>')

    def test_binary_is_unchanged(self):
        status, headers, body = self.client.get(self.url('/image'))
        self.assertEqual(headers['content-type'], 'image/png')
        self.assertEqual(body, bytes(range(256)) * 8)

    def test_head(self):
        raw = f'HEAD {self.url("/")} HTTP/1.0\r\n\r\n'.encode()
        status, headers, body = self.client.request(raw)
        self.assertEqual(status, 200)
        self.assertEqual(body, b'')
        self.assertEqual(Handler.seen[-1][0], 'HEAD')

    def test_post(self):
        raw = (f'POST {self.url("/echo")} HTTP/1.0\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\nhello').encode()
        status, headers, body = self.client.request(raw)
        self.assertEqual((status, body), (200, b'got hello'))
        self.assertEqual(Handler.seen[-1][2]['Content-Type'], 'text/plain')
        # 303 turns the POST into a GET
        raw = f'POST {self.url("/redir")} HTTP/1.0\r\nContent-Length: 1\r\n\r\nx'.encode()
        status, headers, body = self.client.request(raw)
        self.assertEqual(status, 200)
        self.assertEqual(body.decode('utf-8'), PAGE)
        self.assertEqual(Handler.seen[-1][0], 'GET')

    def test_bad_requests(self):
        cases = [b'FETCH http://127.0.0.1/ HTTP/1.0\r\n\r\n', b'GET /relative HTTP/1.0\r\n\r\n',
                 b'GET ftp://127.0.0.1/ HTTP/1.0\r\n\r\n', b'GET http://127.0.0.1/\r\n\r\n',
                 b'GET http://127.0.0.1/ HTTP/1.0\r\nbroken header\r\n\r\n']
        for raw in cases:
            status, _, _ = self.client.request(raw)
            self.assertEqual(status, 400, raw)
        raw = f'POST {self.url("/")} HTTP/1.0\r\n\r\n'.encode()
        self.assertEqual(self.client.request(raw)[0], 400)
        raw = f'POST {self.url("/")} HTTP/1.0\r\nContent-Length: 99999999\r\n\r\n'.encode()
        self.assertEqual(self.client.request(raw)[0], 413)

    def test_lf_only_request(self):
        status, _, body = self.client.request(f'GET {self.url("/")} HTTP/1.0\n\n'.encode())
        self.assertEqual(status, 200)

    def test_unreachable(self):
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
        s.close()
        status, _, _ = self.client.get(f'http://127.0.0.1:{port}/')
        self.assertIn(status, (502, 504))  # Windows retries a refused connect until the timeout

    def test_parse_helpers(self):
        self.assertEqual(hb.split_url('https://example.org/a?b=1#c'), ('https', 'example.org', 443, '/a?b=1'))
        self.assertEqual(hb.split_url('http://example.org:8080'), ('http', 'example.org', 8080, '/'))
        with self.assertRaises(hb.BadRequest):
            hb.split_url('http://a b/')


class LimitTests(BridgeTests):
    """The same bridge with a small body limit and a short timeout."""
    max_body = 1000
    timeout = 0.5

    def test_truncated(self):
        status, headers, body = self.client.get(self.url('/big'))
        self.assertEqual(status, 200)
        self.assertEqual(len(body), 1000)
        self.assertEqual(headers['x-bridge-truncated'], '1')
        self.assertEqual(headers['content-length'], '1000')

    def test_timeout(self):
        status, _, _ = self.client.get(self.url('/slow'))
        self.assertEqual(status, 504)

    # the inherited tests that need the default limits
    test_binary_is_unchanged = None


if __name__ == '__main__':
    unittest.main()
