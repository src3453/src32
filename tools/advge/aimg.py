"""advge images (.aim, doc/spec_Foundation_advge.md §7): the fixed palette, the encoder and a PNG converter.

    python tools/advge/aimg.py IN.png OUT.aim [--no-dither]

An .aim is a 12-byte header ("AIM1", u16 width, u16 height, u8 flags, u8 encoding, u16 0; big-endian)
and width x height CLUT indices, row by row, raw (encoding 0) or as one PackBits stream (encoding 1).
Pixels use the fixed image palette 16 + r * 40 + g * 5 + b (r 0..5, g 0..7, b 0..4); index 0 is
transparent when flags bit 0 is set (pixels with alpha below 128). Images are at most 640x480.
"""
import argparse
from pathlib import Path
import struct
import sys

MAGIC = b"AIM1"
FLAG_KEY = 1
IMAGE_BASE = 16
LEVELS = (6, 8, 5)
MAX_W, MAX_H = 640, 480
# 4x4 Bayer matrix, 0..15
BAYER = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)


def palette():
    """The RGB of CLUT 16..255 (the engine writes the same values)."""
    out = []
    for r in range(6):
        for g in range(8):
            for b in range(5):
                out.append((r * 255 // 5, g * 255 // 7, b * 255 // 4))
    return out


def index(r, g, b):
    """The nearest palette index of an RGB color."""
    return IMAGE_BASE + round(r * 5 / 255) * 40 + round(g * 7 / 255) * 5 + round(b * 4 / 255)


def _level(v, n, threshold):
    """v (0..255) on n levels, ordered dithering with threshold in [0, 1)."""
    x = v * (n - 1) / 255
    low = int(x)
    return min(n - 1, low + (1 if x - low > threshold else 0))


def quantize(width, height, rgba, dither=True):
    """RGBA bytes -> (indices, transparent). Alpha below 128 becomes index 0."""
    out = bytearray(width * height)
    transparent = False
    for y in range(height):
        row = y * width
        for x in range(width):
            p = (row + x) * 4
            r, g, b, a = rgba[p], rgba[p + 1], rgba[p + 2], rgba[p + 3]
            if a < 128:
                transparent = True
                continue
            t = (BAYER[(y & 3) * 4 + (x & 3)] + 0.5) / 16 if dither else 0.5
            out[row + x] = IMAGE_BASE + _level(r, 6, t) * 40 + _level(g, 8, t) * 5 + _level(b, 5, t)
    return bytes(out), transparent


def packbits(data):
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        run = 1
        while i + run < n and run < 128 and data[i + run] == data[i]:
            run += 1
        if run >= 2:
            out += bytes((257 - run, data[i]))
            i += run
            continue
        start = i
        i += 1
        while i < n and i - start < 128 and not (i + 1 < n and data[i] == data[i + 1]):
            i += 1
        out.append(i - start - 1)
        out += data[start:i]
    return bytes(out)


def unpackbits(data, size):
    out = bytearray()
    i = 0
    while len(out) < size:
        n = data[i]
        i += 1
        if n < 128:
            out += data[i:i + n + 1]
            i += n + 1
        elif n != 128:
            out += bytes((data[i],)) * (257 - n)
            i += 1
    return bytes(out[:size])


def encode(width, height, pixels, transparent=False, packed=True):
    if not (1 <= width <= MAX_W and 1 <= height <= MAX_H) or len(pixels) != width * height:
        raise ValueError(f"bad image size {width}x{height}")
    body = packbits(pixels) if packed else bytes(pixels)
    return MAGIC + struct.pack(">HHBBH", width, height, FLAG_KEY if transparent else 0, 1 if packed else 0, 0) + body


def decode(data):
    """(width, height, transparent, pixels)."""
    if data[:4] != MAGIC:
        raise ValueError("not an advge image")
    width, height, flags, encoding, _ = struct.unpack(">HHBBH", data[4:12])
    pixels = unpackbits(data[12:], width * height) if encoding == 1 else data[12:12 + width * height]
    return width, height, bool(flags & FLAG_KEY), pixels


def convert(source, dither=True):
    from PIL import Image  # Pillow, only for the converter
    image = Image.open(source).convert("RGBA")
    if image.width > MAX_W or image.height > MAX_H:
        raise ValueError(f"{source}: {image.width}x{image.height} is larger than {MAX_W}x{MAX_H}")
    pixels, transparent = quantize(image.width, image.height, image.tobytes(), dither)
    return encode(image.width, image.height, pixels, transparent)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--no-dither", action="store_true")
    args = parser.parse_args(argv)
    try:
        args.output.write_bytes(convert(args.source, not args.no_dither))
    except (OSError, ValueError) as error:
        print(f"aimg: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
