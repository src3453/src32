"""Writes the advge sample game (main.adv and its .aim images, drawn here) into a directory.

    python foundation/lib/advge/demo/make_demo.py OUT_DIR

foundation/boot/build.py puts it at /usr/share/advge/demo. The images are flat shapes on bands of the
fixed palette, so they compress well and need neither Pillow nor time."""
import importlib.util
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
_spec = importlib.util.spec_from_file_location("aimg", ROOT / "tools/advge/aimg.py")
aimg = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(aimg)
index = aimg.index


class Canvas:
    def __init__(self, width, height, fill=0):
        self.width, self.height = width, height
        self.px = bytearray([fill]) * (width * height)

    def span(self, y, x0, x1, color):
        if 0 <= y < self.height:
            x0, x1 = max(0, x0), min(self.width, x1)
            if x1 > x0:
                self.px[y * self.width + x0:y * self.width + x1] = bytes((color,)) * (x1 - x0)

    def rect(self, x, y, w, h, color):
        for row in range(y, y + h):
            self.span(row, x, x + w, color)

    def ellipse(self, cx, cy, rx, ry, color):
        for row in range(cy - ry, cy + ry + 1):
            d = 1 - ((row - cy) / ry) ** 2
            if d >= 0:
                half = int(rx * d ** 0.5)
                self.span(row, cx - half, cx + half + 1, color)

    def trapezoid(self, y0, y1, top, bottom, cx, color):
        for row in range(y0, y1):
            t = (row - y0) / max(1, y1 - y0 - 1)
            half = int(top + (bottom - top) * t) // 2
            self.span(row, cx - half, cx + half, color)

    def bands(self, y0, y1, top, bottom):
        """Vertical gradient from RGB top to bottom, one palette color per row."""
        for row in range(y0, y1):
            t = (row - y0) / max(1, y1 - y0 - 1)
            rgb = [round(a + (b - a) * t) for a, b in zip(top, bottom)]
            self.span(row, 0, self.width, index(*rgb))


def sky():
    c = Canvas(640, 480)
    c.bands(0, 340, (40, 90, 200), (190, 220, 255))
    c.bands(340, 480, (90, 170, 70), (40, 110, 40))
    c.ellipse(520, 90, 40, 40, index(255, 255, 200))
    for x, y in ((120, 110), (300, 70), (420, 160)):
        c.ellipse(x, y, 60, 18, index(255, 255, 255))
    return c


def room():
    c = Canvas(640, 480)
    c.bands(0, 360, (230, 210, 170), (200, 170, 130))
    c.bands(360, 480, (130, 90, 60), (90, 60, 40))
    c.rect(400, 60, 180, 140, index(150, 200, 255))  # window
    c.rect(400, 128, 180, 4, index(110, 80, 60))
    c.rect(488, 60, 4, 140, index(110, 80, 60))
    c.rect(60, 250, 200, 110, index(160, 110, 70))   # desk
    return c


def mio(sad):
    c = Canvas(220, 400)
    hair, skin, dress = index(110, 60, 40), index(255, 220, 190), index(230, 110, 150)
    c.trapezoid(170, 400, 70, 200, 110, dress)          # body
    c.ellipse(110, 110, 78, 86, hair)                   # hair
    c.ellipse(110, 120, 62, 66, skin)                   # face
    c.rect(48, 60, 124, 30, hair)                       # fringe
    eye = index(40, 40, 80)
    for x in (85, 135):
        if sad:
            c.rect(x - 9, 120, 18, 4, eye)
        else:
            c.ellipse(x, 120, 7, 10, eye)
    mouth = index(200, 60, 80)
    if sad:  # a frown: narrow at the top
        c.trapezoid(158, 166, 12, 32, 110, mouth)
    else:    # a smile: wide at the top
        c.trapezoid(154, 164, 36, 12, 110, mouth)
    return c


def build(out):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(HERE / "main.adv", out / "main.adv")
    for name, canvas, key in (("sky", sky(), False), ("room", room(), False),
                              ("mio_smile", mio(False), True), ("mio_sad", mio(True), True)):
        (out / f"{name}.aim").write_bytes(aimg.encode(canvas.width, canvas.height, bytes(canvas.px), key))
    return out


if __name__ == "__main__":
    print(build(sys.argv[1] if len(sys.argv) > 1 else "advge-demo"))
