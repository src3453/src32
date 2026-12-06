"""SGC command cases for the RTL cycle measurement: (label, [FIFO words])."""
def w(code, *coords):
    return [code << 24] + [c & 0xffff for c in coords]
def color(i=1): return [0x01000000 | i]

def cases():
    out = []
    def add(label, *cmds, **meta):
        words = []
        for c in cmds: words += c
        out.append((label, meta, words))
    add('setcolor', color(3))
    add('nop', [0xff000000])
    add('screen_fill', color(), w(0x14))
    for s in (1, 2, 4, 8, 16, 32, 64, 128, 256):
        add(f'rect_{s}x{s}', color(), w(0x11, 10, 10, 10+s, 10+s), area=s*s)
    add('rect_300x20', color(), w(0x11, 0, 0, 300, 20), area=6000)
    for n in (8, 32, 128, 300):
        add(f'line_h{n}', color(), w(0x10, 0, 5, n, 5), length=n)
        add(f'line_d{n}', color(), w(0x10, 0, 0, n*3//4, n*3//4), length=n*3//4)
    for s in (4, 8, 16, 32, 64, 128, 200):
        add(f'tri_{s}', color(), w(0x12, 10, 10, 10+s, 10, 10, 10+s), bbox=(s+1)*(s+1), area=s*s//2)
        add(f'tri_thin_{s}', color(), w(0x12, 10, 10, 10+s, 11, 10+s, 10), bbox=(s+1)*2)
    add('tri_offscreen', color(), w(0x12, -50, -50, -20, -50, -50, -20))
    add('glyph', color(), w(0x13, 0x41, 20, 20))
    for r in (2, 4, 8, 16, 32, 64, 100):
        add(f'ellipse_{r}', color(), w(0x15, 160, 120, r, r), bbox=(2*r+1)**2)
        add(f'fillellipse_{r}', color(), w(0x16, 160, 120, r, r), bbox=(2*r+1)**2)
    # Clipping, degenerate and invalid forms (the cost model must predict these).
    add('rect_offscreen', color(), w(0x11, 400, 10, 450, 60))
    add('rect_clip_left', color(), w(0x11, -30, -30, 40, 40))
    add('rect_clip_right', color(), w(0x11, 300, 200, 400, 300))
    add('line_offscreen_long', color(), w(0x10, -200, -200, -10, -20))
    add('line_clipped', color(), w(0x10, -50, 100, 400, 140))
    add('line_steep', color(), w(0x10, 100, 0, 110, 239))
    add('tri_clip_corner', color(), w(0x12, -40, -40, 60, -10, -10, 80))
    add('tri_clip_big', color(), w(0x12, -300, -300, 700, -200, 100, 600))
    add('tri_degenerate', color(), w(0x12, 10, 10, 20, 20, 30, 30))
    add('rect_invalid', color(), w(0x11, 50, 50, 40, 60))
    add('ellipse_offscreen', color(), w(0x15, -200, -200, 20, 20))
    add('ellipse_clip', color(), w(0x15, 10, 10, 40, 30))
    add('fillellipse_clip', color(), w(0x16, 300, 230, 40, 30))
    add('ellipse_point', color(), w(0x15, 100, 100, 0, 0))
    add('glyph_edge', color(), w(0x13, 0x3042, 310, 235))
    add('multi_rect_x8', color(), *[w(0x11, 10, 10, 20, 20)]*8)
    add('ellipse_wide', color(), w(0x15, 160, 120, 100, 4), bbox=201*9)
    return out
