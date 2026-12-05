"""SLINK (doc/spec_SLINK.md): framing, the link layer and the mode switch.

Nothing here does I/O. Bytes from the wire go into ``feed``, timers run in
``tick``, and ``output`` returns the bytes to write. ``Link`` is the framed
protocol for either end; ``HostSession`` adds the legacy UART mode and the
switch command for the host. The board role exists for tests: the real board
is Foundation's kernel (foundation/kernel/slink.c).
"""
import binascii
import collections
import random
import struct
import time

MTU = 1056
MAX_WIRE = 1069
VERSION = 1

DATA, ACK, HELLO, HELLO_ACK, BYE, UDATA = range(1, 7)
CH_LINK, CH_CONSOLE, CH_LOG, CH_CNET, CH_MONITOR, CH_FILE, CH_AUX, CH_PERIPH = range(8)
CREDIT_CHANNELS = (CH_CONSOLE, CH_AUX)
ROLE_HOST, ROLE_BIOS, ROLE_FOUNDATION = 1, 2, 3

SWITCH = b'\x00\x1b_slink1\x1b\\\x00'
SWITCH_REPLY = b'\x00\x1b_slink1;ok\x1b\\\x00'

INITIAL_CREDIT = 1024
CREDIT_WINDOW = 16 * 1024
WINDOW_FRAMES = 32
ACK_SPACE = 256
RETRANSMIT_FIRST, RETRANSMIT_MAX = 0.1, 0.8
LOST_AFTER = 5.0
KEEPALIVE = 1.0
ACK_INTERVAL = 0.002
HELLO_INTERVAL, HELLO_TIMEOUT = 0.1, 2.0
SWITCH_TIMEOUT, SWITCH_RETRY = 0.5, 1.0
TEXT_IDLE = 0.2
LEGACY_PACE = 0.01


def crc16(data):
    """CRC-16/CCITT-FALSE, the same as CNET."""
    return binascii.crc_hqx(bytes(data), 0xFFFF)


def cobs_encode(data):
    out = bytearray()
    for block in bytes(data).split(b'\x00'):
        while len(block) >= 254:
            out.append(255)
            out += block[:254]
            block = block[254:]
        out.append(len(block) + 1)
        out += block
    return bytes(out)


def cobs_decode(data):
    """None when ``data`` is not a complete COBS sequence."""
    out = bytearray()
    at, size = 0, len(data)
    while at < size:
        code = data[at]
        end = at + code
        if code == 0 or end > size:
            return None
        out += data[at + 1:end]
        at = end
        if code != 255 and at < size:
            out.append(0)
    return bytes(out)


def encode_frame(kind, chan, seq, ack, payload=b''):
    if len(payload) > MTU:
        raise ValueError('SLINK payload exceeds the MTU')
    body = struct.pack('>BBBB', VERSION << 4 | kind, chan, seq, ack) + payload
    return b'\x00' + cobs_encode(body + struct.pack('>H', crc16(body))) + b'\x00'


def decode_frame(chunk):
    """(type, chan, seq, ack, payload) from the bytes between two delimiters."""
    body = cobs_decode(chunk)
    if body is None or not 6 <= len(body) <= MTU + 6:
        return None
    if struct.unpack('>H', body[-2:])[0] != crc16(body[:-2]) or body[0] >> 4 != VERSION:
        return None
    return body[0] & 15, body[1], body[2], body[3], body[4:-2]


