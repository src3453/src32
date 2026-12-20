"""Checks a --dump-framebuffer PPM of sgctest. Usage: python check_picture.py screen.ppm"""
import sys

magic, size, _, data = open(sys.argv[1], "rb").read().split(b"\n", 3)
assert magic == b"P6"
width, height = map(int, size.split())
px = lambda x, y: tuple(data[(y * width + x) * 3:(y * width + x) * 3 + 3])
checks = {
    "rect (red)": ((40, 35), (255, 0, 0)),
    "line (green)": ((100, 239), (0, 255, 0)),
    "triangle (yellow)": ((150, 90), (255, 255, 0)),
    "ellipse (blue)": ((60, 150), (0, 0, 255)),
    "sprite, scale 2 (magenta)": ((208, 158), (255, 0, 255)),
    "outside the sprite": ((216, 166), None),
}
bad = []
for name, (pt, want) in checks.items():
    got = px(*pt)
    if want is None:
        ok = got != (255, 0, 255)
    else:
        ok = got == want
    if not ok:
        bad.append(f"{name} at {pt}: {got}, expected {want}")
glyph = sum(px(x, y) == (255, 255, 255) for y in range(30, 70) for x in range(235, 260))
if not glyph:
    bad.append("glyph: no white pixels")
if (width, height) != (320, 240):
    bad.append(f"size {width}x{height}")
print("\n".join("FAIL " + b for b in bad) or "PASSED")
sys.exit(bool(bad))
