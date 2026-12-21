"""Tests of the IP gateway (doc/spec_NET_IP.md §6) with a guest made of raw packets.

    python -m unittest discover -s tools/cnet-gateway -v

Everything the gateway connects to is on 127.0.0.1; no network is needed.
"""
import hashlib
import ipaddress
import os
from pathlib import Path
import queue
import random
import socket
import struct
import sys
import threading
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cnet_gateway as gw  # noqa: E402

IP = ipaddress.IPv4Address
GUEST, GATEWAY, REMOTE = IP('10.77.0.9'), IP('10.77.0.1'), IP('198.51.100.7')
NODE = (1, 0x10)


class FakeNode:
    """Takes the place of l3p.Node: what the gateway sends goes to a queue."""
    net, node = 1, gw.GATEWAY_NODE

    def __init__(self):
        self.handlers = {}
        self.sent = queue.Queue()
        self.drop = 0.0
        self.rng = random.Random(1)

    def send_datagram(self, net, node, dsock, ssock, proto, payload):
        assert len(payload) <= 1024 and (dsock, ssock) == (11, 11)
        if self.rng.random() >= self.drop:
            self.sent.put(((net, node), proto, payload))


class LocalGateway(gw.Gateway):
    @staticmethod
    def host_address(address):
        return '127.0.0.1'


def ipv4(src, dst, proto, payload, ident=1, offset=0):
    header = bytearray(struct.pack('>BBHHHBBH', 0x45, 0, 20 + len(payload), ident, offset, 64, proto, 0)
                       + src.packed + dst.packed)
    struct.pack_into('>H', header, 10, gw.checksum(header))
    return bytes(header) + payload


class Case(unittest.TestCase):
    allow, allow_any = (), True

    def setUp(self):
        self.node = FakeNode()
        self.pinged = []
        self.gateway = LocalGateway(self.node, gw.Policy(self.allow, self.allow_any),
                                    resolve=self.resolve, ping=lambda a: self.pinged.append(a) or True)
        self.thread = threading.Thread(target=self.gateway.run)
        self.thread.start()
        self.addCleanup(self.stop)

    def stop(self):
        self.gateway.stop()
        self.thread.join(10)
        self.assertFalse(self.thread.is_alive())

    def resolve(self, name):
        return ['198.51.100.7'] if name.endswith('example.org') else []

    def inject(self, packet, proto=gw.PROTO_IPV4, node=NODE):
        self.node.handlers[11](*node, 11, proto, packet, 1, self.node.node)

    def get(self, proto=None, timeout=5):
        """The next IP packet: (src, dst, payload)."""
        node, kind, body = self.node.sent.get(timeout=timeout)
        self.assertEqual((node, kind), (NODE, gw.PROTO_IPV4))
        self.assertEqual(gw.checksum(body[:20]), 0)
        self.assertEqual(struct.unpack('>H', body[2:4])[0], len(body))
        if proto:
            self.assertEqual(body[9], proto)
        return IP(body[12:16]), IP(body[16:20]), body[20:]

    def silent(self, wait=0.3):
        with self.assertRaises(queue.Empty):
            self.node.sent.get(timeout=wait)

    def udp(self, dst, dport, data, sport=5000, src=GUEST):
        packet = bytearray(struct.pack('>HHHH', sport, dport, 8 + len(data), 0) + data)
        struct.pack_into('>H', packet, 6, gw.checksum(gw.pseudo(src, dst, 17, len(packet)) + packet) or 0xFFFF)
        return bytes(packet)

    def send_udp(self, dst, dport, data, **kw):
        self.inject(ipv4(kw.get('src', GUEST), dst, 17, self.udp(dst, dport, data, **kw)))

    def tcp(self, dport, seq, ack, flags, data=b'', window=65535, sport=4000, options=b''):
        size = (20 + len(options)) << 2
        packet = bytearray(struct.pack('>HHIIBBHHH', sport, dport, seq & 0xFFFFFFFF, ack & 0xFFFFFFFF, size,
                                       flags, window, 0, 0) + options + data)
        struct.pack_into('>H', packet, 16, gw.checksum(gw.pseudo(GUEST, REMOTE, 6, len(packet)) + packet))
        self.inject(ipv4(GUEST, REMOTE, 6, bytes(packet)))

    def get_tcp(self, timeout=5):
        src, dst, p = self.get(6, timeout)
        self.assertEqual(gw.checksum(gw.pseudo(src, dst, 6, len(p)) + p), 0)
        _, _, seq, ack, size, flags, window = struct.unpack('>HHIIBBH', p[:16])
        return seq, ack, flags, window, p[(size >> 4) * 4:]

    def server(self, serve):
        listener = socket.create_server(('127.0.0.1', 0))
        self.addCleanup(listener.close)

        def run():
            try:
                conn, _ = listener.accept()
            except OSError:
                return
            with conn:
                serve(conn)
        thread = threading.Thread(target=run, daemon=True)
        thread.start()
        return listener.getsockname()[1]

    def connect(self, port, seq=1000):
        """Returns (our next sequence number, theirs)."""
        self.tcp(port, seq, 0, gw.SYN, options=struct.pack('>BBH', 2, 4, 984))
        theirs, ack, flags, _, _ = self.get_tcp()
        self.assertEqual((ack, flags), (seq + 1, gw.SYN | gw.ACK))
        theirs = (theirs + 1) & 0xFFFFFFFF
        self.tcp(port, seq + 1, theirs, gw.ACK)
        return seq + 1, theirs


