"""The browser window (/bin/browse) through the CNET HTTP bridge and the display server.

src32_testbench runs Foundation with the CNET card on a UDP segment whose only peer is
tools/http-bridge/http_bridge.py (in this process), which fetches from a small web server (also here).
`browse URL` is typed into the shell; the framebuffer is checked at a few pixels.

    python -m unittest discover -s foundation/tests/browse -v
    BROWSE_DUMP=page.ppm python -m unittest discover -s foundation/tests/browse   # keep a screenshot

Needs what foundation/tests/cnet needs (testbench, Clang, Cargo with wasm32, localhost UDP).
"""
import http.server
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
for sub in ('foundation/tests/cnet', 'tools/http-bridge', 'tools/cnet-bridge'):
    sys.path.insert(0, str(ROOT / sub))
import test_cnet  # noqa: E402
import http_bridge as hb  # noqa: E402
import l3p  # noqa: E402

WHITE, FACE = (255, 255, 255), (192, 192, 192)

INDEX = '''<!doctype html>
<html><head><title>Test page</title></head><body>
<h1>Hello browser</h1>
<p>This is a <b>test</b> page with a <a href="/next">link</a> and Japanese text: \u65e5\u672c\u8a9e\u306e\u30da\u30fc\u30b8\u3067\u3059\u3002</p>
<ul><li>one</li><li>two</li></ul>
<table border="1"><tr><th>A</th><th>B</th></tr><tr><td>1</td><td>2</td></tr></table>
<hr>
<pre>fixed
  width</pre>
</body></html>
'''
NEXT = '<html><head><title>Next</title></head><body><h2>Second page</h2><p>You followed the link.</p></body></html>'


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        body = (NEXT if self.path == '/next' else INDEX).encode('utf-8')
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def read_ppm(path):
    data = Path(path).read_bytes()
    parts = data.split(None, 4)
    width, height = int(parts[1]), int(parts[2])
    pixels = data[len(data) - width * height * 3:]
    return width, height, pixels


class BrowseTests(unittest.TestCase):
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

    def run_browser(self, args, mouse=(), keys=(), frames=700):
        run = Path(tempfile.mkdtemp(dir=self.work))
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'cnet.cpt32card').write_bytes(self.card)
        (run / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n'
            'network_segment:\n'
            f'  - name: lan\n    network: {test_cnet.NET}\n'
            f'    udp:\n      bind: "127.0.0.1:{self.testbench_port}"\n'
            f'      peers: ["127.0.0.1:{self.segment.port}"]\n      segment_id: {test_cnet.SEGMENT_ID}\n'
            'expansion_card:\n'
            '  - slot: 0\n    package: cnet.cpt32card\n'
            f'    network: {{ segment: lan, node: {test_cnet.FOUNDATION_NODE} }}\n', encoding='utf-8')
        shot = run / 'shot.ppm'
        command = [str(self.harness), str(self.image), '42', '--cpu', os.environ.get('FOUNDATION_TEST_CPU', 'cached'),
                   '--frames', str(frames), '--allow-running', '--dump-framebuffer', str(shot),
                   '--type', f'30=browse {args}\\n']
        for spec in mouse:
            command += ['--mouse', spec]
        for spec in keys:
            command += ['--key', spec]
        result = subprocess.run(command, cwd=run, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=900)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        if os.environ.get('BROWSE_DUMP'):
            Path(os.environ['BROWSE_DUMP']).write_bytes(shot.read_bytes())
        return read_ppm(shot)

    @staticmethod
    def pixel(shot, x, y):
        width, _, pixels = shot
        i = (y * width + x) * 3
        return tuple(pixels[i:i + 3])

    @staticmethod
    def count(shot, x0, y0, x1, y1, rgb):
        return sum(1 for y in range(y0, y1) for x in range(x0, x1) if BrowseTests.pixel(shot, x, y) == rgb)

    def test_page_is_drawn(self):
        shot = self.run_browser(f'http://127.0.0.1:{self.web_port}/')
        # the window's client area is at (20, 10) + the title bar: look for white page pixels and dark text
        dark = sum(1 for y in range(0, shot[1]) for x in range(0, shot[0]) if self.pixel(shot, x, y) == (0, 0, 0))
        white = sum(1 for y in range(0, shot[1]) for x in range(0, shot[0]) if self.pixel(shot, x, y) == WHITE)
        self.assertGreater(white, 100000)   # the page area
        self.assertGreater(dark, 1500)      # text, rules, borders

    def dark(self, shot):
        """Dark pixels of the page area (the window's client area is at (20, 30))."""
        return sum(1 for y in range(62, 430) for x in range(22, 608) if self.pixel(shot, x, y) == (0, 0, 0))

    def test_clicking_a_link_loads_the_next_page(self):
        url = f'http://127.0.0.1:{self.web_port}/'
        first = self.run_browser(url)
        # the window's client area is at (20, 30); the link is at (260, 98 + 20)
        second = self.run_browser(url, mouse=['600:pos:262:120', '605:button:0:1', '610:button:0:0'], frames=1100)
        self.assertLess(self.dark(second), self.dark(first) // 2)
        self.assertGreater(self.dark(second), 100)


if __name__ == '__main__':
    unittest.main()
