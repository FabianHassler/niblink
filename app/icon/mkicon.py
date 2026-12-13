"""mkicon.py: the niblink icon (a calculator, a computer, a two-way link) as a 1024x1024 PNG.
Standard library only; shapes = rounded rectangles and triangles, 4x4 supersampled.
usage: python3 mkicon.py OUT.png [SIZE]   (SIZE: a 1024 divisor, the image averaged down; the
About window's copy is 256)"""
import struct, sys, zlib

N, SS = 1024, 4
img = [[(0, 0, 0, 0)] * N for _ in range(N)]


def rrect_cov(x0, y0, x1, y1, r):
    def inside(x, y):
        if x < x0 or x > x1 or y < y0 or y > y1:
            return False
        cx = x0 + r if x < x0 + r else x1 - r if x > x1 - r else x
        cy = y0 + r if y < y0 + r else y1 - r if y > y1 - r else y
        return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
    return (x0, y0, x1, y1), inside


def tri_cov(a, b, c):
    def side(p, q, x, y):
        return (q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])
    s = 1 if side(a, b, *c) > 0 else -1

    def inside(x, y):
        return s * side(a, b, x, y) >= 0 and s * side(b, c, x, y) >= 0 and s * side(c, a, x, y) >= 0
    xs, ys = (a[0], b[0], c[0]), (a[1], b[1], c[1])
    return (min(xs), min(ys), max(xs), max(ys)), inside


def paint(shape, col, grad=None):
    (x0, y0, x1, y1), inside = shape
    for py in range(max(0, int(y0)), min(N, int(y1) + 2)):
        for px in range(max(0, int(x0)), min(N, int(x1) + 2)):
            k = sum(inside(px + (i + .5) / SS, py + (j + .5) / SS) for i in range(SS) for j in range(SS))
            if not k:
                continue
            a = k / (SS * SS)
            c = col
            if grad:                                    # vertical gradient col -> grad
                t = (py - y0) / max(1, y1 - y0)
                c = tuple(round(col[i] + (grad[i] - col[i]) * t) for i in range(3))
            r, g, b, al = img[py][px]
            na = a + al / 255 * (1 - a)
            mix = lambda s, d: round((s * a + d * al / 255 * (1 - a)) / na) if na else 0
            img[py][px] = (mix(c[0], r), mix(c[1], g), mix(c[2], b), round(na * 255))


# background: macOS icon grid (824 of 1024, radius ~185)
paint(rrect_cov(100, 100, 924, 924, 185), (52, 64, 84), (28, 34, 46))
# calculator (left)
paint(rrect_cov(170, 250, 430, 790, 36), (196, 200, 206))
paint(rrect_cov(196, 280, 404, 400, 14), (120, 140, 110))          # LCD
for i in range(4):                                                 # LCD text rows
    paint(rrect_cov(212, 298 + 24 * i, 212 + (170 - 40 * (i % 2)), 310 + 24 * i, 3), (60, 72, 56))
for r in range(6):
    for c in range(4):
        x, y = 200 + c * 52, 428 + r * 58
        paint(rrect_cov(x, y, x + 40, y + 40, 8), (70, 76, 88) if r else (110, 160, 210))
# computer (right): screen, stand, foot
paint(rrect_cov(560, 300, 870, 560, 26), (196, 200, 206))
paint(rrect_cov(582, 322, 848, 538, 10), (30, 40, 56))
for i in range(5):
    paint(rrect_cov(604, 344 + 34 * i, 604 + (210 - 50 * (i % 3)), 360 + 34 * i, 4), (90, 200, 120))
paint(rrect_cov(690, 560, 740, 640, 6), (160, 164, 172))
paint(rrect_cov(620, 636, 810, 664, 12), (160, 164, 172))
# the link: two arrows
G = (90, 210, 120)
paint(rrect_cov(446, 398, 506, 426, 10), G)
paint(tri_cov((548, 412), (496, 374), (496, 450)), G)
paint(rrect_cov(486, 494, 546, 522, 10), (110, 160, 210))
paint(tri_cov((444, 508), (496, 470), (496, 546)), (110, 160, 210))


def shrink(size):
    """img averaged down to size x size (alpha weighted: no dark fringes at the edges)"""
    global img, N
    f, out = N // size, []
    for y in range(size):
        row = []
        for x in range(size):
            r = g = b = a = 0
            for yy in range(y * f, y * f + f):
                for p in img[yy][x * f:x * f + f]:
                    r += p[0] * p[3]; g += p[1] * p[3]; b += p[2] * p[3]; a += p[3]
            row.append((r // a, g // a, b // a, a // (f * f)) if a else (0, 0, 0, 0))
        out.append(row)
    img, N = out, size


def png(path):
    raw = b''.join(b'\0' + bytes(v for p in row for v in p) for row in img)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', N, N, 8, 6, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


if len(sys.argv) > 2:
    shrink(int(sys.argv[2]))
png(sys.argv[1])
