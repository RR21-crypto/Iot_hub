"""Draw the Ridge wallpaper and the app icons.

Usage: python tools/make_ridge_assets.py        (Python + Pillow)

Writes components/hub_ui/ridge/{dawn,night}_{wall,near,mid,far}.z: RGB888, each row stored as the
difference to the row above, then zlib. "wall" is 480x480; the others are blurred copies for the
glass (240x240, 240x240, 120x120). ridge.c unpacks them and draws the glass.
Writes components/app_*/icon_*.bin: 58x58 ARGB8888 (LVGL byte order B, G, R, A).
"""
import math
import os
import zlib
from PIL import Image, ImageDraw, ImageFilter

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "components")
N = 480

DAWN = {
    "sky": [(0, "a9c8d5"), (.3, "d3e0df"), (.5, "f3e2cb"), (.62, "f5d9bb"), (1, "f5d9bb")],
    "glow": ("ffcd8c", .62),
    "sun": ("fffaf0", 19, 312, 258),
    "ridges": ["b4cbd0", "98b8c1", "6d98a4", "3f6d7a", "234b58"],
}
NIGHT = {
    "sky": [(0, "0b1721"), (.35, "142b38"), (.56, "33505b"), (.64, "5d5f5e"), (1, "5d5f5e")],
    "glow": ("ffbe8c", .13),
    "sun": ("e9eee9", 11, 312, 170),
    "ridges": ["223d49", "1a313c", "13262f", "0c1a21", "071116"],
}
BASE = [330, 344, 374, 404, 440]


def rgb(h):
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def mix(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def ridge_y(i, u):
    if i == 0:
        a = abs(u - 150)
        return BASE[0] - 104 * math.exp(-(a / 78) ** 1.15) + (5 - a * .4 if a < 9 else 0) - 10 * math.sin(u / 90)
    return (BASE[i] - (15 + i * 2) * math.sin(u / (74 - i * 5) + i * 2.1) - 8 * math.sin(u / 29 + i * 1.7)
            - 3.5 * math.sin(u / 11.3 + i * 4) - 1.5 * math.sin(u / 5.1 + i))


def wallpaper(look):
    sky = []
    for y in range(N):
        t = y / N
        for (a, ca), (b, cb) in zip(look["sky"], look["sky"][1:]):
            if a <= t <= b:
                sky.append(mix(rgb(ca), rgb(cb), (t - a) / (b - a)))
                break
    glow, alpha = rgb(look["glow"][0]), look["glow"][1]
    sun, sr, sx, sy = look["sun"]
    sun = rgb(sun)
    cols = [rgb(c) for c in look["ridges"]]
    out = bytearray()
    ys = [[ridge_y(i, x + .5) for x in range(N)] for i in range(5)]
    for y in range(N):
        for x in range(N):
            d = math.hypot(x + .5 - sx, y + .5 - sy)
            c = mix(sky[y], glow, alpha * max(0, 1 - d / 250))
            c = mix(c, sun, min(1, max(0, sr + .5 - d)))
            for i in range(5):
                cover = min(1, max(0, y + 1 - ys[i][x]))
                if cover:
                    top = BASE[i] - (26 if i else 100)
                    t = min(1, max(0, (y + .5 - top) / (BASE[i] + 62 - top)))
                    end = cols[max(0, i - 1)] if i < 4 else cols[i]
                    c = mix(c, mix(cols[i], end, t), cover)
            out += bytes(int(v + .5) for v in c)
    return Image.frombytes("RGB", (N, N), bytes(out))


def blur(im, r):
    for _ in range(3):
        im = im.filter(ImageFilter.BoxBlur(r))
    return im


def pack(im, name):
    w, h = im.size
    raw, row = im.tobytes(), w * 3
    diff = bytearray(raw[:row])
    for i in range(row, len(raw)):
        diff.append((raw[i] - raw[i - row]) & 255)
    z = zlib.compress(bytes(diff), 9)
    with open(os.path.join(ROOT, "hub_ui", "ridge", name + ".z"), "wb") as f:
        f.write(z)
    print(f"{name}: {len(raw)} -> {len(z)} bytes")


# ---------- app icons: 48x48 drawing units, a translucent back layer and a solid front layer ----------

IC, SS = 58, 8
K = IC * SS / 48


class Pen:
    def __init__(self):
        self.im = Image.new("RGBA", (IC * SS, IC * SS))

    def _layer(self, draw, color, opa):
        m = Image.new("L", self.im.size)
        draw(ImageDraw.Draw(m))
        m = m.point(lambda v: int(v * opa))
        top = Image.new("RGBA", self.im.size, color + (0,))
        top.putalpha(m)
        self.im = Image.alpha_composite(self.im, top)

    def circle(self, x, y, r, color=(255, 255, 255), opa=1.0):
        self._layer(lambda d: d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], fill=255), color, opa)

    def rect(self, x, y, w, h, r, opa=1.0):
        self._layer(lambda d: d.rounded_rectangle([x * K, y * K, (x + w) * K, (y + h) * K], r * K, fill=255),
                    (255, 255, 255), opa)

    def poly(self, pts, opa=1.0):
        self._layer(lambda d: d.polygon([(x * K, y * K) for x, y in pts], fill=255), (255, 255, 255), opa)

    def line(self, pts, w=3.0, opa=1.0):
        def draw(d):
            d.line([(x * K, y * K) for x, y in pts], fill=255, width=round(w * K), joint="curve")
            for x, y in pts:
                d.ellipse([(x - w / 2) * K, (y - w / 2) * K, (x + w / 2) * K, (y + w / 2) * K], fill=255)
        self._layer(draw, (255, 255, 255), opa)

    def cut(self, draw):
        a = self.im.getchannel("A")
        draw(ImageDraw.Draw(a))
        self.im.putalpha(a)

    def save(self, app, name):
        im = self.im.resize((IC, IC), Image.LANCZOS)
        r, g, b, a = im.split()
        with open(os.path.join(ROOT, "app_" + app, f"icon_{name}.bin"), "wb") as f:
            f.write(Image.merge("RGBA", (b, g, r, a)).tobytes())


