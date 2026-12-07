"""Foundation's http command through the CNET HTTP bridge (doc/spec_NET_http.md).

src32_testbench runs Foundation with the CNET card on a UDP segment whose only peer is
tools/http-bridge/http_bridge.py, run in this process. The bridge fetches from a small web server in
this process.

    python -m unittest discover -s foundation/tests/http -v

Needs what foundation/tests/cnet needs (testbench, Clang, Cargo with wasm32, localhost UDP).
"""
import http.server
from pathlib import Path
import sys
import tempfile
import threading
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / 'cnet'))
sys.path.insert(0, str(ROOT / 'tools/http-bridge'))
sys.path.insert(0, str(ROOT / 'tools/cnet-bridge'))
import test_cnet  # noqa: E402
import test_telnet  # noqa: E402
import http_bridge as hb  # noqa: E402
import l3p  # noqa: E402

PAGE = b'<html><body><h1>Hello</h1><p>from the web</p></body></html>\n'


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == '/gone':
            self.send_response(404)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', '4')
            self.end_headers()
            self.wfile.write(b'nope')
            return
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(PAGE)))
        self.end_headers()
        self.wfile.write(PAGE)

    def do_HEAD(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(PAGE)))
        self.end_headers()

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        body = b'posted ' + data
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class HttpTests(unittest.TestCase):
    run_shell = test_telnet.TelnetTests.run_shell

    @classmethod
    def setUpClass(cls):
        test_cnet.CnetTests.setUpClass.__func__(cls)
        cls.web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        cls.web_port = cls.web.server_address[1]
        threading.Thread(target=cls.web.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.web.shutdown()
        cls.web.server_close()
        test_cnet.CnetTests.tearDownClass.__func__(cls)

    def setUp(self):
        self.testbench_port = test_cnet.free_udp_port()
        self.segment = l3p.Segment(('127.0.0.1', 0), test_cnet.SEGMENT_ID,
                                   peers=[('127.0.0.1', self.testbench_port)])
        self.node = l3p.Node(self.segment, test_cnet.NET, hb.BRIDGE_NODE)
        self.bridge = hb.Bridge(self.node, hb.Config(['127.0.0.1']))
        self.segment.start()

    def tearDown(self):
        self.bridge.close()
        self.segment.close()

    def test_get(self):
        text = self.run_shell((30, f'http http://127.0.0.1:{self.web_port}/\\n'), (300, 'echo status=$?\\n'))
        self.assertIn('<h1>Hello</h1><p>from the web</p>', text)
        self.assertIn('status=0', text)

    def test_head_of_the_response(self):
        text = self.run_shell((30, f'http -I http://127.0.0.1:{self.web_port}/\\n'), (300, 'echo status=$?\\n'))
        self.assertIn('HTTP 200', text)
        self.assertIn('Content-Type: text/html; charset=utf-8', text)
        self.assertIn(f'Content-Location: http://127.0.0.1:{self.web_port}/', text)

    def test_error_status_and_refusal(self):
        text = self.run_shell((30, f'http -i http://127.0.0.1:{self.web_port}/gone\\n'), (250, 'echo status=$?\\n'))
        self.assertIn('HTTP 404', text)
        self.assertIn('nope', text)
        self.assertIn('status=1', text)
        text = self.run_shell((30, 'http -i http://10.1.2.3/\\n'))
        self.assertIn('HTTP 403', text)
        self.assertIn('not allowed by the bridge', text)

    def test_post(self):
        text = self.run_shell((30, f'http -d a=1 http://127.0.0.1:{self.web_port}/\\n'))
        self.assertIn('posted a=1', text)


if __name__ == '__main__':
    unittest.main()
