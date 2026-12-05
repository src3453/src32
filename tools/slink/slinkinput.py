#!/usr/bin/env python3
"""The host's keyboard, mouse and game controllers as the board's, through
slinkd (doc/spec_SLINK.md §7.4).

    python tools/slink/slinkinput.py

Keys and the mouse are taken while the window has the focus; leaving it
releases everything. Keys are sent by position (USB HID usage), so the board's
console applies its own layout. Controllers use XInput (Windows only). Needs
tkinter; keys are mapped on Windows and Linux (X11).
"""
import argparse
import ctypes
from pathlib import Path
import socket
import struct
import sys

DEFAULT_TOKEN = Path.home() / '.cpt32' / 'slinkd.token'
WIDTH, HEIGHT = 640, 480
EVENTS, MOUSE, PAD, RESET = 0, 1, 2, 3
KEY, MOUSE_BUTTON, MOUSE_MOVE, MOUSE_WHEEL, PAD_BUTTON, PAD_AXIS = range(6)
KEYBOARD, MOUSE_DEVICE, FIRST_PAD = 0, 1, 2


# ---- messages ----

def event(kind, device, code, value):
    """A PeC EVENT_DATA word (doc/spec_PeC.md)."""
    return kind << 28 | device << 24 | code << 16 | value & 0xFFFF


def events(words):
    return struct.pack(f'>B{len(words)}I', EVENTS, *words)


def key(usage, down):
    return events([event(KEY, KEYBOARD, usage, bool(down))])


def mouse_button(button, down):
    return events([event(MOUSE_BUTTON, MOUSE_DEVICE, button, bool(down))])


def mouse_position(x, y):
    return struct.pack('>BHH', MOUSE, max(0, min(WIDTH - 1, x)), max(0, min(HEIGHT - 1, y)))


def mouse_move(dx, dy):
    clamp = lambda v: max(-32768, min(32767, v))
    return events([event(MOUSE_MOVE, MOUSE_DEVICE, code, clamp(v)) for code, v in ((0, dx), (1, dy)) if v])


def mouse_wheel(amount, horizontal=False):
    return events([event(MOUSE_WHEEL, MOUSE_DEVICE, int(horizontal), max(-32768, min(32767, amount)))])


def pad_plug(slot, connected):
    return struct.pack('>BBB', PAD, slot, 7 if connected else 0)


RESET_ALL = bytes([RESET])

# XInput button mask -> PeC button bit (A, B, X, Y, up, down, left, right,
# Select, Start, LB, RB, left and right stick click).
XINPUT_BUTTONS = ((0x1000, 0), (0x2000, 1), (0x4000, 2), (0x8000, 3), (0x0001, 4), (0x0002, 5), (0x0004, 6),
                  (0x0008, 7), (0x0020, 8), (0x0010, 9), (0x0100, 10), (0x0200, 11), (0x0040, 12), (0x0080, 13))


def pad_values(buttons, lt, rt, lx, ly, rx, ry):
    """An XInput state as (PeC button bits, six axes). PeC's Y points down."""
    bits = 0
    for mask, bit in XINPUT_BUTTONS:
        if buttons & mask:
            bits |= 1 << bit
    flip = lambda v: min(32767, -v)
    return bits, (lx, flip(ly), rx, flip(ry), lt * 257, rt * 257)


def pad_changes(slot, old, new, deadzone=256):
    """The events that turn pad state ``old`` into ``new``."""
    words = []
    for bit in range(14):
        if (old[0] ^ new[0]) >> bit & 1:
            words.append(event(PAD_BUTTON, FIRST_PAD + slot, bit, new[0] >> bit & 1))
    sent = list(old[1])
    for axis, (before, now) in enumerate(zip(old[1], new[1])):
        if abs(now - before) >= deadzone or (now != before and now in (0, 32767, -32768, 65535)):
            words.append(event(PAD_AXIS, FIRST_PAD + slot, axis, now))
            sent[axis] = now
    return words, (new[0], tuple(sent))


# ---- key positions ----

def _usages():
    letters = {chr(ord('A') + i): 4 + i for i in range(26)}
    digits = {str(i): 30 + (i - 1) % 10 for i in range(10)}
    return letters, digits


