#!/usr/bin/env python3
"""An IPv4 gateway for machines on a CNET segment (doc/spec_NET_IP.md §6).

The program is one CNET node (default .FF05) that speaks IP over CNET. It ends
the guests' TCP connections and UDP flows itself and opens ordinary sockets on
the host for them, so it needs no administrator rights and no virtual network
adapter. It also hands out addresses (DHCP) and answers DNS queries with the
host's resolver.

    python tools/cnet-gateway/cnet_gateway.py --bind 127.0.0.1:32041 \\
        --peer 127.0.0.1:32032 --net 1 --allow '*.example.org'

Nothing is reachable until --allow (or --allow-any) says so. In the guest:

    udhcpc -i cnet0

--share NAME=PATH shares a directory of this computer over 9P (hostshare.py).
In the guest:

    mount -t 9p -o trans=tcp,version=9p2000.L,aname=NAME 10.77.0.1 /mnt

One thread (Gateway.run) owns all state. Frames, resolver answers and pings
come from other threads through a queue.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import errno
import fnmatch
import ipaddress
import os
from pathlib import Path
import queue
import random
import selectors
import socket
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'l3p'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import hostshare  # noqa: E402
import l3p  # noqa: E402

GATEWAY_NODE = 0xFF05
IP_SOCKET = 11
PROTO_IPV4, PROTO_ARP = 0x41, 0x42
ARP_HARDWARE = 36
IP_MTU = l3p.MTU

ICMP, TCP, UDP = 1, 6, 17
FIN, SYN, RST, PSH, ACK = 1, 2, 4, 8, 16

MSS = IP_MTU - 40
BUFFER = 65535              # per direction; without window scaling
WINDOW_START, WINDOW_MAX = 4 * MSS, 16 * MSS  # the card queues few datagrams
RTO_FIRST, RTO_MAX, RETRIES = 0.5, 8.0, 10
CONNECT_TIMEOUT = 30.0
KEEPALIVE, KEEPALIVE_PROBES = 60.0, 5
LINGER = 3.0                # to answer a repeated FIN
UDP_IDLE = 120.0
FRAGMENT_TIMEOUT = 15.0
LEASE = 3600
DNS_TTL = 60
NAME_LIFETIME = 3600.0      # how long an address stays known by its name
CONNECTING = {0, errno.EINPROGRESS, errno.EWOULDBLOCK, getattr(errno, 'WSAEWOULDBLOCK', 0)}

log = l3p.log


def checksum(data):
    if len(data) & 1:
        data = bytes(data) + b'\0'
    total = sum(struct.unpack(f'>{len(data) // 2}H', data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total ^ 0xFFFF


def pseudo(src, dst, proto, length):
    return src.packed + dst.packed + struct.pack('>BBH', 0, proto, length)


def after(a, b):
    """a - b in sequence space, signed."""
    return ((a - b + 0x80000000) & 0xFFFFFFFF) - 0x80000000


class Policy:
    """What the guests may reach. A pattern is HOST, HOST:PORT, ADDRESS or
    NETWORK/BITS, each with an optional :PORT; HOST may have wildcards.

    Packets carry only addresses, so a host pattern works through the DNS
    relay: it resolves only permitted names and remembers their addresses."""

    def __init__(self, patterns=(), allow_any=False):
        self.allow_any = allow_any
        self.networks = []  # (network, port or None)
        self.names = []     # (pattern, port or None)
        self.known = {}     # address -> {name: expiry}
        for text in patterns:
            host, sep, port = text.rpartition(':')
            if not sep:
                host, port = text, None
            else:
                port = int(port)
                if not 0 < port < 65536:
                    raise ValueError(f'{text}: bad port')
            if not host:
                raise ValueError(f'{text}: no host')
            try:
                self.networks.append((ipaddress.IPv4Network(host, strict=False), port))
            except ValueError:
                self.names.append((host.lower().rstrip('.'), port))

    def name(self, name):
        name = name.lower()
        return self.allow_any or any(fnmatch.fnmatchcase(name, p) for p, _ in self.names)

    def learn(self, name, addresses):
        now = time.monotonic()
        for address in addresses:
            self.known.setdefault(address, {})[name.lower()] = now + NAME_LIFETIME

    def expire(self, now):
        for address in list(self.known):
            names = {n: t for n, t in self.known[address].items() if t > now}
            if names:
                self.known[address] = names
            else:
                del self.known[address]

    def address(self, address, port=None):
        """port None: a ping, which any pattern for the host permits."""
        if address.is_loopback or address.is_multicast or address.is_unspecified or address.is_reserved:
            return False
        if self.allow_any:
            return True

        def fits(wanted):
            return wanted is None or port is None or wanted == port

        if any(address in network and fits(p) for network, p in self.networks):
            return True
        now = time.monotonic()
        return any(expiry > now and fnmatch.fnmatchcase(name, pattern) and fits(p)
                   for name, expiry in self.known.get(address, {}).items() for pattern, p in self.names)


class TcpFlow:
    """One guest connection, ended here, and the host socket for it.

    guest -> to_host -> socket;  socket -> out -> guest. ``out`` starts at the
    sequence number ``una``; what lies between una and nxt is in flight."""

    def __init__(self, gateway, key, seq, window, mss, sock=None):
        self.gateway = gateway
        self.key = key  # (guest address, port, remote address, port)
        self.mss = min(mss, MSS)
        self.rcv = (seq + 1) & 0xFFFFFFFF
        self.una = self.nxt = random.getrandbits(32)
        self.peer_window = window
        self.cwnd = WINDOW_START
        self.to_host = bytearray()
        self.out = bytearray()
        self.state = 'connecting'  # then 'syn', 'open', 'done'
        self.guest_fin = self.host_shut = self.host_eof = False
        self.fin_sent = False
        self.dup = self.retries = self.probes = 0
        self.rto = RTO_FIRST
        self.timer = None
        self.advertised = 0
        self.heard = self.since = time.monotonic()
        self.sock = sock or socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setblocking(False)
        self.interest = 0
        if not sock:
            error = self.sock.connect_ex((gateway.host_address(key[2]), key[3]))
            if error not in CONNECTING:
                self.reset()
                return
        self.watch()

    # -- the host's side --

    def watch(self):
        """Selects on the socket for what can make progress."""
        want = 0
        if self.state == 'connecting' or self.to_host:
            want |= selectors.EVENT_WRITE
        if self.state in ('syn', 'open') and not self.host_eof and len(self.out) < BUFFER:
            want |= selectors.EVENT_READ
        if self.state == 'done':
            want = 0
        self.interest = self.gateway.select(self.sock, self.interest, want, self.on_socket)

    def on_socket(self, events):
        try:
            if self.state == 'connecting':
                # Windows reports a failed connect as an exceptional event,
                # which selectors delivers as writable.
                error = self.sock.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR)
                if error:
                    raise OSError(error, 'connect')
                if self.sock.family == socket.AF_INET:
                    self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.state = 'syn'
                self.send_syn()
                self.arm()
            else:
                if events & selectors.EVENT_WRITE and self.to_host:
                    sent = self.sock.send(self.to_host[:32768])
                    del self.to_host[:sent]
                    # Tell the guest when a closed window has opened well.
                    if self.window() - self.advertised >= BUFFER // 2 or not self.advertised:
                        self.segment(ACK)
                if events & selectors.EVENT_READ and not self.host_eof:
                    data = self.sock.recv(min(16384, BUFFER - len(self.out)) or 1)
                    self.out += data
                    self.host_eof = not data
                self.push()
            self.shut()
            if self.ended():
                return
        except BlockingIOError:
            pass
        except OSError as error:
            if self.state == 'connecting':
                log(f'tcp {self.key[2]}:{self.key[3]}: {error.strerror or error}')
            self.reset()
            return
        self.watch()

    def shut(self):
        """Passes on the guest's FIN once its data is out."""
        if self.guest_fin and not self.to_host and not self.host_shut and self.state != 'connecting':
            self.host_shut = True
            self.sock.shutdown(socket.SHUT_WR)

    # -- the guest's side --

    def window(self):
        return BUFFER - len(self.to_host)

    def segment(self, flags, seq=None, data=b'', options=b''):
        self.advertised = self.window()
        self.gateway.send_tcp(self.key, self.nxt if seq is None else seq, self.rcv, flags,
                              self.advertised, data, options)

    def send_syn(self):
        self.segment(SYN | ACK, seq=self.una, options=struct.pack('>BBH', 2, 4, MSS))
        self.nxt = (self.una + 1) & 0xFFFFFFFF

    def arm(self):
        self.timer = time.monotonic() + self.rto

    def in_flight(self):
        return after(self.nxt, self.una)

    def push(self, probe=False):
        """Sends what the windows allow; ``probe`` one byte beyond them."""
        if self.state != 'open' or self.fin_sent:
            return
        limit = min(self.peer_window, int(self.cwnd))
        if probe:
            limit = max(limit, 1)
        while True:
            at = self.in_flight()
            size = min(self.mss, len(self.out) - at, limit - at)
            if size <= 0:
                break
            last = at + size == len(self.out)
            fin = FIN if last and self.host_eof else 0
            self.segment(ACK | (PSH if last else 0) | fin, data=bytes(self.out[at:at + size]))
            self.nxt = (self.nxt + size + bool(fin)) & 0xFFFFFFFF
            self.fin_sent = bool(fin)
        if self.host_eof and not self.fin_sent and self.in_flight() == len(self.out):
            self.segment(ACK | FIN)
            self.nxt = (self.nxt + 1) & 0xFFFFFFFF
            self.fin_sent = True
        if self.timer is None and (self.in_flight() or self.out):
            self.arm()

    def rewind(self):
        """Goes back to the first unacknowledged byte."""
        self.nxt = self.una
        self.fin_sent = False

    def receive(self, seq, ack, flags, window, data):
        self.heard = time.monotonic()
        self.probes = 0
        if flags & RST:
            if 0 <= after(seq, self.rcv) <= BUFFER:
                self.finish()
            return
        if flags & SYN:  # a repeated one
            if self.state == 'syn':
                self.send_syn()
            return
        if not flags & ACK or self.state == 'connecting':
            return
        if self.state == 'syn':
            if ack != self.nxt:
                return
            self.una = ack
            self.state = 'open'
            self.retries, self.rto, self.timer = 0, RTO_FIRST, None
        self.acknowledged(ack, window, bool(data) or bool(flags & FIN))
        if self.state == 'done':  # lingering: the guest missed our ACK
            if data or flags & FIN:
                self.segment(ACK)
            return

        skip = after(self.rcv, seq)
        reply = bool(data) or bool(flags & FIN) or after(seq, self.rcv) < 0
        if 0 <= skip <= len(data):
            fresh = data[skip:]
            take = b'' if self.guest_fin else fresh[:self.window()]
            self.to_host += take
            self.rcv = (self.rcv + len(take)) & 0xFFFFFFFF
            if flags & FIN and len(take) == len(fresh) and not self.guest_fin:
                self.guest_fin = True
                self.rcv = (self.rcv + 1) & 0xFFFFFFFF
        if reply:
            self.segment(ACK)
        self.push()
        try:
            self.shut()
        except OSError:
            self.reset()
            return
        if not self.ended():
            self.watch()

    def ended(self):
        """Finishes when both directions are closed and acknowledged."""
        if self.host_shut and self.fin_sent and self.una == self.nxt:
            self.finish(linger=True)
            return True
        return False

    def acknowledged(self, ack, window, has_data):
        count = after(ack, self.una)
        # After a rewind, ACKs for what was sent before it are still good.
        if count < 0 or count > len(self.out) + (1 if self.host_eof else 0):
            return
        opened = window > self.peer_window
        same_window = window == self.peer_window
        self.peer_window = window
        if count:
            fin = count > len(self.out)
            del self.out[:min(count, len(self.out))]
            self.una = ack
            if after(self.nxt, ack) < 0:
                self.nxt = ack
            if fin:
                self.fin_sent = True
            self.cwnd = min(self.cwnd + count, WINDOW_MAX)
            self.dup = self.retries = 0
            self.rto = RTO_FIRST
            self.timer = None
            if self.in_flight():
                self.arm()
        elif self.in_flight() and not has_data and same_window:
            self.dup += 1
            if not window:
                self.retries = 0  # alive, only full
            if self.dup == 3:
                self.cwnd = max(self.cwnd / 2, 2 * MSS)
                self.rewind()
                self.push()
        elif opened:
            self.retries, self.rto = 0, RTO_FIRST

    def tick(self, now):
        if self.state == 'done':
            if now - self.since >= LINGER:
                self.gateway.forget(self)
            return
        if self.state == 'connecting':
            if now - self.since >= CONNECT_TIMEOUT:
                self.reset()
            return
        if self.timer is not None and now >= self.timer:
            self.retries += 1
            if self.retries > RETRIES:
                self.reset()
                return
            self.rto = min(self.rto * 2, RTO_MAX)
            if self.state == 'syn':
                self.send_syn()
            else:
                self.cwnd = 2 * MSS
                self.dup = 0
                self.rewind()
                self.push(probe=True)
            self.arm()
        elif self.timer is None and now - self.heard >= KEEPALIVE * (self.probes + 1):
            # A guest that was switched off never closes its connections.
            self.probes += 1
            if self.probes > KEEPALIVE_PROBES:
                self.reset()
            else:
                self.segment(ACK, seq=(self.nxt - 1) & 0xFFFFFFFF)

    def reset(self):
        if self.state != 'done':
            self.segment(RST | ACK)
        self.finish()

    def finish(self, linger=False):
        self.state = 'done'
        self.since = time.monotonic()
        self.timer = None
        self.watch()
        self.sock.close()
        if not linger:
            self.gateway.forget(self)