class Link:
    """One end of the framed link.

    Callbacks: ``on_up(role, channels)``, ``on_down(reason)``,
    ``on_data(chan, payload)``, ``on_log(payload)``, ``on_text(bytes)`` (bytes
    that are not frames: the peer left SLINK mode), ``on_garbage(bytes)`` and
    ``on_frame('tx' or 'rx', chan)`` for every frame, to watch the traffic.
    """

    def __init__(self, role=ROLE_HOST, channels=0xFF, rxbuf=0xFFFF, clock=time.monotonic):
        self.role = role
        self.channels = channels
        self.rxbuf = rxbuf
        self.clock = clock
        self.on_up = self.on_down = self.on_data = self.on_log = None
        self.on_text = self.on_garbage = self.on_bye = self.on_frame = None
        self.session = 0
        self.state = 'down'
        self.out = bytearray()
        self.partial = bytearray()
        self.partial_since = 0.0
        self._reset()

    def _reset(self):
        self.queues = collections.defaultdict(collections.deque)
        self.unacked = collections.deque()  # (chan, payload, wire length)
        self.base = 0  # SEQ of unacked[0]
        self.expected = 0
        self.sent_bytes = collections.Counter()
        self.received_bytes = collections.Counter()
        self.send_limit = {chan: INITIAL_CREDIT for chan in CREDIT_CHANNELS}
        self.peer_rxbuf = 1325
        self.peer_channels = 0
        self.peer_session = 0
        self.peer_role = 0
        self.need_ack = False
        now = self.clock()
        self.last_sent = self.last_ack_sent = 0.0
        self.last_received = self.progress = now
        self.rto = RETRANSMIT_FIRST
        self.retransmit_at = None
        self.last_hello = 0.0
        self.hello_since = now
        self.rr = 0

    # ---- control ----

    def start(self):
        """Host: begin sending HELLO."""
        self._reset()
        self.partial.clear()
        self.session = random.randrange(1, 1 << 32)
        self.state = 'hello'

    def listen(self):
        """Board: wait for HELLO."""
        self._reset()
        self.partial.clear()
        self.session = random.randrange(1, 1 << 32)
        self.state = 'listen'

    def close(self, reason='closed'):
        if self.state == 'down':
            return
        self.state = 'down'
        self.partial.clear()
        if self.on_down:
            self.on_down(reason)

    def bye(self):
        if self.state != 'down':
            self._emit(BYE, CH_LINK)
            self.close('bye')

    @property
    def up(self):
        return self.state == 'up'

    # ---- sending ----

    def send(self, chan, payload):
        """Queue one DATA frame. False when the link is not up."""
        if not self.up or not self.peer_channels >> chan & 1:
            return False
        if len(payload) > MTU:
            raise ValueError('SLINK payload exceeds the MTU')
        self.queues[chan].append(bytes(payload))
        self._pump()
        return True

    def queued(self, chan):
        """DATA frames of ``chan`` not yet put on the wire."""
        return len(self.queues[chan])

    def send_log(self, payload):
        self._emit(UDATA, CH_LOG, payload=payload)

    def _emit(self, kind, chan, seq=0, payload=b''):
        ack = 0 if kind == HELLO else self.expected
        self.out += encode_frame(kind, chan, seq, ack, payload)
        if self.on_frame:
            self.on_frame('tx', chan)
        self.last_sent = self.clock()

    def _eligible(self, chan):
        queue = self.queues[chan]
        if not queue:
            return False
        if chan in CREDIT_CHANNELS:
            room = (self.send_limit[chan] - self.sent_bytes[chan]) & 0xFFFFFFFF
            return len(queue[0]) <= room < 0x80000000
        return True

    def _pump(self):
        while self.up and len(self.unacked) < WINDOW_FRAMES:
            chans = [c for c in sorted(self.queues) if self._eligible(c)]
            if not chans:
                return
            chan = next((c for c in chans if c > self.rr), chans[0])
            payload = self.queues[chan][0]
            wire = len(encode_frame(DATA, chan, 0, 0, payload))
            if sum(item[2] for item in self.unacked) + wire > self.peer_rxbuf - ACK_SPACE:
                return
            self.rr = chan
            self.queues[chan].popleft()
            seq = (self.base + len(self.unacked)) & 255
            if not self.unacked:
                self.progress = self.clock()
                self.rto = RETRANSMIT_FIRST
                self.retransmit_at = self.progress + self.rto
            self.unacked.append((chan, payload, wire))
            if chan in CREDIT_CHANNELS:
                self.sent_bytes[chan] += len(payload)
            self._emit(DATA, chan, seq, payload)

    def _send_ack(self):
        limits = [(self.received_bytes[c] + CREDIT_WINDOW) & 0xFFFFFFFF for c in CREDIT_CHANNELS]
        self._emit(ACK, CH_LINK, payload=struct.pack('>II', *limits))
        self.need_ack = False
        self.last_ack_sent = self.clock()

    def output(self):
        data = bytes(self.out)
        self.out.clear()
        return data

    def _hello_payload(self, peer):
        return struct.pack('>IIBBHI', self.session, peer, self.role, 0, self.rxbuf, self.channels)

    # ---- receiving ----

    def feed(self, data):
        pieces = bytes(data).split(b'\x00')
        for index, piece in enumerate(pieces):
            if self.state == 'down':
                rest = b'\x00'.join(pieces[index:])
                if rest and self.on_text:
                    self.on_text(rest)
                return
            if piece:
                if not self.partial:
                    self.partial_since = self.clock()
                self.partial += piece
                self.partial_since = self.clock()
            if index < len(pieces) - 1:  # a delimiter followed this piece
                chunk = bytes(self.partial)
                self.partial.clear()
                if chunk:
                    self._chunk(chunk)
            elif len(self.partial) > MAX_WIRE:
                self._text()

    def _text(self):
        text = bytes(self.partial)
        self.partial.clear()
        if self.role != ROLE_HOST:
            return
        self.close('the board sent unframed text')
        if self.on_text:
            self.on_text(text)

    def _chunk(self, chunk):
        frame = decode_frame(chunk) if len(chunk) < MAX_WIRE else None
        if frame is None:
            if self.on_garbage:
                self.on_garbage(chunk)
            return
        kind, chan, seq, ack, payload = frame
        self.last_received = self.clock()
        if self.on_frame:
            self.on_frame('rx', chan)
        if kind == HELLO and self.role != ROLE_HOST:
            self._on_hello(payload)
        elif kind == HELLO_ACK and self.role == ROLE_HOST:
            self._on_hello_ack(payload)
        elif kind == UDATA:
            if chan == CH_LOG and self.on_log:
                self.on_log(payload)
        elif kind == BYE and self.role != ROLE_HOST:
            if self.on_bye:
                self.on_bye()
            self.close('bye')
        elif kind in (DATA, ACK) and self.up:
            self._on_ack(ack)
            if kind == ACK and len(payload) >= 8:
                for channel, limit in zip(CREDIT_CHANNELS, struct.unpack('>II', payload[:8])):
                    if (limit - self.send_limit[channel]) & 0xFFFFFFFF < 0x80000000:
                        self.send_limit[channel] = limit
            elif kind == DATA:
                self.need_ack = True
                if seq == self.expected:
                    self.expected = (self.expected + 1) & 255
                    if chan in CREDIT_CHANNELS:
                        self.received_bytes[chan] += len(payload)
                    if self.channels >> chan & 1 and self.on_data:
                        self.on_data(chan, payload)
            self._pump()

    def _on_ack(self, ack):
        count = (ack - self.base) & 255
        if count == 0 or count > len(self.unacked):
            return
        for _ in range(count):
            self.unacked.popleft()
        self.base = ack
        self.progress = self.clock()
        self.rto = RETRANSMIT_FIRST
        self.retransmit_at = self.progress + self.rto if self.unacked else None

    def _establish(self, session, role, rxbuf, channels):
        self.peer_session, self.peer_role = session, role
        self.peer_rxbuf, self.peer_channels = rxbuf, channels
        self.state = 'up'
        self.last_received = self.progress = self.clock()
        if self.on_up:
            self.on_up(role, channels)

    def _on_hello(self, payload):
        if len(payload) < 16:
            return
        session, _, role, _, rxbuf, channels = struct.unpack('>IIBBHI', payload[:16])
        if not session or rxbuf < 1325:
            return
        if not (self.up and session == self.peer_session):
            if self.up:
                self.close('new HELLO')
            self._reset()
            self.session = random.randrange(1, 1 << 32)
            self._establish(session, role, rxbuf, channels)
        self._emit(HELLO_ACK, CH_LINK, payload=self._hello_payload(session))

    def _on_hello_ack(self, payload):
        if self.state != 'hello' or len(payload) < 16:
            return
        session, peer, role, _, rxbuf, channels = struct.unpack('>IIBBHI', payload[:16])
        if peer != self.session or rxbuf < 1325:
            return
        self._establish(session, role, rxbuf, channels)
        self._send_ack()

    # ---- timers ----

    def tick(self):
        now = self.clock()
        if self.state == 'down':
            return
        if self.partial and now - self.partial_since >= TEXT_IDLE:
            self._text()
            if self.state == 'down':
                return
        if self.state == 'hello':
            if now - self.hello_since >= HELLO_TIMEOUT:
                self.close('no HELLO_ACK')
            elif now - self.last_hello >= HELLO_INTERVAL:
                self.last_hello = now
                self._emit(HELLO, CH_LINK, payload=self._hello_payload(0))
            return
        if not self.up:
            return
        if now - self.last_received >= LOST_AFTER or (self.unacked and now - self.progress >= LOST_AFTER):
            self.close('link lost')
            return
        if self.unacked and now >= self.retransmit_at:
            self.rto = min(self.rto * 2, RETRANSMIT_MAX)
            self.retransmit_at = now + self.rto
            for offset, (chan, payload, _) in enumerate(self.unacked):
                self._emit(DATA, chan, (self.base + offset) & 255, payload)
        self._pump()
        if (self.need_ack and now - self.last_ack_sent >= ACK_INTERVAL) or now - self.last_sent >= KEEPALIVE:
            self._send_ack()