def windows_keys():
    """Windows virtual-key code -> HID usage."""
    letters, digits = _usages()
    table = {ord(k): v for k, v in {**letters, **digits}.items()}
    table.update({0x0D: 40, 0x1B: 41, 0x08: 42, 0x09: 43, 0x20: 44, 0xBD: 45, 0xBB: 46, 0xDB: 47, 0xDD: 48,
                  0xDC: 49, 0xBA: 51, 0xDE: 52, 0xC0: 53, 0xBC: 54, 0xBE: 55, 0xBF: 56, 0x14: 57, 0x2C: 70,
                  0x91: 71, 0x13: 72, 0x2D: 73, 0x24: 74, 0x21: 75, 0x2E: 76, 0x23: 77, 0x22: 78, 0x27: 79,
                  0x25: 80, 0x28: 81, 0x26: 82, 0x90: 83, 0x6F: 84, 0x6A: 85, 0x6D: 86, 0x6B: 87, 0x6E: 99,
                  0xE2: 135, 0x1C: 138, 0x1D: 139, 0x5D: 101,
                  0xA2: 224, 0x11: 224, 0xA0: 225, 0x10: 225, 0xA4: 226, 0x12: 226, 0x5B: 227,
                  0xA3: 228, 0xA1: 229, 0xA5: 230, 0x5C: 231})
    table.update({0x70 + i: 58 + i for i in range(12)})  # F1-F12
    table.update({0x61 + i: 89 + i for i in range(9)})  # keypad 1-9
    table[0x60] = 98
    return table


def x11_keys():
    """X11 (evdev) keycode -> HID usage."""
    rows = ((10, '1234567890'), (24, 'QWERTYUIOP'), (38, 'ASDFGHJKL'), (52, 'ZXCVBNM'))
    letters, digits = _usages()
    names = {**letters, **digits}
    table = {first + i: names[c] for first, row in rows for i, c in enumerate(row)}
    table.update({9: 41, 20: 45, 21: 46, 22: 42, 23: 43, 34: 47, 35: 48, 36: 40, 37: 224, 47: 51, 48: 52, 49: 53,
                  50: 225, 51: 49, 59: 54, 60: 55, 61: 56, 62: 229, 63: 85, 64: 226, 65: 44, 66: 57, 77: 83,
                  78: 71, 82: 86, 86: 87, 91: 99, 94: 100, 104: 88, 105: 228, 106: 84, 108: 230, 110: 74,
                  111: 82, 112: 75, 113: 80, 114: 79, 115: 77, 116: 81, 117: 78, 118: 73, 119: 76, 133: 227,
                  134: 231, 95: 68, 96: 69})
    table.update({67 + i: 58 + i for i in range(10)})  # F1-F10
    table.update({79: 95, 80: 96, 81: 97, 83: 92, 84: 93, 85: 94, 87: 89, 88: 90, 89: 91, 90: 98})
    return table


# ---- XInput ----

class _Gamepad(ctypes.Structure):
    _fields_ = [('buttons', ctypes.c_uint16), ('lt', ctypes.c_uint8), ('rt', ctypes.c_uint8),
                ('lx', ctypes.c_int16), ('ly', ctypes.c_int16), ('rx', ctypes.c_int16), ('ry', ctypes.c_int16)]


class _State(ctypes.Structure):
    _fields_ = [('packet', ctypes.c_uint32), ('pad', _Gamepad)]


class XInput:
    """read(slot): None when nothing is plugged in, else pad_values()."""

    def __init__(self):
        self.get = None
        if sys.platform == 'win32':
            for name in ('xinput1_4', 'xinput9_1_0'):
                try:
                    self.get = ctypes.WinDLL(name).XInputGetState
                    break
                except OSError:
                    pass

    def read(self, slot):
        state = _State()
        if not self.get or self.get(slot, ctypes.byref(state)):
            return None
        p = state.pad
        return pad_values(p.buttons, p.lt, p.rt, p.lx, p.ly, p.rx, p.ry)


# ---- the connection to slinkd ----