def icons():
    p = Pen()
    p.circle(24, 24, 18, opa=.2)
    for x, y in ((24, 10), (38, 24), (24, 38), (10, 24)):
        p.circle(x, y, 1.4)
    p.line([(24, 14.5), (24, 24), (31.5, 29)])
    p.circle(24, 24, 2.3)
    p.save("watch", "clock")

    p = Pen()
    p.circle(30.5, 17.5, 8.5, (255, 213, 138))

    def cloud(d):
        for x, y, r in ((15.5, 30, 8), (25, 25.5, 10.5), (34.5, 31.3, 6.8)):
            d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], fill=255)
        d.rectangle([15.5 * K, 27 * K, 34.5 * K, 38 * K], fill=255)
    p._layer(cloud, (255, 255, 255), .94)
    p.save("weather", "weather")

    p = Pen()
    p.rect(13, 7.5, 28, 26, 6, .38)
    p.rect(7, 14, 29, 27, 6)

    def hole(d):
        d.polygon([(x * K, y * K) for x, y in ((10, 36), (17.5, 26), (23, 32.5), (26.5, 28.5), (33, 36))], fill=0)
        d.ellipse([25.8 * K, 18.8 * K, 31.2 * K, 24.2 * K], fill=0)
    p.cut(hole)
    p.save("gallery", "gallery")

    p = Pen()
    p.rect(9, 7, 27, 34, 6, .3)
    p.line([(15.5, 16), (28.5, 16)])
    p.line([(15.5, 23.5), (24.5, 23.5)])
    p.poly([(22, 38.5), (23.3, 32.9), (36.8, 19.4), (41.1, 23.7), (27.6, 37.2)])
    p.circle(39, 21.5, 3)
    p.save("notes", "notes")

    p = Pen()
    p.line([(8, 16), (40, 16)], opa=.5)
    p.line([(8, 32), (40, 32)], opa=.5)
    p.circle(31, 16, 5.6)
    p.circle(17, 32, 5.6)
    p.save("settings", "settings")

    p = Pen()
    for row in range(2):
        for col in range(3):
            opa = 1.0 if (row == 0 and col == 1) or (row == 1 and col == 0) else 0.45
            p.rect(8 + col * 11.5, 13 + row * 12, 9, 9.5, 2.5, opa=opa)
    p.save("deck", "deck")

    p = Pen()
    p.rect(9, 15, 30, 24, 6, .35)
    p.line([(16, 15), (16, 11), (32, 11), (32, 15)], w=2.8, opa=.85)
    p.line([(24, 19), (24, 30)], w=3.2)
    p.line([(18.5, 25.5), (24, 31), (29.5, 25.5)], w=3.2)
    p.line([(16, 35), (32, 35)], w=2.6, opa=.9)
    p.save("store", "store")

    p = Pen()
    p.rect(7, 10, 15, 8, 3, .45)
    p.rect(7, 14, 34, 24, 5, .38)
    p.rect(7, 18.5, 34, 20.5, 5, .96)
    p.save("files", "files")


if __name__ == "__main__":
    for prefix, look in (("dawn", DAWN), ("night", NIGHT)):
        wall = wallpaper(look)
        pack(wall, f"{prefix}_wall")
        pack(blur(wall, 3).resize((240, 240), Image.BOX), f"{prefix}_near")
        pack(blur(wall, 11).resize((240, 240), Image.BOX), f"{prefix}_mid")
        pack(blur(wall, 24).resize((120, 120), Image.BOX), f"{prefix}_far")
    icons()
