"""SLINK and IP over CNET of SRC32 Linux (doc/spec_SLINK.md, doc/spec_NET_IP.md).

One machine has its UART on slinkd (tools/slink) and so its network over SLINK;
another has the CNET expansion card. Both are on one UDP segment and talk IP to
each other. A Python peer checks the frames independently.

    python -m unittest discover -s tools/linux -p test_net.py -v

Needs SRC32_LINUX_NET_IMAGE (a kernel Image whose initramfs came from
tools/linux/musl/make-rootfs.sh, without SELFTEST), src32_testbench, the CNET
card (cargo build --manifest-path examples/wasm-cnet/Cargo.toml --release
--target wasm32-unknown-unknown) and localhost TCP/UDP; skips otherwise.
Skipped is not passed.
"""
import hashlib
import os
import http.server
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zipfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
for extra in (HERE, ROOT / "tools/slink", ROOT / "tools/l3p", ROOT / "tools/cnet-gateway",
              ROOT / "foundation/tests/shell", ROOT / "foundation/tests/cnet"):
    sys.path.insert(0, str(extra))
import cnet_gateway  # noqa: E402
import l3p  # noqa: E402
import run  # noqa: E402
import slinkd  # noqa: E402
import slinkinput  # noqa: E402
import test_cnet  # noqa: E402

IMAGE = os.environ.get("SRC32_LINUX_NET_IMAGE")
BENCH = pathlib.Path(run.testbench())
CARD = test_cnet.CARD_WASM
CPU = os.environ.get("LINUX_TEST_CPU", "pipeline")
WAIT = 90.0
PROMPT = b"# "


class LocalGateway(cnet_gateway.Gateway):
    """Every destination is this computer, so no network is needed."""
    @staticmethod
    def host_address(address):
        return "127.0.0.1"


