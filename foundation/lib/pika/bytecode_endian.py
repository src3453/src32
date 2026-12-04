#!/usr/bin/env python3
"""Rewrite PikaPython's embedded bytecode arrays to SRC32's byte order (#210).

The vendored sources carry hand-written bytecode (``PIKA_PYTHON`` blocks) that
the upstream compiler produced on a little-endian host. The VM reads it with
native loads: a u32 instruction size, 4-byte units {u8, u8, u16 const index},
a u32 constant pool size and the pool. SRC32 is big-endian, so the three
integer fields must be stored big-endian. Run this again after updating the
vendored sources; it leaves converted arrays alone.

    python foundation/lib/pika/bytecode_endian.py [--check]
"""
from __future__ import annotations

from pathlib import Path
import re
import sys

VENDOR = Path(__file__).resolve().parent / "vendor" / "pikapython"
ARRAY = re.compile(r"const\s+uint8_t\s+\w+\[\]\s*=\s*\{(.*?)\};", re.S)
TOKEN = re.compile(r"/\*.*?\*/|0x([0-9a-fA-F]{2})", re.S)


def arrays(text: str):
    """(start, end, [(token start, value)]) of every embedded bytecode array."""
    for match in ARRAY.finditer(text):
        if "const pool size" not in match[1]:
            continue
        tokens = [(match.start(1) + t.start(1), int(t[1], 16)) for t in TOKEN.finditer(match[1]) if t[1]]
        yield match.start(), match.end(), tokens


def layout(data: list[int], order: str):
    """The offsets of the integer fields as byte groups, or None if `data` is
    not a bytecode image in this byte order."""
    if len(data) < 8:
        return None
    size = int.from_bytes(bytes(data[:4]), order)
    if size % 4 or 8 + size > len(data):
        return None
    pool = int.from_bytes(bytes(data[4 + size:8 + size]), order)
    if 8 + size + pool != len(data):
        return None
    return [(0, 4), *((at + 2, at + 4) for at in range(4, 4 + size, 4)), (4 + size, 8 + size)]


def convert(text: str, name: str) -> tuple[str, int]:
    """The converted source and the number of arrays that were little-endian."""
    chars = list(text)
    changed = 0
    for start, _, tokens in arrays(text):
        data = [value for _, value in tokens]
        if layout(data, "big") is not None:
            continue
        fields = layout(data, "little")
        if fields is None:
            line = text.count("\n", 0, start) + 1
            raise SystemExit(f"{name}:{line}: not a bytecode array in either byte order")
        for low, high in fields:
            for (position, _), value in zip(tokens[low:high], reversed(data[low:high])):
                chars[position:position + 2] = f"{value:02x}"
        changed += 1
    return "".join(chars), changed


def main(argv=None) -> int:
    check = "--check" in (sys.argv[1:] if argv is None else argv)
    total = found = 0
    for path in sorted(VENDOR.rglob("*.c")):
        text = path.read_bytes().decode("utf-8")
        found += sum(1 for _ in arrays(text))
        new, changed = convert(text, path.name)
        if changed:
            total += changed
            print(f"{path.relative_to(VENDOR).as_posix()}: {changed} little-endian array(s)")
            if not check:
                path.write_bytes(new.encode("utf-8"))
    print(f"{found} embedded bytecode arrays, {total} {'little-endian' if check else 'converted'}")
    return 1 if check and total else 0


if __name__ == "__main__":
    raise SystemExit(main())
