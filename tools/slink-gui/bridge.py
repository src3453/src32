"""The GUI's use of slinkd's ports: files (spec_SLINK §10) and input (§7.4)."""
import contextlib
import threading
import time

import manager  # noqa: F401 - puts tools/slink on sys.path
import slinkfs
import slinkinput

# KeyboardEvent.code -> USB HID usage: keys are sent by position.
KEY_USAGES = {
    **{f'Key{chr(ord("A") + i)}': 4 + i for i in range(26)},
    **{f'Digit{i}': 30 + (i - 1) % 10 for i in range(10)},
    **{f'F{i}': 57 + i for i in range(1, 13)},
    **{f'Numpad{i}': 88 + i for i in range(1, 10)},
    'Numpad0': 98, 'Enter': 40, 'Escape': 41, 'Backspace': 42, 'Tab': 43, 'Space': 44, 'Minus': 45, 'Equal': 46,
    'BracketLeft': 47, 'BracketRight': 48, 'Backslash': 49, 'Semicolon': 51, 'Quote': 52, 'Backquote': 53,
    'Comma': 54, 'Period': 55, 'Slash': 56, 'CapsLock': 57, 'PrintScreen': 70, 'ScrollLock': 71, 'Pause': 72,
    'Insert': 73, 'Home': 74, 'PageUp': 75, 'Delete': 76, 'End': 77, 'PageDown': 78, 'ArrowRight': 79,
    'ArrowLeft': 80, 'ArrowDown': 81, 'ArrowUp': 82, 'NumLock': 83, 'NumpadDivide': 84, 'NumpadMultiply': 85,
    'NumpadSubtract': 86, 'NumpadAdd': 87, 'NumpadEnter': 88, 'NumpadDecimal': 99, 'IntlBackslash': 100,
    'ContextMenu': 101, 'IntlRo': 135, 'IntlYen': 137, 'Convert': 138, 'NonConvert': 139,
    'ControlLeft': 224, 'ShiftLeft': 225, 'AltLeft': 226, 'MetaLeft': 227,
    'ControlRight': 228, 'ShiftRight': 229, 'AltRight': 230, 'MetaRight': 231,
}
# MouseEvent.button -> PeC mouse button (left, right, middle, back, forward).
MOUSE_BUTTONS = {0: 0, 1: 2, 2: 1, 3: 3, 4: 4}
# The Gamepad API's "standard" button index -> PeC button bit. 6 and 7 are the
# triggers, which PeC has as axes.
PAD_BUTTONS = {0: 0, 1: 1, 2: 2, 3: 3, 4: 10, 5: 11, 8: 8, 9: 9, 10: 12, 11: 13, 12: 4, 13: 5, 14: 6, 15: 7}


class InputEncoder:
    """Browser input (JSON objects) to PERIPH messages."""

    def __init__(self):
        self.pads = {}

    def encode(self, message):
        """The PERIPH messages for one browser message; ValueError if it is malformed."""
        try:
            return self._encode(message)
        except (KeyError, TypeError, IndexError, OverflowError) as error:
            raise ValueError(f'bad input message: {error!r}') from None

    def _encode(self, message):
        kind = message['t']
        if kind == 'key':
            usage = KEY_USAGES.get(message['code'])
            return [] if usage is None else [slinkinput.key(usage, message['down'])]
        if kind == 'move':
            out = [slinkinput.mouse_position(int(message['x']), int(message['y']))]
            dx, dy = int(message['dx']), int(message['dy'])
            if dx or dy:
                out.append(slinkinput.mouse_move(dx, dy))
            return out
        if kind == 'button':
            button = MOUSE_BUTTONS.get(message['button'])
            return [] if button is None else [slinkinput.mouse_button(button, message['down'])]
        if kind == 'wheel':
            return [slinkinput.mouse_wheel(int(message['amount']), bool(message.get('horizontal')))]
        if kind == 'pad':
            return self._pad(message)
        if kind == 'reset':
            self.pads.clear()
            return [slinkinput.RESET_ALL]
        raise ValueError(f'unknown input message {kind!r}')

    def _pad(self, message):
        slot = int(message['slot'])
        if not 0 <= slot <= 3:
            raise ValueError('pad slot out of range')
        if not message['connected']:
            return [slinkinput.pad_plug(slot, False)] if self.pads.pop(slot, None) else []
        buttons = message['buttons']  # values 0..1 by standard index
        axes = message['axes']  # -1..1, Y down
        bits = 0
        for index, bit in PAD_BUTTONS.items():
            if index < len(buttons) and buttons[index] >= 0.5:
                bits |= 1 << bit

        def unit(value, low, high):
            return int(max(low, min(1.0, float(value))) * high)

        sticks = [unit(axes[i] if i < len(axes) else 0, -1.0, 32767) for i in range(4)]
        triggers = [unit(buttons[i] if i < len(buttons) else 0, 0.0, 65535) for i in (6, 7)]
        out = []
        if slot not in self.pads:
            out.append(slinkinput.pad_plug(slot, True))
            self.pads[slot] = (0, (0,) * 6)
        words, self.pads[slot] = slinkinput.pad_changes(slot, self.pads[slot], (bits, (*sticks, *triggers)))
        if words:
            out.append(slinkinput.events(words))
        return out


class Files:
    """One file operation at a time. The file port takes a single client, so it
    is released after each operation for slinkfs.py and others."""

    def __init__(self, owner):
        self.owner = owner
        self.lock = threading.Lock()

    @contextlib.contextmanager
    def client(self):
        with self.lock:
            self.owner.require(slink_mode=True)
            port = self.owner.ports()['api']
            deadline = time.monotonic() + 3
            while True:
                try:
                    transport = slinkfs.ApiTransport(port, token_file=self.owner.token_file)
                    break
                except ConnectionError as error:
                    # slinkd may not have seen the previous client close yet.
                    if 'another file client' not in str(error) or time.monotonic() >= deadline:
                        raise
                    time.sleep(0.05)
            try:
                client = slinkfs.Client(transport, name='slink-gui')
            except BaseException:
                transport.close()
                raise
            try:
                yield client
            finally:
                client.close()