class Stream:
    """Collects what a socket receives."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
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
                return
            if not more:
                return
            with self.changed:
                self.data += more
                self.changed.notify_all()

    def expect(self, pattern, timeout=WAIT):
        """Waits for the regular expression after the previous match."""
        deadline = time.monotonic() + timeout
        with self.changed:
            while True:
                found = re.search(pattern, bytes(self.data[self.seen:]))
                if found:
                    self.seen += found.end()
                    return found
                if time.monotonic() >= deadline:
                    raise AssertionError(f"no {pattern!r} in {bytes(self.data[-3000:])!r}")
                self.changed.wait(0.1)

    def send(self, data):
        self.sock.sendall(data)

    def command(self, line, timeout=WAIT):
        """Runs a shell command; returns its output and status. The echo of
        the line has no marks, because the shell computes them."""
        self.send(b"echo S$((40+1))S; " + line.encode() + b"; echo E$((40+2))D$?\r")
        found = self.expect(rb"(?s)S41S\r*\n(.*?)E42D(\d+)", timeout)
        return found.group(1).decode("utf-8", "replace").replace("\r", ""), int(found.group(2))

    def close(self):
        self.sock.close()


class Machine:
    """A testbench with its UART on TCP, running at real time."""

    def __init__(self, config=""):
        self.temp = tempfile.TemporaryDirectory(prefix="linux-net-", ignore_cleanup_errors=True)
        self.dir = pathlib.Path(self.temp.name)
        run.write_config(self.dir, 64)
        with open(self.dir / "config.yaml", "a", encoding="utf-8") as f:
            f.write(config)
        if config:
            with zipfile.ZipFile(self.dir / "cnet.cpt32card", "w") as package:
                package.writestr("manifest.yaml", "abi_version: 1\nmodule: card.wasm\ncapabilities: [network, gui]\n")
                package.writestr("card.wasm", CARD.read_bytes())
        command = [str(BENCH), str(pathlib.Path(IMAGE).resolve()), "--cpu", CPU, "--frames", str((1 << 32) - 1),
                   "--skip-render-checks", "--uart-tcp", "127.0.0.1:0"]
        self.process = subprocess.Popen(command, cwd=self.dir, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                        text=True, encoding="utf-8", errors="replace")
        lines = []
        for line in self.process.stderr:
            lines.append(line)
            found = re.search(r"UART TCP listening on \S+:(\d+)", line)
            if found:
                self.port = int(found.group(1))
                break
        else:
            raise AssertionError("the testbench did not listen: " + "".join(lines))
        threading.Thread(target=lambda: lines.extend(self.process.stderr), daemon=True).start()

    def close(self):
        self.process.kill()
        self.process.wait(timeout=30)
        self.temp.cleanup()


@unittest.skipUnless(IMAGE and pathlib.Path(IMAGE).exists() and BENCH.exists() and CARD.exists(),
                     "set SRC32_LINUX_NET_IMAGE, build src32_testbench and the CNET card")
class NetTests(unittest.TestCase):
    def slink_machine(self, *options):
        """A machine behind slinkd; returns (daemon, terminal)."""
        machine = Machine()
        self.addCleanup(machine.close)
        self.token = machine.dir / "token"
        daemon, term = self.connect(machine.port, *options)
        term.expect(PROMPT)
        return daemon, term

    def connect(self, port, *options):
        args = slinkd.parser().parse_args(
            ["--port", f"tcp:127.0.0.1:{port}", "--term", "0", "--aux", "0", "--api", "0", "--input", "0",
             "--token-file", str(self.token), *options])
        daemon = slinkd.Daemon(args)
        term = Stream(daemon.term.port)
        thread = threading.Thread(target=daemon.run, daemon=True)
        thread.start()

        def stop():
            daemon.stop.set()
            thread.join(timeout=10)
            term.close()
        daemon.machine_port, daemon.halt = port, stop
        self.addCleanup(stop)
        return daemon, term

    def slink_net(self, port, peer):
        daemon, term = self.slink_machine(
            "--bind", f"127.0.0.1:{port}", "--peer", f"127.0.0.1:{peer}",
            "--segment-id", str(test_cnet.SEGMENT_ID), "--net", "1", "--node", "10")
        self.wait_slink(daemon)
        self.assertEqual(term.command("ifconfig cnet0 10.0.0.1 netmask 255.255.255.0 up")[1], 0)
        self.wait_carrier(term)
        return daemon, term

    def card_net(self, port, peer):
        machine = Machine(
            "network_segment:\n"
            f"  - name: lan\n    network: 1\n    udp:\n      bind: \"127.0.0.1:{port}\"\n"
            f"      peers: [\"127.0.0.1:{peer}\"]\n      segment_id: {test_cnet.SEGMENT_ID}\n"
            "expansion_card:\n  - slot: 3\n    package: cnet.cpt32card\n    network: { segment: lan }\n")
        self.addCleanup(machine.close)
        term = Stream(machine.port)
        self.addCleanup(term.close)
        term.expect(PROMPT)
        self.assertIn("expansion card", term.command("dmesg | grep cnet0")[0])
        self.assertEqual(term.command("ifconfig cnet0 10.0.0.2 netmask 255.255.255.0 up")[1], 0)
        self.wait_carrier(term)
        return term

    def wait_slink(self, daemon):
        deadline = time.monotonic() + WAIT
        while daemon.session.mode != "slink":
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)

    def wait_carrier(self, term):
        out, _ = term.command("n=0; while [ $n -lt 50 ] && [ \"$(cat /sys/class/net/cnet0/carrier)\" != 1 ]; "
                              "do usleep 100000; n=$((n+1)); done; cat /sys/class/net/cnet0/carrier")
        self.assertEqual(out.split()[-1], "1", out)

    def test_ip_between_slink_and_card(self):
        a, b = test_cnet.free_udp_port(), test_cnet.free_udp_port()
        daemon, one = self.slink_net(a, b)
        two = self.card_net(b, a)
        for term, other in ((one, "10.0.0.2"), (two, "10.0.0.1")):
            out, code = term.command(f"ping -c 3 {other}")
            self.assertEqual(code, 0, out)
            self.assertIn(" 0% packet loss", out)
        # The largest packet, and one that IP has to fragment.
        for size in (996, 3000):
            out, code = two.command(f"ping -c 2 -s {size} 10.0.0.1")
            self.assertEqual(code, 0, out)

        # A file in each direction over TCP
        for server, client, address in ((one, two, "10.0.0.1"), (two, one, "10.0.0.2")):
            server.command("mkdir -p /tmp/www; dd if=/dev/urandom of=/tmp/www/blob bs=1024 count=300 2>/dev/null")
            server.command("httpd -p 80 -h /tmp/www")
            want = server.command("md5sum < /tmp/www/blob")[0].split()[0]
            started = time.monotonic()
            out, code = client.command(f"wget -q -O /tmp/got http://{address}/blob && md5sum < /tmp/got")
            self.assertEqual(code, 0, out)
            self.assertEqual(out.split()[0], want)
            print(f"\n    300 KiB from {address}: {300 / (time.monotonic() - started):.0f} KiB/s", end="")
        # The terminal still works beside it, and a down link comes back.
        self.assertEqual(daemon.session.mode, "slink")
        for term, other in ((one, "10.0.0.2"), (two, "10.0.0.1")):
            term.command("ifconfig cnet0 down; ifconfig cnet0 up")
            self.wait_carrier(term)
            out, code = term.command(f"ping -c 2 {other}")
            self.assertEqual(code, 0, out)

    def gateway(self, port, guest, web):
        """A gateway that knows web.example.test, of which only port ``web`` is allowed."""
        segment = l3p.Segment(("127.0.0.1", port), segment_id=test_cnet.SEGMENT_ID, peers=[("127.0.0.1", guest)])
        gateway = LocalGateway(
            l3p.Node(segment, 1, cnet_gateway.GATEWAY_NODE), cnet_gateway.Policy([f"*.example.test:{web}"]),
            resolve=lambda name: ["198.51.100.7"], ping=lambda address: True)
        thread = threading.Thread(target=gateway.run)
        segment.start()
        thread.start()

        def stop():
            gateway.stop()
            thread.join(timeout=10)
            segment.close()
        self.addCleanup(stop)

    def check_gateway(self, term, web, blob, received):
        """The guest term, configured by DHCP, uses the host's services."""
        out, code = term.command("ifconfig cnet0 up; udhcpc -i cnet0 -n -q -t 10")
        self.assertEqual(code, 0, out)
        self.assertIn("gateway 10.77.0.1", out)
        out, code = term.command("ping -c 2 10.77.0.1 && ping -c 2 web.example.test")
        self.assertEqual(code, 0, out)
        url = f"http://web.example.test:{web}/blob"
        started = time.monotonic()
        out, code = term.command(f"wget -q -O /tmp/got {url} && md5sum < /tmp/got")
        self.assertEqual(code, 0, out)
        self.assertEqual(out.split()[0], hashlib.md5(blob).hexdigest())
        print(f"\n    {len(blob) // 1024} KiB from the gateway: "
              f"{len(blob) / 1024 / (time.monotonic() - started):.0f} KiB/s", end="")
        # The other way: what it got, as the body of a POST
        out, code = term.command(f"wget -q -O /dev/null --post-file /tmp/got {url}")
        self.assertEqual(code, 0, out)
        self.assertEqual(received[-1], blob)
        out, code = term.command(f"wget -T 10 -O /dev/null http://web.example.test:{web + 1}/")
        self.assertNotEqual(code, 0)
        self.assertIn("refused", out)
        self.assertNotEqual(term.command("wget -T 10 -O /dev/null http://other.example/")[1], 0)

    def web_server(self):
        # Text, because wget --post-file sends the file as a string.
        blob, received = b"".join(b"line %07d of it\n" % n for n in range(14000)), []

        class Handler(http.server.BaseHTTPRequestHandler):
            def answer(self, body):
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                self.answer(blob)

            def do_POST(self):
                received.append(self.rfile.read(int(self.headers["Content-Length"])))
                self.answer(b"ok")

            def log_message(self, *args):
                pass
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server.server_port, blob, received

    def test_gateway_over_slink(self):
        a, b = test_cnet.free_udp_port(), test_cnet.free_udp_port()
        web, blob, received = self.web_server()
        self.gateway(b, a, web)
        _, term = self.slink_net(a, b)
        self.check_gateway(term, web, blob, received)

    def test_gateway_with_card(self):
        a, b = test_cnet.free_udp_port(), test_cnet.free_udp_port()
        web, blob, received = self.web_server()
        self.gateway(b, a, web)
        self.check_gateway(self.card_net(a, b), web, blob, received)

    def test_wire_format(self):
        """ARP, ICMP and the CNET echo against frames built here."""
        peer = test_cnet.Peer()
        self.addCleanup(peer.close)
        peer.target = test_cnet.free_udp_port()
        peer.thread.start()
        _, term = self.slink_net(peer.target, peer.port)

        def exchange(socket_, proto, payload, dst=0x10):
            before = len(peer.received)
            data = test_cnet.datagram(dst, socket_, socket_, proto, payload)
            peer.send_frame(test_cnet.link_frame(dst, test_cnet.PEER_NODE, 1, data))
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                for got in peer.received[before:]:
                    if got[0:2] == (1, 0x10) and got[4] == proto:
                        return got
                time.sleep(0.02)
            self.fail(f"no answer: {peer.received[before:]}")

        me = struct.pack(">HH4B", 1, test_cnet.PEER_NODE, 10, 0, 0, 32)
        ask = struct.pack(">HHBBH", 36, 0x0800, 4, 4, 1) + me + bytes(4) + bytes([10, 0, 0, 1])
        got = exchange(11, 0x42, ask, dst=0xFFFF)
        self.assertEqual((got[2], got[3]), (11, 11))
        self.assertEqual(got[5], struct.pack(">HHBBHHH4B", 36, 0x0800, 4, 4, 2, 1, 0x10, 10, 0, 0, 1) + me)

        def checksum(data):
            total = sum(struct.unpack(f">{len(data) // 2}H", data))
            while total >> 16:
                total = (total & 0xFFFF) + (total >> 16)
            return total ^ 0xFFFF

        icmp = bytearray(struct.pack(">BBHHH", 8, 0, 0, 0x1234, 1) + b"0123456789abcdef")
        struct.pack_into(">H", icmp, 2, checksum(icmp))
        ip = bytearray(struct.pack(">BBHHHBBH4B4B", 0x45, 0, 20 + len(icmp), 1, 0, 64, 1, 0, 10, 0, 0, 32, 10, 0, 0, 1))
        struct.pack_into(">H", ip, 10, checksum(ip))
        got = exchange(11, 0x41, bytes(ip + icmp))[5]
        self.assertEqual((got[0], got[9], got[12:20], got[20]), (0x45, 1, bytes([10, 0, 0, 1, 10, 0, 0, 32]), 0))
        self.assertEqual(got[24:], bytes(icmp[4:]))

        before = len(peer.received)
        data = test_cnet.datagram(0x10, 4, 200, 2, b"\x01ping")
        peer.send_frame(test_cnet.link_frame(0x10, test_cnet.PEER_NODE, 1, data))
        time.sleep(1)
        self.assertIn((1, 0x10, 4, 200, 2, b"\x02ping"), peer.received[before:])
        # A damaged datagram is counted and has no effect.
        broken = bytearray(data)
        broken[-1] ^= 1
        before = len(peer.received)
        peer.send_frame(test_cnet.link_frame(0x10, test_cnet.PEER_NODE, 1, bytes(broken)))
        time.sleep(0.5)
        self.assertEqual(peer.received[before:], [])
        self.assertEqual(term.command("cat /sys/class/net/cnet0/statistics/rx_errors")[0].split(), ["1"])
        self.assertEqual(peer.bad, [])

    def test_channels(self):
        daemon, term = self.slink_machine()
        self.assertEqual(daemon.session.mode, "legacy")
        self.assertEqual(term.command("echo a$((1+1))b")[0].split(), ["a2b"])

        # An AUX client makes slinkd switch.
        aux = Stream(daemon.aux.port)
        self.addCleanup(aux.close)
        self.wait_slink(daemon)
        self.assertEqual(term.command("echo a$((1+2))b")[0].split(), ["a3b"])
        term.command("echo out-over-aux > /dev/ttySLINK0")
        aux.expect(b"out-over-aux")
        term.send(b"head -n 1 /dev/ttySLINK0\r")
        time.sleep(1)
        aux.send(b"in-over-aux\n")
        term.expect(rb"\nin-over-aux")

        # The clock came with the connection.
        now = int(term.command("date +%s")[0].split()[-1])
        self.assertLess(abs(now - time.time()), 60)
        self.assertLess(abs(int(term.command("cat /sys/class/rtc/rtc0/since_epoch")[0].split()[-1]) - time.time()), 60)

        # Much output and much input, which has flow control now
        out, _ = term.command("seq 1 20000", timeout=180)
        self.assertEqual(out.split(), [str(n) for n in range(1, 20001)])
        term.send(b"cat > /tmp/in\r")
        time.sleep(0.5)
        lines = b"".join(b"line %05d of the pasted text\r" % n for n in range(3000))
        term.send(lines + b"\x04")
        out, _ = term.command("md5sum < /tmp/in", timeout=180)
        self.assertEqual(out.split()[-2], hashlib.md5(lines.replace(b"\r", b"\n")).hexdigest())

        # The kernel log is a channel of its own.
        term.send(b"echo from-$((3+4))-kmsg > /dev/kmsg\r")
        term.expect(rb"\[log\] [^\n]*from-7-kmsg")

        # A key that stays down is released when the client goes away.
        # struct input_event is 16 bytes: time (8), type, code, value.
        find = "for d in /sys/class/input/event*; do grep -q keyboard $d/device/name && echo /dev/input/${d##*/}; done"
        device = term.command(find)[0].split()[-1]
        term.command(f"cat {device} > /tmp/events & sleep 1")
        host = slinkinput.InputClient(daemon.input.port, token_file=self.token)
        host.send(slinkinput.key(4, True))  # A
        time.sleep(0.5)
        host.close()
        time.sleep(0.5)
        out, _ = term.command("kill $!; hexdump -v -e '16/1 \"%02x\" \"\\n\"' /tmp/events | cut -c17-")
        keys = [line for line in out.split() if line.startswith("0001001e")]
        self.assertEqual((keys[0][-1], keys[-1][-1]), ("1", "0"), out)

        # The host says goodbye: a plain serial line, and then SLINK again.
        daemon.halt()
        raw = Stream(daemon.machine_port)
        self.addCleanup(raw.close)
        self.assertEqual(raw.command("echo a$((2+2))b")[0].split(), ["a4b"])
        raw.close()
        daemon, term = self.connect(daemon.machine_port, "--slink")
        self.wait_slink(daemon)
        self.assertEqual(term.command("echo a$((2+3))b")[0].split(), ["a5b"])


if __name__ == "__main__":
    unittest.main()