class HostSession:
    """The host's view of the line: legacy raw bytes until ``want`` is set,
    then the switch command and a ``Link``.

    ``on_terminal(bytes)`` receives console output in either mode;
    ``on_mode(mode, reason)`` reports 'legacy', 'switching', 'hello', 'slink'.
    """

    def __init__(self, link=None, want=True, clock=time.monotonic):
        self.clock = clock
        self.link = link or Link(clock=clock)
        self.want = want
        self.mode = 'legacy'
        self.on_terminal = self.on_mode = None
        self.on_up = self.on_down = None
        self.on_data = None
        self.on_log = None
        self.out = bytearray()
        self.input = collections.deque()  # terminal input not yet sent
        self.next_byte = 0.0
        self.held = bytearray()  # possible start of the switch reply
        self.held_since = 0.0
        self.switch_at = 0.0
        self.retry_at = 0.0
        link = self.link
        link.on_up = self._link_up
        link.on_down = self._link_down
        link.on_text = self._terminal
        link.on_data = self._data
        link.on_log = lambda payload: self.on_log and self.on_log(payload)

    def _set_mode(self, mode, reason=''):
        if mode != self.mode:
            self.mode = mode
            if self.on_mode:
                self.on_mode(mode, reason)

    def _terminal(self, data):
        if data and self.on_terminal:
            self.on_terminal(data)

    def _data(self, chan, payload):
        if chan == CH_CONSOLE:
            if payload[:1] == b'\x00':
                self._terminal(payload[1:])
        elif self.on_data:
            self.on_data(chan, payload)

    def _link_up(self, role, channels):
        self._set_mode('slink')
        if self.on_up:
            self.on_up(role, channels)
        self._flush_input()

    def _link_down(self, reason):
        was_up = self.mode == 'slink'
        self.retry_at = self.clock() + SWITCH_RETRY
        self._set_mode('legacy', reason)
        if was_up and self.on_down:
            self.on_down(reason)

    def write_terminal(self, data):
        """Keys typed by the user, in whichever mode the line is."""
        self.input.extend(data)
        if self.mode == 'slink':
            self._flush_input()

    def _flush_input(self):
        while self.input:
            count = min(len(self.input), 256)
            chunk = bytes(self.input.popleft() for _ in range(count))
            self.link.send(CH_CONSOLE, b'\x00' + chunk)

    def send(self, chan, payload):
        return self.mode == 'slink' and self.link.send(chan, payload)

    def feed(self, data):
        if self.mode in ('hello', 'slink'):
            self.link.feed(data)
            return
        if self.mode != 'switching':
            self._terminal(data)
            return
        data = bytes(self.held) + data
        self.held.clear()
        at = data.find(SWITCH_REPLY)
        if at >= 0:
            self._terminal(data[:at])
            self._set_mode('hello')
            self.link.start()
            self.link.feed(data[at + len(SWITCH_REPLY):])
            return
        for keep in range(min(len(SWITCH_REPLY) - 1, len(data)), 0, -1):
            if SWITCH_REPLY.startswith(data[-keep:]):
                self.held += data[-keep:]
                self.held_since = self.clock()
                data = data[:-keep]
                break
        self._terminal(data)

    def tick(self):
        now = self.clock()
        if self.mode == 'legacy':
            if self.want and now >= self.retry_at:
                # A key pacing gap before the command, so it is not split.
                self.out += SWITCH
                self.switch_at = now
                self._set_mode('switching')
            elif self.input and now >= self.next_byte:
                self.out.append(self.input.popleft())
                self.next_byte = now + LEGACY_PACE
        elif self.mode == 'switching':
            if now - self.switch_at >= SWITCH_TIMEOUT:
                held = bytes(self.held)
                self.held.clear()
                self._terminal(held)
                self.retry_at = now + SWITCH_RETRY
                self._set_mode('legacy', 'no reply to the switch command')
        else:
            self.link.tick()

    def output(self):
        self.out += self.link.output()
        data = bytes(self.out)
        self.out.clear()
        return data

    def close(self):
        """Put the board back into legacy mode."""
        self.want = False
        if self.mode in ('hello', 'slink'):
            self.link.bye()