class InputClient:
    def __init__(self, port=5763, token=None, token_file=DEFAULT_TOKEN, timeout=30.0):
        token = token or Path(token_file).read_text().strip()
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=timeout)
        self.sock.sendall(token.encode() + b'\n')
        reply = bytearray()
        while not reply.endswith(b'\n'):
            more = self.sock.recv(1)
            if not more:
                raise ConnectionError('slinkd refused the connection')
            reply += more
        if reply != b'OK\n':
            reasons = {b'NOCH\n': 'the board takes no input over SLINK', b'BUSY\n': 'another input client is connected'}
            raise ConnectionError(reasons.get(bytes(reply), 'slinkd refused the connection'))

    def send(self, message):
        self.sock.sendall(struct.pack('>H', len(message)) + message)

    def close(self):
        self.sock.close()


# ---- the window ----

def run_window(client):
    import tkinter

    table = windows_keys() if sys.platform == 'win32' else x11_keys()
    root = tkinter.Tk()
    root.title('CPT32 input (SLINK)')
    root.resizable(False, False)
    canvas = tkinter.Canvas(root, width=WIDTH, height=HEIGHT, background='black', highlightthickness=0)
    canvas.pack()
    canvas.create_text(WIDTH // 2, HEIGHT // 2, fill='gray',
                       text='Keyboard, mouse and controllers go to the board\nwhile this window has the focus')
    held = set()
    pointer = [None]
    pads = {}
    pad_input = XInput()

    def send(message):
        try:
            client.send(message)
        except OSError:
            root.destroy()

    def press(e, down):
        usage = table.get(e.keycode)
        if usage is None:
            return 'break'
        if down != (usage in held):  # drops auto-repeat
            held.symmetric_difference_update({usage})
            send(key(usage, down))
        return 'break'

    def move(e):
        send(mouse_position(e.x, e.y))
        if pointer[0]:
            dx, dy = e.x - pointer[0][0], e.y - pointer[0][1]
            if dx or dy:
                send(mouse_move(dx, dy))
        pointer[0] = (e.x, e.y)

    def button(e, down):
        canvas.focus_set()
        move(e)
        number = {1: 0, 2: 2, 3: 1, 8: 3, 9: 4}.get(e.num)
        if number is not None:
            send(mouse_button(number, down))
        elif down and e.num in (4, 5):  # X11 wheel
            send(mouse_wheel(120 if e.num == 4 else -120))

    def release_all(_=None):
        held.clear()
        pointer[0] = None
        pads.clear()
        send(RESET_ALL)

    def poll_pads():
        if root.focus_displayof() is not None:
            for slot in range(4):
                state = pad_input.read(slot)
                if state is None:
                    if pads.pop(slot, None) is not None:
                        send(pad_plug(slot, False))
                    continue
                if slot not in pads:
                    send(pad_plug(slot, True))
                    pads[slot] = (0, (0,) * 6)
                words, pads[slot] = pad_changes(slot, pads[slot], state)
                if words:
                    send(events(words))
        root.after(10, poll_pads)

    root.bind('<KeyPress>', lambda e: press(e, True))
    root.bind('<KeyRelease>', lambda e: press(e, False))
    canvas.bind('<Motion>', move)
    canvas.bind('<Leave>', lambda _: pointer.__setitem__(0, None))
    canvas.bind('<ButtonPress>', lambda e: button(e, True))
    canvas.bind('<ButtonRelease>', lambda e: button(e, False))
    canvas.bind('<MouseWheel>', lambda e: send(mouse_wheel(int(e.delta))))
    canvas.bind('<Shift-MouseWheel>', lambda e: send(mouse_wheel(int(e.delta), True)))
    root.bind('<FocusOut>', release_all)
    canvas.focus_set()
    poll_pads()
    root.mainloop()


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--input', type=int, default=5763, help="slinkd's input port")
    p.add_argument('--token-file', default=str(DEFAULT_TOKEN))
    args = p.parse_args(argv)
    try:
        client = InputClient(args.input, token_file=args.token_file)
    except OSError as error:
        print(f'slinkinput: {error}', file=sys.stderr)
        return 1
    try:
        run_window(client)
    finally:
        client.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
