"""A tiny TrueType font for the tests of the display server's TrueType text."""


def make_test_ttf():
    """A TrueType font with three glyphs, 1000 units per em, ascent 800 and descent 200 (a 16 px font has a
    scale of 0.016): .notdef (empty), U+0041 'A' = the square (0,0)-(800,800), advance 900, and U+00E9 = the
    rectangle (100,0)-(500,400), advance 700. Solid rectangles make every pixel's coverage known."""
    import struct

    def glyph(x0, y0, x1, y1):
        pts = [(x0, y0), (x0, y1), (x1, y1), (x1, y0)]  # clockwise
        out = struct.pack('>hhhhh', 1, x0, y0, x1, y1) + struct.pack('>HH', 3, 0) + bytes([1] * 4)
        px = py = 0
        for x, y in pts:
            out += struct.pack('>h', x - px); px = x
        for x, y in pts:
            out += struct.pack('>h', y - py); py = y
        return out + bytes(len(out) % 2)

    glyphs = [b'', glyph(0, 0, 800, 800), glyph(100, 0, 500, 400)]
    advances = [500, 900, 700]
    loca, glyf = [], b''
    for g in glyphs:
        loca.append(len(glyf) // 2)
        glyf += g
    loca.append(len(glyf) // 2)
    head = struct.pack('>IIIIHHqqhhhhHHhhh', 0x00010000, 0, 0, 0x5F0F3CF5, 0, 1000, 0, 0, 0, 0, 900, 800, 0, 8, 2, 0, 0)
    hhea = struct.pack('>IhhhHhhhhhhhhhhhH', 0x00010000, 800, -200, 0, 900, 0, 0, 900, 1, 0, 0, 0, 0, 0, 0, 0, 3)
    maxp = struct.pack('>IH', 0x00005000, 3)
    hmtx = b''.join(struct.pack('>Hh', a, 0) for a in advances)
    segs = [(0x41, 0x41, 1), (0xE9, 0xE9, 2), (0xFFFF, 0xFFFF, 0)]
    n = len(segs)
    sub = struct.pack('>HHHHHHH', 4, 16 + 8 * n, 0, 2 * n, 2 * 2, 1, 2 * n - 4)
    sub += b''.join(struct.pack('>H', e) for _, e, _ in segs) + struct.pack('>H', 0)
    sub += b''.join(struct.pack('>H', st) for st, _, _ in segs)
    sub += b''.join(struct.pack('>H', ((g - st) & 0xFFFF) if st != 0xFFFF else 1) for st, _, g in segs)
    sub += bytes(2 * n)
    cmap = struct.pack('>HHHHI', 0, 1, 3, 1, 12) + sub
    tables = {b'cmap': cmap, b'glyf': glyf, b'head': head, b'hhea': hhea, b'hmtx': hmtx,
              b'loca': b''.join(struct.pack('>H', v) for v in loca), b'maxp': maxp}
    out = struct.pack('>IHHHH', 0x00010000, len(tables), 64, 2, 16)
    offset = 12 + 16 * len(tables)
    body = b''
    for tag in sorted(tables):
        data = tables[tag]
        out += tag + struct.pack('>III', 0, offset + len(body), len(data))
        body += data + bytes(-len(data) % 4)
    return out + body