class IpTests(Case):
    def test_arp(self):
        head = struct.pack('>HHBB', 36, 0x0800, 4, 4)
        me = struct.pack('>HH', *NODE) + GUEST.packed
        self.inject(head + b'\0\1' + me + bytes(4) + GATEWAY.packed, gw.PROTO_ARP)
        node, proto, body = self.node.sent.get(timeout=5)
        self.assertEqual((node, proto), (NODE, gw.PROTO_ARP))
        self.assertEqual(body, head + b'\0\2' + struct.pack('>HH', 1, 0xFF05) + GATEWAY.packed + me)
        self.inject(head + b'\0\1' + me + bytes(4) + IP('10.77.0.55').packed, gw.PROTO_ARP)
        self.silent()

    def test_ping(self):
        packet = bytearray(struct.pack('>BBHHH', 8, 0, 0, 7, 1) + b'payload!')
        struct.pack_into('>H', packet, 2, gw.checksum(packet))
        for target in (GATEWAY, REMOTE):
            self.inject(ipv4(GUEST, target, 1, bytes(packet)))
            src, _, reply = self.get(1)
            self.assertEqual((src, reply[0], reply[4:], gw.checksum(reply)), (target, 0, packet[4:], 0))
        self.assertEqual(self.pinged, [REMOTE])

    def test_udp_and_fragments(self):
        echo = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(echo.close)
        echo.bind(('127.0.0.1', 0))
        echo.settimeout(5)
        port = echo.getsockname()[1]
        data = os.urandom(2500)
        whole = self.udp(REMOTE, port, data)
        for at in (1600, 0, 800):  # out of order
            part = whole[at:at + 800] if at < 1600 else whole[at:]
            self.inject(ipv4(GUEST, REMOTE, 17, part, offset=(0 if at == 1600 else 0x2000) | at >> 3))
        got, addr = echo.recvfrom(4096)
        self.assertEqual(got, data)
        echo.sendto(got[::-1], addr)
        parts = [self.get(17) for _ in range(3)]
        reply = b''.join(p[2] for p in parts)
        self.assertEqual((parts[0][0], reply[8:]), (REMOTE, data[::-1]))
        self.assertEqual(gw.checksum(gw.pseudo(REMOTE, GUEST, 17, len(reply)) + reply), 0)

    def test_malformed(self):
        good = ipv4(GUEST, GATEWAY, 1, struct.pack('>BBHHH', 8, 0, 0xF7FF, 0, 0))
        rng = random.Random(2)
        for _ in range(3000):
            bad = bytearray(good + rng.randbytes(rng.randrange(40)))
            for _ in range(rng.randrange(1, 5)):
                bad[rng.randrange(len(bad))] = rng.randrange(256)
            self.gateway._safely(lambda: None)
            self.inject(bytes(bad[:rng.randrange(len(bad) + 1)]), rng.choice((gw.PROTO_IPV4, gw.PROTO_ARP)))
        time.sleep(0.5)
        while not self.node.sent.empty():
            self.node.sent.get()
        self.inject(good)
        self.assertEqual(self.get(1)[2][0], 0)


