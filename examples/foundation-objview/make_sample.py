"""Writes the sample models for /bin/objview: python make_sample.py OUTDIR

crate.obj  a cube: five faces with a 128x128 PNG texture, the top in a plain Kd colour
torus.obj  a torus without normals or materials (try objview -s)
"""
import math
from pathlib import Path
import struct
import sys
import zlib


def png(width, height, pixel):
    rows = b"".join(b"\0" + bytes(c for x in range(width) for c in pixel(x, y)) for y in range(height))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def crate_pixel(x, y):
    """A framed checker: red above, blue below, so a flipped V shows."""
    if min(x, y, 127 - x, 127 - y) < 8:
        return 240, 220, 80
    shade = 255 if (x // 16 + y // 16) % 2 else 110
    return (shade, 40, 40) if y < 64 else (40, 40, shade)


CRATE_MTL = """newmtl side
Kd 1 1 1
map_Kd crate.png

newmtl top
Kd 0.2 0.8 0.3
"""


def crate():
    lines = ["mtllib crate.mtl"]
    lines += ["v %d %d %d" % (x, y, z) for z in (-1, 1) for y in (-1, 1) for x in (-1, 1)]
    lines += ["vt 0 0", "vt 1 0", "vt 1 1", "vt 0 1"]
    # Counterclockwise seen from outside: +z, -z, +x, -x, -y, then the top (+y).
    sides = [(5, 6, 8, 7), (2, 1, 3, 4), (6, 2, 4, 8), (1, 5, 7, 3), (1, 2, 6, 5)]
    lines.append("usemtl side")
    lines += ["f " + " ".join("%d/%d" % (v, t + 1) for t, v in enumerate(face)) for face in sides]
    lines += ["usemtl top", "f 7 8 4 3"]
    return "\n".join(lines) + "\n"


def torus(around=32, tube=16):
    lines = []
    for i in range(around):
        a = 2 * math.pi * i / around
        for j in range(tube):
            b = 2 * math.pi * j / tube
            r = 1.0 + 0.4 * math.cos(b)
            lines.append("v %.5f %.5f %.5f" % (r * math.cos(a), 0.4 * math.sin(b), r * math.sin(a)))

    def index(i, j):
        return (i % around) * tube + j % tube + 1

    for i in range(around):
        for j in range(tube):
            lines.append("f %d %d %d %d" % (index(i, j), index(i, j + 1), index(i + 1, j + 1), index(i + 1, j)))
    return "\n".join(lines) + "\n"


def write(out):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    files = {"crate.obj": crate().encode(), "crate.mtl": CRATE_MTL.encode(),
             "crate.png": png(128, 128, crate_pixel), "torus.obj": torus().encode()}
    for name, data in files.items():
        (out / name).write_bytes(data)
    return files


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    write(sys.argv[1])