class UdpFlow:
    def __init__(self, gateway, key):
        self.gateway = gateway
        self.key = key
        self.heard = time.monotonic()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setblocking(False)
        self.sock.connect((gateway.host_address(key[2]), key[3]))  # only the remote may answer
        gateway.select(self.sock, 0, selectors.EVENT_READ, self.on_socket)

    def on_socket(self, _events):
        try:
            data = self.sock.recv(65535)
        except OSError:  # an ICMP error on the host's side, for example
            return
        self.heard = time.monotonic()
        guest, port, remote, remote_port = self.key
        self.gateway.send_udp(remote, remote_port, guest, port, data)

    def send(self, data):
        self.heard = time.monotonic()
        try:
            self.sock.send(data)
        except OSError:
            pass

    def close(self):
        self.gateway.select(self.sock, selectors.EVENT_READ, 0, None)
        self.sock.close()


class Dhcp:
    """Leases by CNET address; the address of a lease stays with its node."""

    OPTIONS_AT = 240
    MAGIC = b'\x63\x82\x53\x63'
    DISCOVER, OFFER, REQUEST, DECLINE, REPLY_ACK, NAK, RELEASE = range(1, 8)

    def __init__(self, gateway):
        self.gateway = gateway
        self.leases = {}  # address -> (CNET address, expiry)

    @staticmethod
    def options(packet):
        found, at = {}, Dhcp.OPTIONS_AT
        while at < len(packet) and packet[at] != 255:
            if packet[at] == 0:
                at += 1
                continue
            if at + 1 >= len(packet):
                break
            size = packet[at + 1]
            found[packet[at]] = packet[at + 2:at + 2 + size]
            at += 2 + size
        return found

    def free(self, address, node):
        gateway = self.gateway
        if address not in gateway.network or address in (
                gateway.address, gateway.network.network_address, gateway.network.broadcast_address):
            return False
        now = time.monotonic()
        owner, expiry = self.leases.get(address, (node, 0))
        if owner != node and expiry > now:
            return False
        user, seen = gateway.neighbors.get(address, (node, 0))  # set by hand in some guest
        return user == node or now - seen > LEASE

    def choose(self, node, wanted):
        for address, (owner, _) in self.leases.items():
            if owner == node and self.free(address, node):
                return address
        if wanted and self.free(wanted, node):
            return wanted
        return next((a for a in self.gateway.network.hosts() if self.free(a, node)), None)

    def receive(self, node, packet):
        if len(packet) < self.OPTIONS_AT or packet[0] != 1 or packet[236:240] != self.MAGIC:
            return
        gateway = self.gateway
        options = self.options(packet)
        kind = options.get(53, b'')
        client = ipaddress.IPv4Address(packet[12:16])
        server = options.get(54)
        if len(kind) != 1 or (server and server != gateway.address.packed):
            return
        wanted = ipaddress.IPv4Address(options[50]) if len(options.get(50, b'')) == 4 else None
        now = time.monotonic()
        if kind[0] == self.DISCOVER:
            address, answer = self.choose(node, wanted), self.OFFER
            if not address:
                log('dhcp: no free address')
                return
            self.leases.setdefault(address, (node, now + 60))
        elif kind[0] == self.REQUEST:
            address = wanted or client
            answer = self.REPLY_ACK if self.free(address, node) else self.NAK
            if answer == self.REPLY_ACK:
                self.leases = {a: v for a, v in self.leases.items() if v[0] != node}
                self.leases[address] = (node, now + LEASE)
                log(f'dhcp: {address} for {l3p.format_addr(*node)}')
        elif kind[0] == self.RELEASE:
            if self.leases.get(client, (None,))[0] == node:
                del self.leases[client]
            return
        else:
            return

        reply = bytearray(packet[:self.OPTIONS_AT])
        reply[0] = 2
        reply[16:28] = bytes(12)  # yiaddr, siaddr, giaddr
        reply[44:236] = bytes(192)  # sname, file
        body = [(53, bytes([answer])), (54, gateway.address.packed)]
        if answer != self.NAK:
            reply[16:20] = address.packed
            body += [(51, struct.pack('>I', LEASE)), (1, gateway.network.netmask.packed),
                     (28, gateway.network.broadcast_address.packed),
                     (3, gateway.address.packed), (6, gateway.address.packed)]
        for code, value in body:
            reply += bytes([code, len(value)]) + value
        reply.append(255)
        target = client if int(client) and answer != self.NAK else ipaddress.IPv4Address('255.255.255.255')
        gateway.send_udp(gateway.address, 67, target, 68, bytes(reply), node=node)