class TcpTests(Case):
    def transfer(self, drop):
        """200 KiB each way at once, with loss in both directions."""
        up, down = os.urandom(200_000), os.urandom(200_000)
        got_up = bytearray()

        def serve(conn):
            sender = threading.Thread(target=conn.sendall, args=(down,))
            sender.start()
            while more := conn.recv(65536):
                got_up.extend(more)
            sender.join()
        port = self.server(serve)
        seq, rcv = self.connect(port)
        self.node.drop = drop
        rng = random.Random(3)
        base, una, nxt, got, theirs_closed = seq, 0, 0, bytearray(), False
        progress, deadline = time.monotonic(), time.monotonic() + 90
        total = len(up) + 1  # and FIN
        while una < total or not theirs_closed:
            self.assertLess(time.monotonic(), deadline, (una, len(got)))
            if time.monotonic() - progress > 0.3:
                nxt, progress = una, time.monotonic()
            while nxt < total and nxt - una < 8000:
                part = up[nxt:nxt + 984]
                fin = nxt + len(part) == len(up)
                if rng.random() >= drop:
                    self.tcp(port, base + nxt, rcv, gw.ACK | (gw.FIN if fin else 0), part)
                nxt += len(part) + fin
            try:
                s, ack, flags, _, data = self.get_tcp(0.1)
            except queue.Empty:
                continue
            self.assertFalse(flags & gw.RST)
            moved = gw.after(ack, (base + una) & 0xFFFFFFFF)
            if moved > 0:
                una, progress = una + moved, time.monotonic()
                nxt = max(nxt, una)
            if data or flags & gw.FIN:
                if s == rcv and not theirs_closed:
                    got += data
                    theirs_closed = bool(flags & gw.FIN)
                    rcv = (rcv + len(data) + theirs_closed) & 0xFFFFFFFF
                if rng.random() >= drop:
                    self.tcp(port, base + nxt, rcv, gw.ACK)
        self.assertEqual(hashlib.sha256(got).digest(), hashlib.sha256(down).digest())
        self.assertEqual(hashlib.sha256(got_up).digest(), hashlib.sha256(up).digest())
        self.node.drop = 0
        deadline = time.monotonic() + 15
        while self.gateway.tcp and time.monotonic() < deadline:
            self.tcp(port, base + total, rcv, gw.ACK)
            time.sleep(0.2)
        self.assertEqual(self.gateway.tcp, {})

    def test_transfer(self):
        self.transfer(0)

    def test_transfer_with_loss(self):
        self.transfer(0.05)

    def test_closed_window(self):
        port = self.server(lambda conn: (conn.sendall(b'x' * 100), conn.recv(10)))
        self.tcp(port, 1000, 0, gw.SYN, window=0)
        theirs = self.get_tcp()[0] + 1
        self.tcp(port, 1001, theirs, gw.ACK, window=0)
        _, _, _, _, data = self.get_tcp()  # a probe
        self.assertEqual(data, b'x')
        self.tcp(port, 1001, theirs, gw.ACK, window=0)
        self.tcp(port, 1001, theirs, gw.ACK, window=5000)
        got = b''
        while len(got) < 100:
            seq, _, _, _, data = self.get_tcp()
            if gw.after(seq, theirs & 0xFFFFFFFF) == len(got):
                got += data
                self.tcp(port, 1001, theirs + len(got), gw.ACK, window=5000)
        self.assertEqual(got, b'x' * 100)

    def test_refused_and_unknown(self):
        with socket.create_server(('127.0.0.1', 0)) as s:
            port = s.getsockname()[1]
        self.tcp(port, 1000, 0, gw.SYN)
        _, ack, flags, _, _ = self.get_tcp(10)
        self.assertEqual((ack, flags), (1001, gw.RST | gw.ACK))
        self.tcp(80, 1000, 777, gw.ACK)
        self.assertEqual(self.get_tcp()[:3], (777, 0, gw.RST))

    def test_guest_reset(self):
        closed = threading.Event()

        def serve(conn):
            try:
                conn.recv(1)
            except OSError:
                pass
            closed.set()
        port = self.server(serve)
        seq, theirs = self.connect(port)
        self.tcp(port, seq, theirs, gw.RST)
        self.assertTrue(closed.wait(5))


