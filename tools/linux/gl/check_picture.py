"""Checks a framebuffer dump (--dump-framebuffer PPM) of `gldemo -t` or `gldemo -s`
against the pixels foundation/tests/gl/test_gl.py expects.

    python check_picture.py screen.ppm [-s]
"""
import sys

BACKGROUND = (0, 0, 64)


def load(path):
    magic, size, _, pixels = open(path, "rb").read().split(b"\n", 3)
    assert magic == b"P6"
    width, height = map(int, size.split())
    return width, height, [tuple(pixels[i:i + 3]) for i in range(0, len(pixels), 3)]


def main():
    shaders = "-s" in sys.argv
    width, height, pixels = load(sys.argv[1])
    failures = []

    def at(x, y):  # GL window coordinates (y up) of the 320x240 dump
        return pixels[(239 - y) * 320 + x]

    def color(x, y, expected, tolerance=12):
        actual = at(x, y)
        if not all(abs(a - e) <= tolerance for a, e in zip(actual, expected)):
            failures.append(f"pixel ({x}, {y}) is {actual}, expected {expected}")

    if (width, height) != (320, 240):
        failures.append(f"size {width}x{height}")
    color(12, 120, BACKGROUND, 0)
    color(40, 160, (255, 0, 0))
    color(80, 170, (255, 0, 0))
    color(120, 130, (0, 255, 0) if shaders else (0, 0, 255))
    color(40, 210, (255, 128, 0), 16)
    color(235, 45, (255, 255, 255))
    color(285, 45, (255, 0, 0))
    color(235, 95, (0, 255, 0))
    if shaders:
        color(285, 95, BACKGROUND)
        for x, red in ((185, 64), (195, 128), (205, 191), (215, 255)):
            color(x, 185, (red, 0, 255), 4)
            color(x, 210, (red, 255, 255), 4)
        if not at(70, 50)[0] > 230 or not at(25, 50)[0] < 40 or not at(25, 50)[2] > 40:
            failures.append(f"lighting {at(70, 50)} {at(25, 50)}")
    else:
        color(170, 40, BACKGROUND)
        color(285, 95, (0, 0, 255))
        color(160, 5, (0, 255, 0))
        color(5, 120, (0, 255, 0))
        color(260, 200, (255, 255, 255))
        inside = {at(x, y) for x in range(155, 225, 3) for y in range(135, 205, 3)}
        if len(inside - {BACKGROUND}) < 3:
            failures.append("the lit cube has fewer than 3 shades")
        for x, y in ((146, 170), (234, 170), (190, 126), (190, 214)):
            color(x, y, BACKGROUND, 0)
    for line in failures:
        print("FAIL", line)
    print("PASSED" if not failures else f"{len(failures)} FAILURES")
    return bool(failures)


sys.exit(main())