class Gateway:
    def __init__(self, node, policy, address='10.77.0.1/24', max_flows=128, resolve=None, ping=None,
                 shares=()):
        interface = ipaddress.IPv4Interface(address)
        self.address, self.network = interface.ip, interface.network
        if self.network.prefixlen > 30:
            raise ValueError(f'{address}: the network has no room for guests')
        self.node = node
        self.policy = policy
        self.max_flows = max_flows
        self.shares = shares  # directories, served at our own address
        self.resolve = resolve or self._resolve
        self.ping = ping or self._ping
        self.neighbors = {}  # guest address -> (CNET address, time)
        self.tcp, self.udp = {}, {}
        self.dhcp = Dhcp(self)
        self.fragments = {}  # key -> [time, {offset: data}, total or None]
        self.ident = random.getrandbits(16)
        self.jobs = 0
        self.pool = ThreadPoolExecutor(8, 'gateway')
        self.events = queue.Queue(maxsize=1024)
        self.selector = selectors.DefaultSelector()
        self.stopping = False
        self.wake_read, self.wake_write = socket.socketpair()
        self.wake_read.setblocking(False)
        self.wake_write.setblocking(False)
        self.selector.register(self.wake_read, selectors.EVENT_READ, lambda _: self._drain())
        node.handlers[IP_SOCKET] = self._from_segment

    # -- the loop --

    def _wake(self):
        try:
            self.wake_write.send(b'x')
        except OSError:  # full: it wakes up anyway
            pass

    def _drain(self):
        try:
            self.wake_read.recv(4096)
        except OSError:
            pass

    def _post(self, function, *args):
        """From other threads. A full queue drops, as a network does."""
        try:
            self.events.put_nowait((function, args))
        except queue.Full:
            return
        self._wake()

    def _from_segment(self, net, node, _socket, proto, body, _dst_net, _dst_node):
        self._post(self.receive, (net, node), proto, body)

    def select(self, sock, old, new, handler):
        if new and old:
            if new != old:
                self.selector.modify(sock, new, handler)
        elif new:
            self.selector.register(sock, new, handler)
        elif old:
            self.selector.unregister(sock)
        return new

    def run(self):
        next_tick = 0.0
        try:
            while not self.stopping:
                for key, events in self.selector.select(0.05):
                    self._safely(key.data, events)
                for _ in range(256):
                    try:
                        function, args = self.events.get_nowait()
                    except queue.Empty:
                        break
                    self._safely(function, *args)
                else:
                    self._wake()
                now = time.monotonic()
                if now >= next_tick:
                    next_tick = now + 0.05
                    self._safely(self.tick, now)
        finally:
            for flow in list(self.tcp.values()):
                flow.reset()
            for flow in self.udp.values():
                flow.close()
            self.selector.close()
            self.wake_read.close()
            self.wake_write.close()
            self.pool.shutdown(wait=False, cancel_futures=True)

    @staticmethod
    def _safely(function, *args):
        try:
            function(*args)
        except Exception as error:  # one bad packet must not stop the others
            log('gateway error:', repr(error))

    def stop(self):
        self.stopping = True
        self._wake()

    def tick(self, now):
        for flow in list(self.tcp.values()):
            flow.tick(now)
        for key, flow in list(self.udp.items()):
            if now - flow.heard >= UDP_IDLE:
                flow.close()
                del self.udp[key]
        for key in [k for k, v in self.fragments.items() if now - v[0] >= FRAGMENT_TIMEOUT]:
            del self.fragments[key]
        self.policy.expire(now)

    def forget(self, flow):
        if self.tcp.get(flow.key) is flow:
            del self.tcp[flow.key]

    @staticmethod
    def host_address(address):
        """Where the host connects for a guest's destination; tests replace it."""
        return str(address)

    # -- packets to the guests --

    def send_ip(self, src, dst, proto, payload, node=None):
        node = node or self.neighbors.get(dst, (None,))[0]
        if not node:
            return
        self.ident = (self.ident + 1) & 0xFFFF
        step = (IP_MTU - 20) & ~7
        at = 0
        while True:
            part = payload[at:at + step] if len(payload) > IP_MTU - 20 else payload
            more = at + len(part) < len(payload)
            header = bytearray(struct.pack('>BBHHHBBH', 0x45, 0, 20 + len(part), self.ident,
                                           (0x2000 if more else 0) | at >> 3, 64, proto, 0)
                               + src.packed + dst.packed)
            struct.pack_into('>H', header, 10, checksum(header))
            self.node.send_datagram(*node, IP_SOCKET, IP_SOCKET, PROTO_IPV4, bytes(header) + part)
            at += len(part)
            if not more:
                return

    def send_udp(self, src, sport, dst, dport, data, node=None):
        length = 8 + len(data)
        if length > 65515:
            return
        packet = bytearray(struct.pack('>HHHH', sport, dport, length, 0) + data)
        struct.pack_into('>H', packet, 6, checksum(pseudo(src, dst, UDP, length) + packet) or 0xFFFF)
        self.send_ip(src, dst, UDP, bytes(packet), node)

    def send_tcp(self, key, seq, ack, flags, window, data=b'', options=b''):
        guest, port, remote, remote_port = key
        packet = bytearray(struct.pack('>HHIIBBHHH', remote_port, port, seq, ack, (20 + len(options)) << 2,
                                       flags, window, 0, 0) + options + data)
        struct.pack_into('>H', packet, 16, checksum(pseudo(remote, guest, TCP, len(packet)) + packet))
        self.send_ip(remote, guest, TCP, bytes(packet))

    def send_icmp(self, src, dst, kind, code, rest):
        packet = bytearray(struct.pack('>BBH', kind, code, 0) + rest)
        struct.pack_into('>H', packet, 2, checksum(packet))
        self.send_ip(src, dst, ICMP, bytes(packet))

    def prohibited(self, guest, what, header, payload):
        """ICMP: communication administratively prohibited"""
        log(f'refused {what} (not allowed)')
        self.send_icmp(self.address, guest, 3, 13, bytes(4) + header + payload[:8])

    # -- packets from the guests --

    def receive(self, node, proto, body):
        if proto == PROTO_ARP:
            self.receive_arp(node, body)
        elif proto == PROTO_IPV4:
            self.receive_ip(node, body)

    def learn(self, address, node):
        if address in self.network and address != self.address:
            self.neighbors[address] = (node, time.monotonic())
            return True
        return False

    def receive_arp(self, node, body):
        if len(body) < 24 or body[:6] != struct.pack('>HHBB', ARP_HARDWARE, 0x0800, 4, 4):
            return
        operation = struct.unpack('>H', body[6:8])[0]
        sender, target = ipaddress.IPv4Address(body[12:16]), ipaddress.IPv4Address(body[20:24])
        known = self.learn(sender, node)
        if operation == 1 and target == self.address and (known or not int(sender)):
            me = struct.pack('>HH', self.node.net, self.node.node) + self.address.packed
            reply = body[:6] + struct.pack('>H', 2) + me + body[8:16]
            self.node.send_datagram(*node, IP_SOCKET, IP_SOCKET, PROTO_ARP, reply)

    def receive_ip(self, node, body):
        if len(body) < 20 or body[0] >> 4 != 4:
            return
        size = (body[0] & 15) * 4
        total, ident, offset = struct.unpack('>HHH', body[2:8])
        if size < 20 or not size <= total <= len(body) or checksum(body[:size]):
            return
        header, payload, proto = body[:size], body[size:total], body[9]
        src, dst = ipaddress.IPv4Address(body[12:16]), ipaddress.IPv4Address(body[16:20])
        if not self.learn(src, node) and int(src):
            return
        if offset & 0x3FFF:
            payload = self.reassemble((src, dst, proto, ident), offset, payload)
            if payload is None:
                return
        if proto == UDP and len(payload) >= 8:
            self.receive_udp(node, src, dst, header, payload)
        elif not int(src):
            return
        elif proto == TCP and len(payload) >= 20:
            self.receive_tcp(src, dst, payload)
        elif proto == ICMP and len(payload) >= 8:
            self.receive_icmp(src, dst, header, payload)

    def reassemble(self, key, offset, data):
        at, more = (offset & 0x1FFF) * 8, offset & 0x2000
        if key not in self.fragments and len(self.fragments) >= 64:
            return None
        entry = self.fragments.setdefault(key, [time.monotonic(), {}, None])
        if at + len(data) > 65515:
            del self.fragments[key]
            return None
        entry[1][at] = data
        if not more:
            entry[2] = at + len(data)
        whole = b''
        while len(whole) in entry[1] and entry[1][len(whole)]:
            whole += entry[1][len(whole)]
        if entry[2] is None or len(whole) != entry[2]:
            return None
        del self.fragments[key]
        return whole

    def receive_udp(self, node, src, dst, header, packet):
        sport, dport, length, check = struct.unpack('>HHHH', packet[:8])
        if not 8 <= length <= len(packet):
            return
        packet = packet[:length]
        if check and checksum(pseudo(src, dst, UDP, length) + packet):
            return
        data = packet[8:]
        if dport == 67:
            if dst == self.address or int(dst) == 0xFFFFFFFF:
                self.dhcp.receive(node, data)
            return
        if not int(src) or dst == self.network.broadcast_address or int(dst) == 0xFFFFFFFF or dst.is_multicast:
            return
        if dst == self.address:
            if dport == 53:
                self.receive_dns(src, sport, data)
            else:
                self.send_icmp(self.address, src, 3, 3, bytes(4) + header + packet[:8])
            return
        if dst in self.network:
            return
        key = (src, sport, dst, dport)
        flow = self.udp.get(key)
        if not flow:
            if not self.policy.address(dst, dport):
                self.prohibited(src, f'udp {dst}:{dport}', header, packet)
                return
            if len(self.udp) >= self.max_flows:
                oldest = min(self.udp, key=lambda k: self.udp[k].heard)
                self.udp.pop(oldest).close()
            try:
                flow = self.udp[key] = UdpFlow(self, key)
            except OSError as error:
                log(f'udp {dst}:{dport}: {error}')
                return
        flow.send(data)

    def receive_tcp(self, src, dst, packet):
        if checksum(pseudo(src, dst, TCP, len(packet)) + packet):
            return
        sport, dport, seq, ack, size, flags, window = struct.unpack('>HHIIBBH', packet[:16])
        size = (size >> 4) * 4
        if not 20 <= size <= len(packet):
            return
        data = packet[size:]
        key = (src, sport, dst, dport)
        flow = self.tcp.get(key)
        fresh = flags & (SYN | ACK | RST) == SYN
        if flow and fresh and (flow.rcv != (seq + 1) & 0xFFFFFFFF or flow.state == 'done'):
            # The guest was restarted, or uses the port again.
            if flow.state != 'done':
                flow.finish()
            self.forget(flow)
            flow = None
        if flow:
            flow.receive(seq, ack, flags, window, data)
            return
        if flags & RST:
            return
        if fresh:
            share = bool(self.shares) and (dst, dport) == (self.address, hostshare.PORT)
            allowed = share or dst not in self.network and self.policy.address(dst, dport)
            if allowed and len(self.tcp) < self.max_flows:
                sock = hostshare.connect(self.shares, lambda text: log(f'9p {src}: {text}')) if share else None
                flow = TcpFlow(self, key, seq, window, self.mss(packet[20:size]), sock)
                if flow.state != 'done':
                    self.tcp[key] = flow
                return
            log(f'refused tcp {dst}:{dport} ({"too many connections" if allowed else "not allowed"})')
        if flags & ACK:
            self.send_tcp(key, ack, 0, RST, 0)
        else:
            self.send_tcp(key, 0, (seq + len(data) + bool(flags & SYN) + bool(flags & FIN)) & 0xFFFFFFFF,
                          RST | ACK, 0)

    @staticmethod
    def mss(options):
        at = 0
        while at < len(options) and options[at]:
            if options[at] == 1:
                at += 1
                continue
            if at + 1 >= len(options) or options[at + 1] < 2:
                break
            if options[at] == 2 and options[at + 1] == 4 and at + 4 <= len(options):
                return max(struct.unpack('>H', options[at + 2:at + 4])[0], 64)
            at += options[at + 1]
        return 536

    def receive_icmp(self, src, dst, header, packet):
        if checksum(packet) or packet[0] != 8 or packet[1]:
            return
        if dst == self.address:
            self.send_icmp(dst, src, 0, 0, packet[4:])
        elif dst in self.network or not self.policy.address(dst):
            if dst not in self.network:
                self.prohibited(src, f'ping {dst}', header, packet)
        elif self.jobs < 32:
            def answer(ok):
                if ok:
                    self.send_icmp(dst, src, 0, 0, packet[4:])
            self.work(self.ping, dst, answer)

    def work(self, function, argument, done):
        """Runs function(argument) on another thread and done(result) here."""
        self.jobs += 1

        def finish(result):
            self.jobs -= 1
            done(result)

        def job():
            try:
                result = function(argument)
            except Exception as error:
                log('gateway error:', repr(error))
                result = None
            try:  # may wait; only a stopped gateway does not take it
                self.events.put((finish, (result,)), timeout=5)
            except queue.Full:
                return
            self._wake()
        self.pool.submit(job)

    @staticmethod
    def _ping(address):
        """One echo with the host's ping, as raw sockets need privileges."""
        windows = os.name == 'nt'
        command = ['ping', '-n', '1', '-w', '4000'] if windows else ['ping', '-n', '-c', '1', '-W', '4']
        result = subprocess.run(command + [str(address)], stdin=subprocess.DEVNULL, capture_output=True, timeout=10,
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        # Windows also succeeds for "destination unreachable".
        return result.returncode == 0 and (not windows or b'TTL=' in result.stdout)

    # -- DNS --

    @staticmethod
    def _resolve(name):
        """IPv4 addresses; [] when the name does not exist."""
        try:
            found = socket.getaddrinfo(name, None, socket.AF_INET, socket.SOCK_STREAM)
        except (socket.gaierror, UnicodeError):
            return []
        return list(dict.fromkeys(item[4][0] for item in found))

    def receive_dns(self, guest, port, query):
        if len(query) < 12:
            return
        ident, flags, questions = struct.unpack('>HHH', query[:6])
        if flags & 0x8000:
            return
        labels, at = [], 12
        while at < len(query) and 0 < query[at] < 64:
            labels.append(query[at + 1:at + 1 + query[at]])
            at += 1 + query[at]
        end = at + 5
        valid = questions == 1 and not flags & 0x7800 and end <= len(query) and query[at] == 0

        def reply(code, addresses=()):
            question = query[12:end] if valid else b''
            packet = struct.pack('>HHHHHH', ident, 0x8080 | flags & 0x0100 | code, 1 if valid else 0,
                                 len(addresses), 0, 0) + question
            for address in addresses:
                packet += struct.pack('>HHHIH', 0xC00C, 1, 1, DNS_TTL, 4) + address.packed
            self.send_udp(self.address, 53, guest, port, packet)

        if not valid:
            reply(1)  # FORMERR
            return
        kind, group = struct.unpack('>HH', query[at + 1:end])
        try:
            name = b'.'.join(labels).decode('ascii')
        except UnicodeDecodeError:
            reply(3)
            return
        if not name or not self.policy.name(name):
            log(f'refused dns {name!r} (not allowed)')
            reply(5)  # REFUSED
            return
        if group != 1 or kind not in (1, 28):
            reply(4)  # NOTIMP
            return
        if self.jobs >= 32:
            reply(2)  # SERVFAIL
            return

        def answer(result):
            addresses = [ipaddress.IPv4Address(a) for a in (result or [])][:16]
            if not addresses:
                reply(2 if result is None else 3)
                return
            self.policy.learn(name, addresses)
            reply(0, addresses if kind == 1 else ())  # there is no IPv6 here
        self.work(self.resolve, name, answer)


def parser():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--bind', default='0.0.0.0:32032', help='UDP address of the segment')
    p.add_argument('--multicast', help='multicast group of the segment, GROUP:PORT')
    p.add_argument('--peer', action='append', default=[], help='unicast peer HOST:PORT; repeatable')
    p.add_argument('--segment-id', type=int, default=0)
    p.add_argument('--net', default='0', help='network number (hex, decimal with a leading "!")')
    p.add_argument('--node', default='FF05', help='node number of the gateway')
    p.add_argument('--address', default='10.77.0.1/24', help="the gateway's IP address and the guests' network")
    p.add_argument('--allow', action='append', default=[],
                   help='permitted target: HOST (wildcards allowed), ADDRESS or NETWORK/BITS, '
                        'each with an optional :PORT; repeatable')
    p.add_argument('--allow-any', action='store_true',
                   help='permit every target, including the local network of this computer')
    p.add_argument('--share', action='append', default=[], metavar='[NAME=]PATH[:ro]',
                   help='share a directory with every machine of the segment over 9P, writable unless ":ro"; repeatable')
    p.add_argument('--max-flows', type=int, default=128, help='TCP connections, and UDP flows, at a time')
    return p


def main():
    p = parser()
    args = p.parse_args()
    try:
        shares = [hostshare.Share.parse(text) for text in args.share]
    except ValueError as error:
        p.error(f'--share {error}')
    if len({share.name for share in shares}) < len(shares):
        p.error('--share: two directories have the same name; use NAME=PATH')
    if not args.allow and not args.allow_any and not shares:
        log('warning: no --allow given; every connection will be refused')
    segment = l3p.Segment(l3p.parse_hostport(args.bind, 32032), segment_id=args.segment_id,
                          multicast=l3p.parse_hostport(args.multicast) if args.multicast else None,
                          peers=[l3p.parse_hostport(p) for p in args.peer])
    node = l3p.Node(segment, l3p.parse_node(args.net), l3p.parse_node(args.node))
    gateway = Gateway(node, Policy(args.allow, args.allow_any), args.address, args.max_flows,
                      shares=shares)
    segment.start()
    log(f'gateway {gateway.address} for {gateway.network} at {l3p.format_addr(node.net, node.node)}, '
        f'UDP port {segment.port}')
    for share in shares:
        log(f'share {share.name!r}: {share.root}{" (read-only)" if share.read_only else ""}')
    try:
        gateway.run()
    except KeyboardInterrupt:
        pass
    finally:
        segment.close()


if __name__ == '__main__':
    main()