class ServiceTests(Case):
    allow, allow_any = ('*.example.org:80', '203.0.113.0/24'), False

    def query(self, name, kind=1):
        body = struct.pack('>HHHHHH', 0x1234, 0x0100, 1, 0, 0, 0)
        body += b''.join(bytes([len(p)]) + p.encode() for p in name.split('.')) + struct.pack('>BHH', 0, kind, 1)
        self.send_udp(GATEWAY, 53, body)
        reply = self.get(17)[2][8:]
        self.assertEqual(reply[:2], b'\x12\x34')
        return reply[3] & 15, struct.unpack('>H', reply[6:8])[0], reply

    def test_dns_and_policy(self):
        self.tcp(80, 1, 0, gw.SYN)  # not resolved yet
        self.assertTrue(self.get_tcp()[2] & gw.RST)
        code, count, reply = self.query('www.example.org')
        self.assertEqual((code, count, reply[-4:]), (0, 1, REMOTE.packed))
        self.assertEqual(self.query('www.example.org', 28)[:2], (0, 0))
        self.assertEqual(self.query('www.example.com')[:2], (5, 0))
        self.tcp(81, 1, 0, gw.SYN)  # the name is good for port 80 only
        self.assertTrue(self.get_tcp()[2] & gw.RST)
        self.send_udp(REMOTE, 9, b'x')
        self.assertEqual(self.get(1)[2][:2], b'\x03\x0d')
        policy = self.gateway.policy
        self.assertTrue(policy.address(REMOTE, 80))
        self.assertTrue(policy.address(IP('203.0.113.5'), 1))
        for address in ('127.0.0.1', '0.0.0.0', '224.0.0.1', '255.255.255.255'):
            self.assertFalse(gw.Policy(allow_any=True).address(IP(address), 80), address)

    def dhcp(self, kind, options=(), node=NODE, client=bytes(4)):
        packet = bytearray(240)
        packet[:8] = b'\1\x24\4\0abcd'
        packet[12:16] = client
        packet[236:240] = gw.Dhcp.MAGIC
        packet += bytes([53, 1, kind])
        for code, value in options:
            packet += bytes([code, len(value)]) + value
        packet += b'\xff'
        zero, everyone = IP(0), IP('255.255.255.255')
        self.inject(ipv4(zero, everyone, 17, self.udp(everyone, 67, bytes(packet), sport=68, src=zero)), node=node)
        to, _, body = self.node.sent.get(timeout=5)
        self.assertEqual(to, node)
        reply = body[28:]
        self.assertEqual((reply[0], reply[4:8]), (2, b'abcd'))
        return IP(reply[16:20]), gw.Dhcp.options(reply)

    def test_dhcp(self):
        address, options = self.dhcp(1)
        self.assertEqual((options[53], options[3], options[6], options[1]),
                         (b'\2', GATEWAY.packed, GATEWAY.packed, b'\xff\xff\xff\0'))
        wanted = [(50, address.packed), (54, GATEWAY.packed)]
        self.assertEqual(self.dhcp(3, wanted)[1][53], b'\5')
        other = (1, 0x11)
        self.assertEqual(self.dhcp(3, wanted, node=other)[1][53], b'\6')
        self.assertNotEqual(self.dhcp(1, node=other)[0], address)
        self.assertEqual(self.dhcp(1)[0], address)


if __name__ == '__main__':
    unittest.main()
