"""Draw the pixel art of the farm game (Tani Santuy) and write it as C arrays.

Usage: python make_farm_art.py   (needs Pillow: it reads the Kenney tile sheets)
Writes main/apps/games/farm/farm_art.c/.h and tools/farm_art_preview.png.

Two kinds of pictures:
  pix  16x16 (or bigger) RGB565 at 1x, transparent pixels = FARM_KEY (magenta). The game copies
       them 2x enlarged into its background canvas (ground, buildings, crops).
  img  LVGL images, ARGB8888, already 2x enlarged (player, icons). Shown as lv_image objects.
Ground, trees, fences and buildings use Kenney's CC0 tile packs (tools/assets/kenney); the
farmer, crops, icons and a few small things are drawn here with code in the same style.
"""
import os
import random
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "main", "apps", "games", "farm")
KEY = 0xF81F
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from farm_portraits import portraits  # noqa: E402

# ---------------------------------------------------------------- drawing helpers


def new(w=16, h=16):
    return [[None] * w for _ in range(h)]


def size(c):
    return len(c[0]), len(c)


def p(c, x, y, col):
    w, h = size(c)
    if 0 <= x < w and 0 <= y < h and col is not None:
        c[y][x] = col


def rect(c, x, y, w, h, col):
    for j in range(y, y + h):
        for i in range(x, x + w):
            p(c, i, j, col)


def disc(c, cx, cy, r, col):
    w, h = size(c)
    for y in range(h):
        for x in range(w):
            if (x - cx) ** 2 + (y - cy) ** 2 <= r * r:
                c[y][x] = col


def ellipse(c, cx, cy, rx, ry, col):
    w, h = size(c)
    for y in range(h):
        for x in range(w):
            if ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1.0:
                c[y][x] = col


def grid(rows, pal, c=None, ox=0, oy=0):
    if c is None:
        c = new(len(rows[0]), len(rows))
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch != ".":
                p(c, ox + x, oy + y, pal[ch])
    return c


def outline(c, col):
    w, h = size(c)
    out = [row[:] for row in c]
    for y in range(h):
        for x in range(w):
            if c[y][x] is None:
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < w and 0 <= ny < h and c[ny][nx] is not None and c[ny][nx] != col:
                        out[y][x] = col
                        break
    return out


def mirror(c):
    return [row[::-1] for row in c]


def speckle(c, n, cols, seed):
    rnd = random.Random(seed)
    w, h = size(c)
    for _ in range(n):
        p(c, rnd.randrange(w), rnd.randrange(h), rnd.choice(cols))


def fill(col, w=16, h=16):
    c = new(w, h)
    rect(c, 0, 0, w, h, col)
    return c


def scale(c, f):
    w, h = size(c)
    return [[c[y // f][x // f] for x in range(w * f)] for y in range(h * f)]


# ---------------------------------------------------------------- palette

INK = (44, 34, 30)
GRASS, GRASS_D, GRASS_L = (95, 174, 74), (78, 154, 60), (124, 198, 92)
PATH, PATH_D, PATH_L = (204, 166, 110), (180, 140, 88), (222, 188, 132)
FIELD, FIELD_D, FIELD_L = (170, 132, 84), (148, 112, 68), (190, 152, 100)
TILL, TILL_D, TILL_L = (138, 92, 56), (110, 72, 44), (158, 110, 70)
WET, WET_D, WET_L = (92, 62, 42), (72, 48, 32), (112, 80, 56)
WATER, WATER_D, WATER_L = (64, 144, 214), (48, 116, 186), (126, 190, 242)
WOOD, WOOD_D, WOOD_L = (160, 110, 62), (118, 78, 44), (190, 140, 84)
LEAF, LEAF_D, LEAF_L = (72, 160, 64), (44, 112, 46), (118, 204, 96)
RED, RED_D = (214, 52, 44), (160, 30, 30)
YELLOW, YELLOW_D = (246, 206, 64), (206, 160, 30)
METAL, METAL_D = (204, 210, 220), (130, 138, 156)
SKIN, SKIN_D = (242, 198, 152), (214, 164, 118)

# ---------------------------------------------------------------- ground tiles (opaque)


def grass(seed):
    c = fill(GRASS)
    speckle(c, 14, [GRASS_D, GRASS_D, GRASS_L], seed)
    rnd = random.Random(seed + 100)
    for _ in range(2):      # little tufts
        x, y = rnd.randrange(1, 14), rnd.randrange(2, 15)
        p(c, x, y, GRASS_D), p(c, x + 1, y - 1, GRASS_D), p(c, x + 2, y, GRASS_D)
    return c


def path():
    c = fill(PATH)
    speckle(c, 16, [PATH_D, PATH_L, PATH_D], 7)
    return c


def field():
    c = fill(FIELD)
    speckle(c, 14, [FIELD_D, FIELD_L], 11)
    rnd = random.Random(12)
    for _ in range(3):      # weeds: this ground still has to be dug
        x, y = rnd.randrange(1, 14), rnd.randrange(2, 15)
        p(c, x, y, GRASS_D), p(c, x + 1, y - 1, GRASS), p(c, x + 2, y, GRASS_D)
    return c


def tilled(base, dark, light):
    c = fill(base)
    for y in (3, 7, 11, 15):     # furrows
        rect(c, 1, y, 14, 1, dark)
        rect(c, 1, y - 1, 14, 1, light)
    for x in (0, 15):
        rect(c, x, 0, 1, 16, dark)
    rect(c, 0, 0, 16, 1, dark)
    return c


def water(seed):
    c = fill(WATER)
    rnd = random.Random(seed)
    for _ in range(3):
        x, y = rnd.randrange(1, 11), rnd.randrange(2, 14)
        rect(c, x, y, 4, 1, WATER_L)
        p(c, x + 1, y + 1, WATER_D)
    return c


# ---------------------------------------------------------------- objects (transparent)


def tree():
    c = new()
    ellipse(c, 8, 14.5, 6, 1.6, (63, 130, 52))        # shadow on the grass
    rect(c, 6, 10, 4, 5, (107, 68, 38))
    rect(c, 6, 10, 1, 5, (134, 88, 50))
    disc(c, 7.5, 6, 6.5, (40, 112, 46))
    disc(c, 7.5, 6, 5.6, (50, 132, 54))
    disc(c, 6, 4.5, 3.2, (72, 164, 70))
    p(c, 4, 3, (118, 204, 100)), p(c, 5, 2, (118, 204, 100)), p(c, 9, 7, (72, 164, 70))
    p(c, 10, 5, (72, 164, 70)), p(c, 11, 8, (40, 112, 46))
    return outline(c, (30, 74, 34))


def house():
    c = new(48, 48)
    roof, roof_d, roof_l = (198, 86, 62), (164, 64, 46), (222, 110, 80)
    rect(c, 34, 0, 5, 10, (140, 92, 70)), rect(c, 33, 0, 7, 2, (112, 72, 56))     # chimney
    rect(c, 4, 22, 40, 24, (236, 224, 198))                                       # wall
    for y in range(26, 44, 5):
        rect(c, 4, y, 40, 1, (222, 206, 172))                                     # planks
    rect(c, 4, 22, 2, 24, WOOD), rect(c, 42, 22, 2, 24, WOOD)                     # corner posts
    rect(c, 4, 44, 40, 2, (190, 172, 136))
    for y in range(4, 24):                                                        # roof (trapezoid)
        inset = max(0, (8 - y) // 2)
        rect(c, 1 + inset, y, 46 - 2 * inset, 1, roof)
        if y % 4 == 3:
            rect(c, 1 + inset, y, 46 - 2 * inset, 1, roof_d)
    rect(c, 5, 2, 38, 2, roof_l)
    rect(c, 1, 23, 46, 1, roof_d)
    rect(c, 4, 24, 40, 2, (200, 186, 156))                                        # roof shadow
    rect(c, 20, 31, 8, 15, (118, 72, 40)), rect(c, 21, 32, 6, 13, (142, 88, 48))  # door
    rect(c, 21, 38, 6, 1, (118, 72, 40)), p(c, 25, 39, YELLOW)
    for wx in (8, 34):                                                            # windows
        rect(c, wx - 1, 28, 8, 8, (110, 74, 46))
        rect(c, wx, 29, 6, 6, (168, 222, 255))
        rect(c, wx + 3, 29, 1, 6, (110, 74, 46)), rect(c, wx, 31, 6, 1, (110, 74, 46))
        p(c, wx, 29, (230, 246, 255)), p(c, wx + 1, 29, (230, 246, 255))
        rect(c, wx - 1, 36, 8, 1, WOOD_L)                                         # sill
    rect(c, 18, 46, 12, 2, (170, 150, 120))                                       # step
    return outline(c, (70, 40, 30))


def stall():
    c = new(32, 32)
    for x in range(2, 30):                     # striped awning
        col = RED if (x // 4) % 2 == 0 else (250, 244, 232)
        rect(c, x, 2, 1, 8, col)
        if x % 4 in (1, 2):
            p(c, x, 10, col)
    rect(c, 1, 1, 30, 1, RED_D)
    rect(c, 3, 10, 2, 19, WOOD_D), rect(c, 27, 10, 2, 19, WOOD_D)      # posts
    rect(c, 2, 19, 28, 10, WOOD), rect(c, 2, 19, 28, 2, WOOD_L)        # counter
    for x in range(5, 28, 6):
        rect(c, x, 22, 1, 7, WOOD_D)
    for i, (x, col) in enumerate(((6, RED), (10, YELLOW), (14, LEAF), (18, RED), (22, (240, 130, 40)))):
        disc(c, x + 0.5, 16.5, 1.8, col)                               # produce on display
    rect(c, 9, 12, 14, 3, (250, 244, 232))                             # sign
    for x in (11, 13, 15, 17, 19):
        p(c, x, 13, RED_D)
    return outline(c, (70, 40, 30))


def shipping_bin():
    c = new()
    rect(c, 1, 5, 14, 10, WOOD)
    for y in (8, 11):
        rect(c, 1, y, 14, 1, WOOD_D)
    rect(c, 0, 3, 16, 3, WOOD_L), rect(c, 0, 5, 16, 1, WOOD_D)          # lid
    disc(c, 7.5, 10.5, 2.2, YELLOW), p(c, 7, 10, YELLOW_D), p(c, 8, 11, YELLOW_D)
    rect(c, 1, 15, 14, 1, (90, 60, 34))
    return outline(c, (70, 40, 30))


def mailbox(flag):
    c = new()
    rect(c, 7, 8, 2, 8, (107, 68, 38))
    rect(c, 3, 4, 10, 5, (96, 128, 176)), rect(c, 4, 3, 8, 1, (96, 128, 176))
    rect(c, 3, 8, 10, 1, (66, 92, 136)), rect(c, 4, 4, 2, 4, (130, 160, 204))
    rect(c, 11, 5, 1, 2, INK)
    if flag:
        rect(c, 13, 1, 1, 6, INK), rect(c, 13, 1, 3, 2, RED)
    return outline(c, (40, 40, 56))


def rock():
    c = new()
    ellipse(c, 8, 13.5, 6, 1.5, (63, 130, 52))
    ellipse(c, 8, 10, 6, 4.5, (136, 136, 146))
    ellipse(c, 7, 8.5, 3.5, 2.2, (170, 170, 180))
    p(c, 11, 12, (106, 106, 118)), p(c, 10, 13, (106, 106, 118))
    return outline(c, (70, 70, 80))


def flowers(seed):
    c = new()
    rnd = random.Random(seed)
    for _ in range(4):
        x, y = rnd.randrange(2, 13), rnd.randrange(2, 13)
        col = rnd.choice([(255, 110, 140), (255, 216, 74), (255, 255, 255), (186, 140, 255)])
        p(c, x, y + 1, LEAF_D), p(c, x, y + 2, LEAF_D)
        p(c, x - 1, y, col), p(c, x + 1, y, col), p(c, x, y - 1, col), p(c, x, y, (246, 196, 58))
    return c


# ---------------------------------------------------------------- crops (transparent, drawn over soil)


def seeds():
    c = new()
    for x, y in ((4, 9), (8, 10), (11, 8), (7, 7)):
        p(c, x, y, (232, 214, 160)), p(c, x + 1, y, (196, 174, 120))
    return c


def sprout():
    c = new()
    rect(c, 7, 9, 1, 4, LEAF_D)
    p(c, 5, 8, LEAF), p(c, 6, 8, LEAF), p(c, 6, 9, LEAF_D)
    p(c, 9, 7, LEAF_L), p(c, 8, 8, LEAF), p(c, 10, 7, LEAF)
    return c


def chili(stage):
    c = new()
    if stage == 2:
        disc(c, 7.5, 10, 3.6, LEAF_D), disc(c, 7, 9.5, 2.6, LEAF)
        p(c, 6, 8, LEAF_L)
    else:
        rect(c, 7, 11, 2, 4, LEAF_D)
        disc(c, 7.5, 8, 5.2, LEAF_D), disc(c, 7, 7.5, 4.2, LEAF), disc(c, 6, 6, 1.6, LEAF_L)
        for x, y in ((4, 7), (9, 5), (10, 9), (6, 10)):
            rect(c, x, y, 1, 3, RED), p(c, x, y + 3, RED_D), p(c, x, y - 1, LEAF_D)
    return outline(c, (30, 70, 30))


def corn(stage):
    c = new()
    top = 6 if stage == 2 else 1
    rect(c, 7, top, 2, 15 - top, (110, 170, 60))
    rect(c, 7, top, 1, 15 - top, (140, 196, 80))
    for i, y in enumerate(range(top + 3, 14, 3)):
        if i % 2 == 0:
            rect(c, 3, y, 4, 1, LEAF), p(c, 2, y - 1, LEAF)
        else:
            rect(c, 9, y, 4, 1, LEAF), p(c, 13, y - 1, LEAF)
    if stage == 3:
        ellipse(c, 11, 6.5, 1.6, 3.2, YELLOW)
        p(c, 11, 4, YELLOW_D), p(c, 11, 7, YELLOW_D)
        rect(c, 10, 9, 1, 2, LEAF_D), p(c, 12, 9, LEAF_D)
        p(c, 7, 0, (220, 190, 110)), p(c, 8, 0, (220, 190, 110))
    return outline(c, (30, 70, 30))


def tomato(stage):
    c = new()
    rect(c, 7, 2 if stage == 3 else 5, 1, 13, WOOD_D)                 # stake
    disc(c, 7.5, 9, 4.6 if stage == 3 else 3.4, LEAF_D)
    disc(c, 7, 8.5, 3.6 if stage == 3 else 2.4, LEAF)
    if stage == 3:
        disc(c, 6.5, 4.5, 2.4, LEAF_D), disc(c, 6.5, 4.5, 1.6, LEAF)
        for x, y in ((4.5, 9.5), (10, 7.5), (8.5, 11.5), (5, 5)):
            disc(c, x, y, 1.6, RED)
            p(c, int(x), int(y) - 1, (255, 150, 140))
    return outline(c, (30, 70, 30))


def melon(stage):
    c = new()
    for x, y in ((2, 12), (3, 11), (12, 12), (13, 13), (5, 13), (10, 10)):
        p(c, x, y, LEAF_D)
    disc(c, 4, 10, 2.2, LEAF), disc(c, 11.5, 11, 2.2, LEAF)
    if stage == 2:
        disc(c, 7.5, 8, 2.4, LEAF_D), disc(c, 7.5, 8, 1.5, LEAF_L)
    else:
        ellipse(c, 8, 10, 5.5, 4, (40, 120, 50))
        for x in range(3, 14, 3):
            for y in range(6, 15):
                if ((x - 8) / 5.5) ** 2 + ((y - 10) / 4) ** 2 <= 1.0:
                    p(c, x, y, (110, 190, 90))
        p(c, 6, 7, (170, 230, 150)), p(c, 7, 7, (170, 230, 150))
        disc(c, 12.5, 6, 1.8, LEAF)
    return outline(c, (24, 60, 28))


# ---------------------------------------------------------------- player (16x16, 4 directions x 2 frames)

PAL = {
    "k": INK, "H": (226, 190, 112), "h": (190, 150, 82), "s": SKIN, "S": SKIN_D, "e": (30, 30, 30),
    "r": (60, 40, 30), "c": (214, 92, 60), "C": (172, 66, 44), "p": (64, 82, 146), "P": (48, 62, 112),
    "b": (92, 60, 40),
}
HAT = [                         # caping: conical farmer's hat
    "......kkkk......",
    "....kkHHHHkk....",
    "..kkHHHHHHHHkk..",
    ".kHHHHHHHHHHHHk.",
    "khhhhhhhhhhhhhhk",
]
FRONT = [
    ".kkksssssssskkk.",
    "....ksessesk....",
    "....kssssssk....",
    "...kcccccccck...",
    "..ksccccccccsk..",
    "..kSCccccccCSk..",
    "...kppppppppk...",
    "...kpppPPpppk...",
]
BACK = [
    ".kkkrrrrrrrrkkk.",
    "....krrrrrrk....",
    "....kSSSSSSk....",
    "...kcccccccck...",
    "..ksccccccccsk..",
    "..kSCccccccCSk..",
    "...kppppppppk...",
    "...kpppPPpppk...",
]
SIDE = [
    ".kkkrrrsssssskk.",
    "....krrsssesk...",
    "....krssssssk...",
    "....kccccccck...",
    "....kccccsscck..",
    "....kCccccccCk..",
    "....kpppppppk...",
    "....kppppPPpk...",
]
LEGS_A = ["...kppk..kppk...", "...kbbk..kbbk...", "....kk....kk...."]
LEGS_B = ["...kppk..kbbk...", "...kbbk...kk....", "....kk.........."]
SIDE_A = ["....kppkkppk....", "....kbbk.kbbk...", ".....kk...kk...."]
SIDE_B = ["....kpppppk.....", "....kbbbbbk.....", ".....kkkkk......"]


def player(body, legs):
    return grid(HAT + body + legs, PAL)


# ---------------------------------------------------------------- icons (16x16, outlined)


def icon_hoe(gold):
    c = new()
    blade, blade_d = ((250, 210, 70), (200, 150, 30)) if gold else (METAL, METAL_D)
    for i in range(10):
        p(c, 5 + i, 4 + i, WOOD), p(c, 6 + i, 4 + i, WOOD_D)
    rect(c, 1, 2, 6, 3, blade), rect(c, 1, 4, 6, 1, blade_d), rect(c, 1, 2, 2, 5, blade)
    return outline(c, INK)


def icon_can(gold):
    c = new()
    body, body_d = ((250, 210, 70), (200, 150, 30)) if gold else ((70, 156, 210), (44, 112, 168))
    rect(c, 2, 6, 9, 8, body), rect(c, 2, 12, 9, 2, body_d), rect(c, 3, 7, 1, 4, (200, 230, 250))
    for i in range(5):
        p(c, 10 + i, 9 - i, body), p(c, 10 + i, 10 - i, body_d)
    rect(c, 13, 3, 3, 2, body_d)
    for x in range(3, 10):
        p(c, x, 3, body_d)
    p(c, 3, 4, body_d), p(c, 3, 5, body_d), p(c, 9, 4, body_d), p(c, 9, 5, body_d)
    return outline(c, INK)


def icon_basket():
    c = new()
    for x in range(4, 12):
        p(c, x, 3, WOOD_D)
    rect(c, 3, 4, 1, 4, WOOD_D), rect(c, 12, 4, 1, 4, WOOD_D)
    rect(c, 1, 7, 14, 7, WOOD), rect(c, 2, 14, 12, 1, WOOD_D)
    for y in (9, 11, 13):
        rect(c, 1, y, 14, 1, WOOD_L)
    for x in (4, 8, 12):
        rect(c, x, 7, 1, 7, WOOD_D)
    disc(c, 5.5, 6, 1.8, RED), disc(c, 9.5, 5.5, 1.8, YELLOW)
    return outline(c, INK)


def icon_shop():
    c = new()
    for x in range(1, 15):
        rect(c, x, 2, 1, 4, RED if (x // 3) % 2 == 0 else (250, 244, 232))
    rect(c, 2, 6, 12, 8, (236, 224, 198)), rect(c, 2, 13, 12, 1, WOOD_D)
    rect(c, 9, 8, 4, 6, WOOD), rect(c, 3, 8, 4, 3, (168, 222, 255))
    return outline(c, INK)


def icon_coin():
    c = new()
    disc(c, 7.5, 7.5, 6.5, YELLOW_D), disc(c, 7.5, 7.5, 5.5, YELLOW)
    rect(c, 7, 4, 2, 8, YELLOW_D), p(c, 5, 5, (255, 240, 170)), p(c, 5, 6, (255, 240, 170))
    return outline(c, INK)


def icon_mail():
    c = new()
    rect(c, 1, 4, 14, 9, (250, 248, 240))
    for i in range(7):
        p(c, 1 + i, 4 + i // 1 if i < 5 else 8, (190, 180, 170))
    for i in range(6):
        p(c, 1 + i, 5 + i, (190, 180, 170)), p(c, 14 - i, 5 + i, (190, 180, 170))
    disc(c, 7.5, 10, 1.5, RED)
    return outline(c, INK)


def produce(kind):
    c = new()
    if kind == "chili":
        for i, (x, y) in enumerate(((4, 4), (5, 5), (6, 6), (7, 7), (8, 8), (9, 9), (10, 10), (11, 12))):
            disc(c, x, y + 0.5, 2.0 - i * 0.12, RED)
        rect(c, 3, 2, 2, 2, LEAF_D), p(c, 2, 1, LEAF_D)
        p(c, 5, 4, (255, 140, 120)), p(c, 6, 5, (255, 140, 120))
    elif kind == "corn":
        ellipse(c, 8, 7.5, 3.4, 6, YELLOW)
        for y in range(3, 13, 2):
            for x in range(6, 11, 2):
                p(c, x, y, YELLOW_D)
        for i in range(6):
            p(c, 4 + i // 3, 9 + i, LEAF), p(c, 12 - i // 3, 9 + i, LEAF_D)
        rect(c, 7, 13, 2, 3, LEAF_D)
    elif kind == "tomato":
        disc(c, 7.5, 9, 5.8, RED), disc(c, 6, 7.5, 2, (240, 110, 100))
        p(c, 5, 6, (255, 190, 180))
        for x, y in ((6, 3), (7, 2), (8, 3), (9, 3), (7, 4)):
            p(c, x, y, LEAF_D)
    else:   # watermelon
        disc(c, 7.5, 8.5, 6.5, (40, 120, 50))
        for x in range(2, 15, 3):
            for y in range(2, 16):
                if (x - 7.5) ** 2 + (y - 8.5) ** 2 <= 6.5 ** 2:
                    p(c, x, y, (110, 190, 90))
        p(c, 5, 5, (180, 236, 160))
    return outline(c, INK)


def seed_bag(kind):
    c = new()
    sack, sack_d = (214, 186, 136), (176, 146, 98)
    ellipse(c, 8, 10, 6, 5.5, sack), rect(c, 5, 2, 6, 4, sack)
    rect(c, 5, 5, 6, 1, sack_d), rect(c, 4, 2, 8, 1, sack_d)
    for y in range(9, 15):
        p(c, 3, y, sack_d)
    col = {"chili": RED, "corn": YELLOW, "tomato": (230, 70, 60), "melon": (40, 140, 60)}[kind]
    if kind == "chili":
        for i, (x, y) in enumerate(((6, 8), (7, 9), (8, 10), (9, 11), (10, 12))):
            disc(c, x, y, 1.6 - i * 0.15, col)
        p(c, 5, 7, LEAF_D)
    elif kind == "tomato":
        disc(c, 8, 10.5, 2.8, col)
        p(c, 8, 8, LEAF_D), p(c, 7, 8, LEAF_D), p(c, 9, 8, LEAF_D), p(c, 8, 7, LEAF_D)
    else:
        disc(c, 8, 10.5, 2.6, col)
    if kind == "melon":
        p(c, 7, 9, (110, 190, 90)), p(c, 9, 11, (110, 190, 90))
    return outline(c, INK)


def app_icon():
    """24x24: a sprout in a field under the sun (home screen and games menu)."""
    c = new(24, 24)
    disc(c, 18, 5, 3.5, YELLOW)
    rect(c, 0, 15, 24, 9, TILL)
    for y in (17, 20, 23):
        rect(c, 0, y, 24, 1, TILL_D)
    rect(c, 11, 8, 2, 9, LEAF_D)
    ellipse(c, 7.5, 9, 4, 2.2, LEAF), ellipse(c, 16, 7, 4, 2.2, LEAF_L)
    p(c, 6, 9, LEAF_L), p(c, 16, 7, LEAF)
    return outline(c, (40, 70, 30))


# ---------------------------------------------------------------- Kenney tiles (CC0, tools/assets/kenney)
#
# Ground, trees, fences and buildings come from Kenney's Tiny Town, Tiny Battle and Tiny Dungeon
# packs (public domain, see the License files next to the sheets). Buildings are put together
# here from their 16x16 pieces; shop awnings, signs and a few small things are drawn on top in
# the same style (dark outline OUTL).

KENNEY = os.path.join(ROOT, "tools", "assets", "kenney")
OUTL = (63, 38, 49)
GLASS_T, GLASS_B = (200, 236, 255), (160, 208, 248)      # window glass: the game lights it at night
_sheets = {}


def kt(sheet, i):
    """One 16x16 tile of a Kenney sheet as a canvas (alpha < 128 = transparent)."""
    if sheet not in _sheets:
        from PIL import Image
        _sheets[sheet] = Image.open(os.path.join(KENNEY, sheet + ".png")).convert("RGBA")
    im = _sheets[sheet]
    n = im.width // 16
    c = new()
    for y in range(16):
        for x in range(16):
            r, g, b, a = im.getpixel((i % n * 16 + x, i // n * 16 + y))
            if a >= 128:
                c[y][x] = (r, g, b)
    return c


def town(i):
    return kt("tiny_town", i)


def battle(i):
    return kt("tiny_battle", i)


def dungeon(i):
    return kt("tiny_dungeon", i)


def paste(dst, src, ox, oy):
    for y, row in enumerate(src):
        for x, col in enumerate(row):
            if col is not None:
                p(dst, ox + x, oy + y, col)
    return dst


def build(rows, sheet=town):
    """Put tiles together: rows of tile numbers (None = empty)."""
    c = new(len(rows[0]) * 16, len(rows) * 16)
    for ty, row in enumerate(rows):
        for tx, i in enumerate(row):
            if i is not None:
                paste(c, sheet(i), tx * 16, ty * 16)
    return c


def recolor(c, mapping):
    return [[mapping.get(col, col) if col is not None else None for col in row] for row in c]


def fill_holes(c, col):
    """Transparent pixels that cannot be reached from the border (a doorway) get a colour."""
    w, h = size(c)
    seen = [[False] * w for _ in range(h)]
    todo = [(x, y) for x in range(w) for y in (0, h - 1)] + [(x, y) for y in range(h) for x in (0, w - 1)]
    while todo:
        x, y = todo.pop()
        if 0 <= x < w and 0 <= y < h and not seen[y][x] and c[y][x] is None:
            seen[y][x] = True
            todo += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    for y in range(h):
        for x in range(w):
            if c[y][x] is None and not seen[y][x]:
                c[y][x] = col
    return c


WINDOWS = {84, 88}      # Tiny Town window tiles


def building(rows, extra=None):
    """A building from Tiny Town pieces. Returns (canvas, window centres at 1x)."""
    c = build(rows)
    wins = []
    wall = len(rows) - 1
    for tx, i in enumerate(rows[wall]):
        if i in WINDOWS:                    # light blue glass that the game lights up at night
            ox, oy = tx * 16, wall * 16
            for y in range(5, 11):
                for x in range(5, 11):
                    if c[oy + y][ox + x] not in (OUTL, (118, 59, 54), (189, 108, 74)):
                        c[oy + y][ox + x] = GLASS_T if y < 8 else GLASS_B
            wins.append((ox + 8, oy + 8))
    w, h = size(c)
    for y in range(wall * 16, h):           # the outer wall columns get the dark outline
        for x in (0, w - 1):
            if c[y][x] is not None:
                c[y][x] = OUTL
    fill_holes(c, (40, 26, 30))
    if extra:
        extra(c)
    return c, wins


def awning(c, y, col_a, col_b):
    """Striped shop awning across the whole front at row y."""
    w, _ = size(c)
    layer = new(w, 8)
    for x in range(1, w - 1):
        col = col_a if (x // 4) % 2 == 0 else col_b
        rect(layer, x, 1, 1, 4, col)
        if x % 4 in (1, 2):
            p(layer, x, 5, col)
    paste(c, outline(layer, OUTL), 0, y - 1)


def sign(c, cx, cy, icon):
    """Small hanging board with a picture, centred at (cx, cy)."""
    layer = new(16, 12)
    rect(layer, 2, 2, 12, 9, (250, 236, 200)), rect(layer, 2, 10, 12, 1, (220, 190, 140))
    icon(layer, 8, 6)
    paste(c, outline(layer, OUTL), cx - 8, cy - 6)


def sign_tools(c, x, y):        # pickaxe
    for i in range(6):
        p(c, x - 3 + i, y + 3 - i, (150, 96, 60))
    rect(c, x - 2, y - 3, 5, 1, (110, 120, 140)), p(c, x - 3, y - 2, (110, 120, 140)), p(c, x + 3, y - 2, (110, 120, 140))


def sign_cross(c, x, y):        # pharmacy
    rect(c, x - 1, y - 3, 2, 7, (46, 160, 90)), rect(c, x - 4, y - 1, 8, 2, (46, 160, 90))


def sign_bowl(c, x, y):         # warung
    rect(c, x - 4, y, 8, 2, (196, 75, 53)), rect(c, x - 3, y + 2, 6, 1, (150, 50, 40))
    rect(c, x - 4, y - 1, 8, 1, (253, 230, 170))
    for sx in (x - 2, x + 1):
        p(c, sx, y - 3, (150, 155, 180)), p(c, sx + 1, y - 4, (150, 155, 180))


def sign_sprout(c, x, y):       # farm shop
    rect(c, x, y - 1, 1, 4, (71, 159, 74))
    rect(c, x - 3, y - 2, 3, 2, (132, 198, 105)), rect(c, x + 1, y - 3, 3, 2, (132, 198, 105))
    rect(c, x - 4, y + 3, 9, 1, (150, 96, 60))


def sign_cart(c, x, y):         # minimarket: shopping cart
    rect(c, x - 4, y - 2, 7, 3, (220, 60, 50)), rect(c, x - 4, y - 2, 7, 1, (240, 120, 100))
    rect(c, x - 5, y - 3, 1, 1, (90, 90, 100)), rect(c, x + 3, y - 3, 2, 1, (90, 90, 100))
    rect(c, x - 3, y + 2, 1, 1, (60, 60, 70)), rect(c, x + 1, y + 2, 1, 1, (60, 60, 70))


def sign_saw(c, x, y):          # carpenter
    rect(c, x - 4, y - 1, 7, 3, (192, 203, 220))
    for i in range(x - 4, x + 3, 2):
        p(c, i, y + 2, (139, 155, 180))
    rect(c, x + 3, y - 2, 2, 4, (150, 96, 60))


def sign_hall(c, x, y):         # village hall: red and white flag
    rect(c, x - 4, y - 3, 1, 7, (110, 70, 50))
    rect(c, x - 3, y - 3, 7, 2, (220, 40, 40)), rect(c, x - 3, y - 1, 7, 2, (255, 255, 255))


def sign_school(c, x, y):       # book
    rect(c, x - 4, y - 2, 4, 5, (90, 120, 200)), rect(c, x, y - 2, 4, 5, (70, 100, 180))
    rect(c, x - 3, y - 1, 2, 1, (250, 250, 250)), rect(c, x + 1, y - 1, 2, 1, (250, 250, 250))


def sign_fish(c, x, y):
    ellipse(c, x - 0.5, y, 3.2, 1.8, (90, 150, 210)), rect(c, x + 3, y - 2, 1, 5, (90, 150, 210))
    p(c, x - 2, y - 1, OUTL)


def sale_board(c, x, y):
    """'For sale' board with a red stripe on a little post."""
    layer = new(12, 14)
    rect(layer, 5, 7, 2, 7, (150, 96, 60))
    rect(layer, 1, 1, 10, 7, (250, 244, 232)), rect(layer, 2, 3, 8, 1, (210, 50, 40)), rect(layer, 2, 5, 6, 1, (210, 50, 40))
    paste(c, outline(layer, OUTL), x, y)


SHOPS = [   # name, roof rows, awning colours, sign picture
    ("SHOP_TOOLS", [[48, 49, 50], [60, 61, 62], [88, 89, 88]], ((90, 120, 200), (230, 236, 244)), sign_tools),
    ("SHOP_PHARMACY", [[52, 53, 54], [64, 65, 66], [88, 90, 88]], ((60, 170, 110), (240, 250, 244)), sign_cross),
    ("SHOP_WARUNG", [[52, 55, 54], [64, 65, 66], [84, 85, 84]], ((236, 140, 40), (253, 220, 120)), sign_bowl),
    ("SHOP_TANI", [[48, 51, 50], [60, 61, 62], [84, 86, 84]], ((71, 159, 74), (236, 244, 220)), sign_sprout),
    ("SHOP_CARPENTER", [[52, 53, 54], [64, 65, 66], [84, 87, 84]], ((150, 100, 60), (234, 200, 150)), sign_saw),
]


def shop(rows, cols, icon):
    def extra(c):
        awning(c, 33, *cols)
        sign(c, 24, 22, icon)
    return building(rows, extra)


def flag_pole():
    """16x32: flag pole with the red and white flag (school yard, village hall)."""
    c = new(16, 32)
    rect(c, 3, 2, 1, 28, (139, 155, 180))
    rect(c, 4, 3, 9, 3, (220, 40, 40)), rect(c, 4, 6, 9, 3, (250, 250, 250))
    rect(c, 1, 29, 5, 2, (139, 155, 180))
    return outline(c, OUTL)


def shrine():
    """48x32 petilasan: a stone stele on a platform with offerings, two little lamps."""
    c = new(48, 32)
    paste(c, dungeon(65), 16, 2)                                        # stele
    rect(c, 6, 18, 36, 10, (139, 155, 180)), rect(c, 6, 18, 36, 2, (192, 203, 220))
    rect(c, 6, 26, 36, 2, (90, 105, 136))
    for x in range(10, 40, 8):
        rect(c, x, 21, 1, 5, (90, 105, 136))
    for x, col in ((19, (255, 110, 140)), (24, (253, 190, 83)), (29, (255, 255, 255))):
        p(c, x, 17, col), p(c, x + 1, 17, col), p(c, x, 16, (71, 159, 74))
    for lx in (8, 37):                                                  # stone lamps
        rect(c, lx, 10, 4, 8, (139, 155, 180)), rect(c, lx - 1, 9, 6, 2, (90, 105, 136))
        rect(c, lx + 1, 12, 2, 2, (253, 190, 83))
    return outline(c, OUTL)


def cave():
    """32x32 mine entrance in a rock face, with wooden props and rails."""
    c = new(32, 32)
    ellipse(c, 16, 18, 15.5, 14, (139, 155, 180))
    ellipse(c, 11, 11, 7, 5, (192, 203, 220))
    ellipse(c, 23, 9, 4, 3, (192, 203, 220))
    ellipse(c, 16, 24, 9, 9, (40, 26, 30))
    rect(c, 7, 22, 18, 10, (40, 26, 30))
    rect(c, 6, 16, 3, 16, (118, 59, 54)), rect(c, 23, 16, 3, 16, (118, 59, 54)), rect(c, 5, 15, 22, 3, (189, 108, 74))
    rect(c, 13, 26, 1, 6, (139, 155, 180)), rect(c, 18, 26, 1, 6, (139, 155, 180))
    for y in range(27, 32, 2):
        rect(c, 12, y, 8, 1, (118, 59, 54))
    return outline(c, OUTL)


def bridge():
    """Wooden planks over water (river crossing, north-south)."""
    c = battle(37)
    rect(c, 2, 0, 12, 16, (234, 165, 108))
    for y in range(0, 16, 4):
        rect(c, 2, y + 3, 12, 1, (189, 108, 74))
    for x in (1, 14):
        rect(c, x, 0, 1, 16, OUTL)
    rect(c, 0, 0, 1, 16, (118, 59, 54)), rect(c, 15, 0, 1, 16, (118, 59, 54))
    return c


def ore():
    c = outline_kenney_rock()
    for x, y, col in ((6, 9, (253, 190, 83)), (9, 11, (253, 190, 83)), (8, 8, (110, 230, 220)),
                      (5, 11, (110, 230, 220)), (10, 9, (255, 240, 170))):
        p(c, x, y, col)
    return c


def outline_kenney_rock():
    c = new()
    ellipse(c, 8, 10, 6, 4.5, (139, 155, 180))
    ellipse(c, 7, 8.5, 3.5, 2.2, (192, 203, 220))
    p(c, 11, 12, (90, 105, 136)), p(c, 10, 13, (90, 105, 136))
    return outline(c, OUTL)


def hay_bale():
    c = new()
    rect(c, 2, 6, 12, 8, (253, 205, 100)), rect(c, 2, 6, 12, 2, (255, 230, 150))
    for x in (5, 10):
        rect(c, x, 6, 1, 8, (205, 140, 50))
    for x, y in ((3, 10), (7, 9), (12, 11), (8, 12)):
        p(c, x, y, (225, 165, 70))
    return outline(c, OUTL)


def kenney_style(c):
    """Old hand-drawn things: outline them in the Kenney ink colour."""
    w, h = size(c)
    out = [row[:] for row in c]
    for y in range(h):
        for x in range(w):
            if c[y][x] is None:
                continue
            if c[y][x] in ((70, 40, 30), (44, 34, 30), (40, 40, 56), (30, 74, 34), (70, 70, 80)):
                out[y][x] = OUTL
    return out


# Autotile sets: 13 tiles in the order TL T TR L C R BL B BR, then the inner corners (grass in one
# corner) TL TR BL BR. The game builds each tile from four quarters picked by the neighbours.
PATH_SET = [12, 13, 14, 24, 25, 26, 36, 37, 38, 39, 40, 42, 41]
WATER_SET = [18, 19, 20, 36, 37, 38, 54, 55, 56, 90, 91, 93, 92]
FOREST_SET = [6, 7, 8, 18, 19, 20, 30, 31, 32]
FENCE = {   # name: Tiny Town tile
    "H": 81, "HL": 80, "HR": 82, "V": 59, "VT": 47, "VB": 71, "TL": 44, "TR": 46, "BL": 68, "BR": 70, "POST": 58,
}
SAND_OF_DIRT = {(234, 165, 108): (240, 222, 160), (189, 108, 74): (214, 190, 130), (118, 59, 54): (190, 160, 100)}
SAND_OF_GRASS = {(132, 198, 105): (240, 222, 160), (101, 165, 86): (214, 190, 130), (139, 216, 125): (250, 236, 186),
                 (71, 159, 74): (214, 190, 130)}


def kenney_pix():
    out = [("GRASS0", town(0)), ("GRASS1", town(1)), ("FLOWERS", town(2)), ("COBBLE", town(43))]
    out += [(f"PATH_{i}", town(t)) for i, t in enumerate(PATH_SET)]
    out += [(f"SAND_{i}", recolor(town(t), SAND_OF_DIRT)) for i, t in enumerate(PATH_SET)]
    out += [(f"WATER_{i}", battle(t)) for i, t in enumerate(WATER_SET)]
    out += [(f"SEA_{i}", recolor(battle(t), SAND_OF_GRASS)) for i, t in enumerate(WATER_SET)]
    out += [(f"FOREST_{i}", town(t)) for i, t in enumerate(FOREST_SET)]
    out += [(f"FENCE_{n}", town(t)) for n, t in FENCE.items()]
    out += [("TREE_ROUND", town(16)), ("TREE_TALL", town(28)), ("TREE_PINE", town(4)), ("BUSH", town(5)),
            ("TREE_AUTUMN", town(15)), ("MUSHROOM", town(29)), ("WELL", town(104)), ("HIVE", town(94)),
            ("SIGNPOST", town(83)), ("LOG", town(106)), ("CART", town(57)), ("HAY", hay_bale()),
            ("CHEST", dungeon(89)), ("BARREL", dungeon(82)), ("BRIDGE", bridge()),
            ("ROCK", outline_kenney_rock()), ("ORE", ore()), ("FLAG", flag_pole()),
            ("SHRINE", shrine()), ("CAVE", cave())]
    return out


def kenney_buildings():
    """(name, canvas, windows): buildings of Desa Polos."""
    b = [("HOUSE",) + building([[52, 53, 54], [64, 67, 66], [84, 85, 84]]),
         ("HOUSE_RANCH",) + building([[52, 53, 54], [64, 67, 66], [88, 89, 88]]),
         ("HOUSE_SALE",) + building([[48, 49, 50], [60, 63, 62], [88, 89, 88]], lambda c: sale_board(c, 34, 30)),
         ("HOUSE_SALE2",) + building([[52, 55, 54], [64, 65, 66], [84, 86, 84]], lambda c: sale_board(c, 34, 30)),
         ("HUT",) + building([[48, 50], [60, 62], [84, 87]], lambda c: sign(c, 16, 22, sign_fish)),
         ("COOP",) + building([[52, 54], [64, 66], [72, 74]]),
         ("BARN",) + building([[52, 53, 53, 54], [64, 65, 67, 66], [72, 74, 73, 75]]),
         ("HALL",) + building([[48, 49, 51, 49, 50], [60, 61, 63, 61, 62], [88, 76, 90, 77, 88]],
                              lambda c: sign(c, 40, 22, sign_hall)),
         ("SCHOOL",) + building([[52, 53, 53, 54], [64, 65, 65, 66], [88, 89, 77, 88]],
                                lambda c: (awning(c, 33, (220, 40, 40), (250, 250, 250)), sign(c, 32, 22, sign_school)))]
    b += [(n,) + shop(rows, cols, icon) for n, rows, cols, icon in SHOPS]
    return b


# ---------------------------------------------------------------- town, people, animals and cars
#
# RPG Urban Pack (Kenney, CC0): asphalt, pavement, street furniture, modern shop houses (ruko),
# cars and the walking townspeople (4 directions x 3 frames). Animals are drawn here.


def urban(i):
    return kt("rpg_urban", i)


def kcrop(sheet, x, y, w, h):
    """Any rectangle of a Kenney sheet (pixels), for pictures that are not tile aligned (cars)."""
    if sheet not in _sheets:
        kt(sheet, 0)
    im = _sheets[sheet]
    c = new(w, h)
    for j in range(h):
        for i in range(w):
            r, g, b, a = im.getpixel((x + i, y + j))
            if a >= 128:
                c[j][i] = (r, g, b)
    return c


def flip_v(c):
    return [row[:] for row in reversed(c)]


URBAN_INK = {(141, 82, 67): OUTL}       # townspeople get the same dark outline as everything else

# Townspeople: (look name, first tile of the character block or None, colour changes)
PEOPLE = [
    ("BOY", 23, {}), ("GIRL", 104, {}), ("BLUE", 185, {}), ("WORKER", 266, {}), ("BALD", 347, {}),
    ("DARK", 428, {}),
    ("SARI", 104, {(220, 134, 82): (62, 50, 62), (197, 118, 82): (44, 36, 46),
                   (194, 80, 77): (66, 163, 121), (165, 66, 64): (54, 144, 105)}),
    ("NISA", 104, {(220, 134, 82): (244, 160, 190), (197, 118, 82): (214, 128, 160),
                   (194, 80, 77): (250, 250, 250), (165, 66, 64): (210, 210, 220)}),
    ("WATI", 104, {(220, 134, 82): (62, 50, 62), (197, 118, 82): (44, 36, 46),
                   (194, 80, 77): (150, 100, 190), (165, 66, 64): (120, 80, 160)}),
    ("LARAS", 104, {(220, 134, 82): (56, 44, 56), (197, 118, 82): (40, 32, 42),
                    (194, 80, 77): (240, 242, 248), (165, 66, 64): (200, 206, 222)}),
    ("BAYU", 185, {(92, 98, 120): (30, 26, 30), (122, 119, 164): (44, 36, 40), (160, 156, 202): (70, 56, 60),
                   (220, 134, 82): (70, 100, 160), (197, 118, 82): (56, 80, 130)}),
    ("RINA", 104, {(220, 134, 82): (110, 70, 50), (197, 118, 82): (86, 54, 40),
                   (194, 80, 77): (220, 56, 60), (165, 66, 64): (180, 40, 46)}),
]
# One picture, no walking frames (Tiny Dungeon people who stay at their spot)
STILL_PEOPLE = [("WIZARD", 111), ("GRANNY", 100), ("BEARD", 88), ("LADY", 99)]


def person_frames(base, colours):
    """9 pictures: down, up, left; each idle, step, step. (Right is left mirrored.)"""
    out = []
    for col in (1, 2, 0):                   # sheet columns: 0 left, 1 front, 2 back, 3 right
        for row in range(3):
            out.append(recolor(recolor(urban(base + col + row * 27), colours), URBAN_INK))
    return out


def chicken(frame):
    c = new()
    ellipse(c, 8.5, 10, 4.5, 3.2, (250, 250, 245))
    disc(c, 5, 6, 2.2, (250, 250, 245))
    rect(c, 4, 3, 2, 2, (220, 50, 50)), p(c, 5, 8, (220, 50, 50))
    p(c, 2, 6, (253, 190, 83)), p(c, 3, 6, (253, 190, 83)), p(c, 4, 5, OUTL)
    rect(c, 12, 7, 2, 3, (230, 230, 225))
    rect(c, 8, 10, 3, 1, (220, 220, 215))
    legs = ((7, 9), (6, 10))[frame]
    for x in legs:
        rect(c, x, 13, 1, 2, (253, 190, 83))
    return outline(c, OUTL)


def cow(frame):
    c = new()
    rect(c, 4, 5, 11, 7, (250, 250, 245))
    rect(c, 7, 5, 3, 3, (60, 50, 56)), rect(c, 11, 8, 3, 3, (60, 50, 56)), rect(c, 5, 9, 2, 2, (60, 50, 56))
    rect(c, 0, 4, 5, 5, (250, 250, 245)), rect(c, 0, 7, 4, 2, (250, 180, 180))
    p(c, 1, 5, OUTL), p(c, 0, 3, (214, 212, 170)), p(c, 4, 3, (214, 212, 170)), rect(c, 14, 5, 1, 4, (60, 50, 56))
    legs = ((5, 8, 11, 13), (6, 7, 12, 13))[frame]
    for x in legs:
        rect(c, x, 12, 1, 3, (250, 250, 245))
    rect(c, 8, 12, 2, 1, (250, 180, 180))
    return outline(c, OUTL)


def cat(frame):
    c = new()
    orange, dark = (245, 160, 70), (210, 120, 50)
    ellipse(c, 8.5, 11, 4.5, 2.5, orange)
    disc(c, 4, 8, 2.6, orange)
    p(c, 2, 5, orange), p(c, 5, 5, orange), p(c, 3, 8, OUTL), p(c, 5, 8, OUTL)
    for x in (8, 11):
        p(c, x, 10, dark)
    rect(c, 13, 6, 1, 4, orange), p(c, 14, 5, orange)
    legs = ((6, 11), (7, 10))[frame]
    for x in legs:
        rect(c, x, 13, 1, 2, orange)
    return outline(c, OUTL)


def duck(frame):
    c = new()
    y = 9 + frame
    ellipse(c, 8.5, y, 4.5, 2.5, (150, 110, 80))
    rect(c, 6, y - 1, 5, 1, (220, 220, 210))
    disc(c, 5, y - 4, 2.2, (40, 130, 70))
    p(c, 2, y - 4, (253, 190, 83)), p(c, 3, y - 4, (253, 190, 83)), p(c, 4, y - 5, OUTL)
    rect(c, 5, y - 2, 2, 1, (250, 250, 250))
    rect(c, 12, y - 2, 2, 2, (120, 86, 60))
    c = outline(c, OUTL)
    rect(c, 3, y + 3, 11, 1, (217, 247, 255))         # ripple on the water
    return c


ANIMALS = [("CHICKEN", chicken), ("COW", cow), ("CAT", cat), ("DUCK", duck)]

CARS = [   # name, sheet rectangle: wide pictures drive down (front), narrow ones up (back)
    ("TAXI_DOWN", (244, 234, 24, 22)), ("TAXI_UP", (272, 235, 16, 21)),
    ("CAR_DOWN", (245, 266, 22, 22)), ("CAR_UP", (272, 267, 16, 21)),
]


def lamp():
    """16x32 street lamp: head (Urban 164) over a pole (191)."""
    c = new(16, 32)
    paste(c, urban(164), 0, 0)
    paste(c, urban(191), 0, 16)
    return c


def town_building(rows, over, wins, extra=None):
    """A shop house from Urban wall pieces with doors and windows laid over them."""
    c = build(rows, urban)
    for x, y, i in over:
        paste(c, urban(i), x * 16, y * 16)
    for x, y in wins:                        # window glass: centre of the window tile
        for j in range(4, 12):
            for i in range(4, 12):
                col = c[y * 16 + j][x * 16 + i]
                if col is not None and col[2] > 200 and col[0] > 150:
                    c[y * 16 + j][x * 16 + i] = GLASS_T
    if extra:
        extra(c)
    return c, [(x * 16 + 8, y * 16 + 8) for x, y in wins]


def beringin():
    """48x48 banyan tree of the alun-alun: wide dark crown, hanging roots, fenced trunk."""
    c = new(48, 48)
    for cx, cy, r in ((24, 16, 15), (12, 20, 10), (36, 20, 10), (18, 9, 9), (31, 9, 9)):
        disc(c, cx, cy, r, (52, 128, 60))
    for cx, cy, r in ((20, 11, 6), (32, 13, 5), (12, 18, 4)):
        disc(c, cx, cy, r, (80, 160, 76))
    for x in range(8, 41, 3):                      # hanging roots
        rect(c, x, 26, 1, 4 + (x * 7) % 9, (101, 70, 52))
    rect(c, 20, 28, 8, 14, (118, 80, 58)), rect(c, 21, 28, 2, 14, (150, 104, 74))
    for x in range(12, 37, 4):                     # little fence around the trunk
        rect(c, x, 38, 2, 7, (250, 250, 245))
    rect(c, 12, 40, 26, 1, (250, 250, 245)), rect(c, 12, 43, 26, 1, (250, 250, 245))
    return outline(c, OUTL)


def mosque():
    """64x48 masjid: white walls, green roof, dome with a crescent."""
    c, wins = building([[48, 49, 49, 50], [60, 61, 61, 62], [88, 76, 90, 88]])
    green = {(90, 105, 136): (40, 120, 70), (139, 155, 180): (60, 160, 90), (192, 203, 220): (120, 200, 130),
             (38, 43, 68): (30, 80, 50)}
    for y in range(32):
        for x in range(64):
            if c[y][x] in green:
                c[y][x] = green[c[y][x]]
    layer = new(64, 20)
    ellipse(layer, 32, 14, 9, 9, (60, 160, 90)), ellipse(layer, 29, 11, 3, 3, (120, 200, 130))
    rect(layer, 31, 1, 2, 4, (253, 190, 83)), p(layer, 33, 1, (253, 190, 83))
    layer = outline(layer, OUTL)
    paste(c, [row for row in layer[:14]], 0, 0)
    return c, wins


def kenney_town_pix():
    out = [("ROAD", urban(460)), ("ROAD_DASH", urban(462)), ("ROAD_EDGE_L", urban(461)),
           ("ROAD_EDGE_R", urban(463)), ("ROAD_EDGE_T", urban(406)), ("ROAD_EDGE_B", flip_v(urban(406))),
           ("ZEBRA_V", urban(432)), ("ZEBRA_H", urban(434)), ("PAVEMENT", urban(36)),
           ("LAMP", lamp()), ("BENCH", urban(250)), ("HYDRANT", urban(278)), ("TRASH", urban(279)),
           ("POSTBOX", urban(305)), ("HEDGE", urban(331)), ("TRAFFIC", urban(408)), ("ROADSIGN", urban(167)),
           ("FRUIT_STALL", urban(276)), ("VEG_STALL", urban(277)), ("BERINGIN", beringin())]
    for name, base, colours in PEOPLE:
        out += [(f"PERSON_{name}_{k}", f) for k, f in enumerate(person_frames(base, colours))]
    out += [(f"PERSON_{name}_0", dungeon(i)) for name, i in STILL_PEOPLE]
    for name, fn in ANIMALS:
        out += [(f"ANIMAL_{name}_0", fn(0)), (f"ANIMAL_{name}_1", fn(1))]
    out += [(name, kcrop("rpg_urban", *r)) for name, r in CARS]
    return out


def kenney_town_buildings():
    def board(icon):
        return lambda c: sign(c, len(c[0]) // 2, 8, icon)
    return [
        ("RUKO_RED",) + town_building([[17, 18, 22], [44, 45, 49], [98, 99, 103]],
                                      [(0, 1, 389), (2, 1, 389), (1, 2, 283)], [(0, 1), (2, 1)], board(sign_tools)),
        ("RUKO_ORANGE",) + town_building([[124, 125, 129], [151, 152, 156], [205, 206, 210]],
                                         [(0, 1, 363), (2, 1, 363), (1, 2, 256)], [(0, 1), (2, 1)], board(sign_cross)),
        ("TOKO",) + town_building([[17, 18, 22], [44, 45, 49], [98, 99, 103]],
                                  [(0, 1, 390), (1, 1, 390), (2, 1, 390), (0, 2, 359), (1, 2, 360), (2, 2, 361)],
                                  [(0, 1), (1, 1), (2, 1)], board(sign_saw)),
        ("MINIMARKET",) + town_building([[124, 125, 126, 129], [151, 152, 153, 156], [205, 206, 207, 210]],
                                        [(0, 1, 390), (3, 1, 390), (0, 2, 386), (1, 2, 387), (2, 2, 388), (3, 2, 256)],
                                        [(0, 1), (3, 1)], board(sign_cart)),
        ("MOSQUE",) + mosque(),
    ]


# ---------------------------------------------------------------- shop interiors
#
# Rooms are drawn from tiles like the outside: floors, walls (two rows: upper with a trim, lower
# with a skirting board), a counter (left end, middle, right end) and furniture. Kenney pieces
# where they fit (shelf, table, stool, anvil, sacks, potions, tools), the rest is drawn here.

WOOD_T, WOOD_F, WOOD_E = (214, 160, 100), (156, 100, 62), (112, 68, 46)
WALLS = {   # name: wallpaper colour
    "MINT": (168, 214, 180), "PEACH": (244, 196, 156), "CREAM": (244, 232, 200),
    "BLUE": (186, 214, 236), "GREY": (168, 174, 188),
}


def floor_wood():
    c = fill((190, 126, 78))
    for y in range(0, 16, 4):
        rect(c, 0, y, 16, 1, (150, 94, 58))
        rect(c, 0, y + 1, 16, 1, (206, 146, 94))
        jx = (y * 5 + 3) % 16
        rect(c, jx, y, 1, 4, (150, 94, 58))
    for x, y in ((3, 2), (11, 6), (6, 10), (13, 14)):
        p(c, x, y, (172, 110, 68))
    return c


def floor_tile():
    c = fill((238, 234, 226))
    rect(c, 8, 0, 8, 8, (220, 214, 204)), rect(c, 0, 8, 8, 8, (220, 214, 204))
    rect(c, 0, 0, 16, 1, (196, 190, 182)), rect(c, 0, 0, 1, 16, (196, 190, 182))
    return c


def floor_stone():
    c = fill((150, 152, 160))
    speckle(c, 18, [(136, 138, 148), (166, 168, 176)], 7)
    rect(c, 0, 0, 16, 1, (126, 128, 138)), rect(c, 0, 8, 16, 1, (126, 128, 138))
    rect(c, 0, 0, 1, 8, (126, 128, 138)), rect(c, 8, 8, 1, 8, (126, 128, 138))
    return c


def wall_pair(col):
    """Upper wall (wooden trim on top) and lower wall (skirting board at the floor)."""
    dark = tuple(int(v * 0.88) for v in col)
    up = fill(col)
    for x in range(0, 16, 4):
        rect(up, x, 0, 1, 16, dark)
    rect(up, 0, 0, 16, 3, WOOD_F), rect(up, 0, 3, 16, 1, WOOD_E)
    lo = fill(col)
    for x in range(0, 16, 4):
        rect(lo, x, 0, 1, 16, dark)
    rect(lo, 0, 6, 16, 1, WOOD_T), rect(lo, 0, 7, 16, 1, WOOD_E)          # chair rail
    rect(lo, 0, 12, 16, 3, WOOD_F), rect(lo, 0, 12, 16, 1, WOOD_T), rect(lo, 0, 15, 16, 1, WOOD_E)
    return up, lo


def counter(part):
    """Shop counter seen from the front: light top, darker panelled front."""
    c = new()
    rect(c, 0, 1, 16, 5, WOOD_T), rect(c, 0, 1, 16, 1, (236, 190, 130))
    rect(c, 0, 6, 16, 10, WOOD_F), rect(c, 0, 6, 16, 1, WOOD_E)
    for x in (4, 11):
        rect(c, x, 8, 1, 6, WOOD_E)
    rect(c, 0, 15, 16, 1, WOOD_E)
    if part == "L":
        rect(c, 0, 1, 1, 15, OUTL)
    if part == "R":
        rect(c, 15, 1, 1, 15, OUTL)
    rect(c, 0, 0, 16, 1, OUTL)
    return c


def register():
    c = new()
    rect(c, 3, 2, 10, 6, (120, 124, 140)), rect(c, 4, 3, 5, 2, (120, 230, 160))
    rect(c, 10, 3, 2, 1, (230, 230, 236)), rect(c, 10, 5, 2, 1, (230, 230, 236))
    rect(c, 2, 0, 6, 2, (90, 94, 110))
    return outline(c, OUTL)


def doormat():
    c = fill((40, 30, 36))
    rect(c, 2, 3, 12, 9, (170, 60, 50)), rect(c, 3, 4, 10, 7, (200, 90, 70))
    for x in range(4, 12, 2):
        rect(c, x, 5, 1, 5, (170, 60, 50))
    return c


def shelf_frame():
    c = new(32, 32)
    rect(c, 1, 0, 30, 32, WOOD_E), rect(c, 3, 2, 26, 29, (110, 70, 48))
    for y in (11, 21, 30):
        rect(c, 2, y, 28, 2, WOOD_T)
        rect(c, 2, y + 1, 28, 1, WOOD_F)
    return c


def trim(c):
    """Cut the empty border off a picture."""
    w, h = size(c)
    xs = [x for y in range(h) for x in range(w) if c[y][x] is not None]
    ys = [y for y in range(h) for x in range(w) if c[y][x] is not None]
    return [row[min(xs):max(xs) + 1] for row in c[min(ys):max(ys) + 1]]


def shelf(kind):
    c = shelf_frame()
    if kind == "SEEDS":         # seed packets in rows
        cols = [(220, 60, 50), (250, 200, 60), (230, 90, 60), (60, 150, 70), (240, 140, 60), (150, 90, 190)]
        for r, base in enumerate((4, 14, 24)):
            for k in range(5):
                col = cols[(k + r * 2) % len(cols)]
                rect(c, 4 + k * 5, base, 4, 7, col), rect(c, 5 + k * 5, base + 2, 2, 2, (250, 246, 230))
                rect(c, 4 + k * 5, base, 4, 1, tuple(int(v * 0.7) for v in col))
    elif kind == "JAMU":        # Kenney potions (flasks and vials)
        bottles = [trim(dungeon(i)) for i in (113, 114, 125, 126, 115, 116, 127, 128)]
        for r, base in enumerate((11, 21, 30)):
            x = 4
            for k in range(3):
                b = bottles[(k + r * 3) % len(bottles)]
                bw, bh = size(b)
                paste(c, b, x, base - bh)
                x += bw + 1
    elif kind == "FOOD":        # jars of sambal, kerupuk tins, bottles of kecap
        for r, base in enumerate((11, 21, 30)):
            for k in range(4):
                x = 4 + k * 6
                kind_k = (k + r) % 3
                if kind_k == 0:
                    rect(c, x, base - 6, 5, 6, (240, 240, 236)), rect(c, x + 1, base - 4, 3, 3, (210, 60, 40))
                    rect(c, x, base - 7, 5, 1, (220, 60, 50))
                elif kind_k == 1:
                    rect(c, x, base - 7, 5, 7, (250, 200, 70)), rect(c, x, base - 5, 5, 2, (230, 70, 60))
                else:
                    rect(c, x + 1, base - 8, 3, 8, (70, 40, 30)), rect(c, x + 2, base - 9, 1, 1, (200, 200, 200))
                    rect(c, x + 1, base - 5, 3, 2, (250, 230, 180))
    else:                       # GOODS: boxes, cans and bottles for the minimarket
        cols = [(230, 70, 60), (70, 140, 220), (250, 210, 70), (90, 190, 110), (240, 150, 60)]
        for r, base in enumerate((11, 21, 30)):
            for k in range(6):
                col = cols[(k * 2 + r) % len(cols)]
                h = 6 + (k + r) % 3
                rect(c, 4 + k * 4, base - h, 3, h, col)
                rect(c, 4 + k * 4, base - h, 3, 1, tuple(min(255, v + 50) for v in col))
    return outline(c, OUTL)


def tool_rack():
    c = new(32, 32)
    rect(c, 0, 0, 32, 32, (170, 120, 80)), rect(c, 1, 1, 30, 30, (196, 146, 98))
    for y in range(4, 32, 6):
        for x in range(4, 32, 6):
            p(c, x, y, (150, 100, 66))
    for k, t in enumerate((115, 116, 127, 129)):
        paste(c, town(t), (k % 2) * 16, (k // 2) * 16)
    return outline(c, OUTL)


def fridge():
    c = new(16, 32)
    rect(c, 1, 0, 14, 32, (236, 240, 246)), rect(c, 2, 2, 12, 26, (150, 200, 230))
    for r, y in enumerate((9, 18, 27)):
        rect(c, 2, y, 12, 1, (200, 210, 224))
        for k in range(4):
            col = [(230, 70, 60), (90, 190, 110), (250, 210, 70), (70, 140, 220)][(k + r) % 4]
            rect(c, 3 + k * 3, y - 6, 2, 6, col)
    rect(c, 1, 29, 14, 3, (190, 196, 210)), rect(c, 3, 30, 4, 1, (230, 70, 60))
    return outline(c, OUTL)


def window_in():
    c = new()
    rect(c, 2, 2, 12, 11, WOOD_F), rect(c, 3, 3, 10, 9, GLASS_T), rect(c, 3, 8, 10, 4, GLASS_B)
    rect(c, 8, 3, 1, 9, WOOD_F), rect(c, 3, 7, 10, 1, WOOD_F)
    rect(c, 1, 1, 3, 13, (220, 80, 80)), rect(c, 12, 1, 3, 13, (220, 80, 80))     # curtains
    rect(c, 1, 13, 14, 1, WOOD_T)
    return outline(c, OUTL)


def wall_sign(icon):
    c = new()
    layer = new(16, 12)
    rect(layer, 2, 2, 12, 9, (250, 236, 200))
    icon(layer, 8, 6)
    paste(c, outline(layer, OUTL), 0, 2)
    return c


def pot():
    """Big pot of soto on the counter, with steam."""
    c = new()
    rect(c, 3, 7, 10, 7, (150, 156, 170)), rect(c, 2, 6, 12, 2, (190, 196, 210)), rect(c, 4, 7, 8, 1, (220, 160, 60))
    rect(c, 1, 9, 1, 2, (120, 126, 140)), rect(c, 14, 9, 1, 2, (120, 126, 140))
    c = outline(c, OUTL)
    for x, y in ((6, 4), (7, 3), (6, 2), (9, 4), (10, 3), (9, 1)):
        p(c, x, y, (240, 240, 248))
    return c


def plant():
    c = new()
    rect(c, 5, 10, 6, 5, (196, 104, 64)), rect(c, 4, 10, 8, 1, (220, 130, 80))
    for cx, cy, r in ((8, 6, 3.2), (5, 7, 2.4), (11, 7, 2.4), (8, 3, 2.2)):
        disc(c, cx, cy, r, (80, 170, 80))
    for x, y in ((7, 5), (5, 6), (10, 6), (8, 2)):
        p(c, x, y, (130, 210, 110))
    return outline(c, OUTL)


def interior_pix():
    out = [("FLOOR_WOOD", floor_wood()), ("FLOOR_TILE", floor_tile()), ("FLOOR_STONE", floor_stone())]
    for n, col in WALLS.items():
        up, lo = wall_pair(col)
        out += [(f"WALL_{n}_UP", up), (f"WALL_{n}_LO", lo)]
    out += [("COUNTER_L", counter("L")), ("COUNTER_M", counter("M")), ("COUNTER_R", counter("R")),
            ("REGISTER", register()), ("DOORMAT", doormat()), ("POT", pot()), ("PLANT", plant()),
            ("TABLE", dungeon(72)), ("STOOL", dungeon(73)), ("ANVIL", dungeon(74)), ("SACK", town(107)),
            ("CRATE", urban(300)), ("CABINET", dungeon(75)),
            ("SHELF_SEEDS", shelf("SEEDS")), ("SHELF_JAMU", shelf("JAMU")), ("SHELF_FOOD", shelf("FOOD")),
            ("SHELF_GOODS", shelf("GOODS")), ("TOOL_RACK", tool_rack()), ("FRIDGE", fridge()),
            ("WINDOW_IN", window_in()), ("SIGN_CROSS", wall_sign(sign_cross)), ("SIGN_BOWL", wall_sign(sign_bowl)),
            ("SIGN_SPROUT", wall_sign(sign_sprout)), ("SIGN_TOOLS", wall_sign(sign_tools))]
    return out


# ---------------------------------------------------------------- food and drink icons

def food_icon(kind):
    c = new()
    if kind == "TEH":           # glass of sweet iced tea
        rect(c, 4, 3, 8, 11, (200, 230, 250)), rect(c, 5, 6, 6, 7, (200, 110, 40)), rect(c, 5, 6, 6, 1, (230, 150, 70))
        rect(c, 6, 7, 2, 2, (240, 250, 255)), rect(c, 9, 1, 1, 6, (240, 80, 80))
    elif kind == "NASI":        # plate of nasi pecel
        ellipse(c, 8, 10, 7, 4, (240, 240, 236)), ellipse(c, 8, 9, 4, 2.6, (252, 252, 250))
        p(c, 4, 10, (90, 170, 70)), p(c, 5, 11, (90, 170, 70)), p(c, 11, 10, (200, 120, 50)), p(c, 12, 11, (150, 80, 40))
        rect(c, 6, 11, 4, 1, (160, 90, 40))
    elif kind == "SOTO":        # bowl of soto ayam
        ellipse(c, 8, 9, 7, 3, (250, 210, 90)), rect(c, 2, 9, 13, 3, (230, 80, 60)), ellipse(c, 8, 12, 5, 2.5, (230, 80, 60))
        p(c, 6, 8, (90, 170, 70)), p(c, 10, 9, (250, 250, 240))
        for x, y in ((6, 4), (7, 3), (9, 5), (10, 4)):
            p(c, x, y, (230, 230, 240))
    elif kind == "ROTI":
        ellipse(c, 8, 9, 7, 4.5, (220, 150, 70)), ellipse(c, 8, 8, 6, 3, (240, 180, 100))
        for x in (5, 8, 11):
            rect(c, x, 7, 1, 2, (190, 120, 50))
    elif kind == "KOPI":
        rect(c, 3, 5, 9, 9, (250, 250, 246)), rect(c, 4, 6, 7, 2, (150, 90, 50)), rect(c, 12, 7, 2, 4, (250, 250, 246))
        for x, y in ((6, 3), (7, 2), (9, 3)):
            p(c, x, y, (220, 220, 230))
    elif kind == "JAMU":        # turmeric jamu in a bottle
        rect(c, 6, 1, 4, 3, (160, 110, 70)), rect(c, 5, 4, 6, 10, (250, 190, 40)), rect(c, 6, 6, 2, 5, (255, 230, 120))
        rect(c, 5, 8, 6, 3, (250, 246, 230)), p(c, 7, 9, (60, 140, 60)), p(c, 8, 9, (60, 140, 60))
    else:                       # JAMU_SUPER: beras kencur, a bigger bottle
        rect(c, 6, 0, 4, 2, (160, 110, 70)), rect(c, 4, 2, 8, 13, (240, 226, 190)), rect(c, 5, 4, 2, 8, (255, 250, 230))
        rect(c, 4, 7, 8, 4, (90, 160, 80)), p(c, 7, 8, (250, 220, 90)), p(c, 8, 9, (250, 220, 90))
    return outline(c, OUTL)


def icon_stamina():
    c = new()
    pts = [(9, 1), (8, 2), (7, 3), (6, 4), (5, 5), (4, 6), (4, 7), (5, 7), (6, 7), (7, 7), (8, 7), (7, 8), (6, 9),
           (5, 10), (4, 11), (3, 12), (3, 13)]
    for x, y in pts:
        p(c, x, y, (255, 214, 70))
    rect(c, 7, 2, 3, 1, (255, 214, 70)), rect(c, 6, 3, 3, 1, (255, 214, 70)), rect(c, 5, 4, 3, 2, (255, 214, 70))
    rect(c, 9, 7, 2, 1, (255, 214, 70)), rect(c, 8, 8, 2, 1, (255, 214, 70)), rect(c, 7, 9, 2, 1, (255, 214, 70))
    rect(c, 5, 6, 6, 2, (255, 214, 70)), rect(c, 6, 10, 2, 1, (255, 214, 70)), rect(c, 4, 12, 2, 1, (255, 214, 70))
    p(c, 6, 4, (255, 246, 190)), p(c, 7, 3, (255, 246, 190))
    return outline(c, OUTL)


FOODS = ["TEH", "NASI", "SOTO", "ROTI", "KOPI", "JAMU", "JAMU_SUPER"]


# ---------------------------------------------------------------- output

def bag_icon():
    """16x16 cloth bag with a strap: opens the tools."""
    c = new()
    rect(c, 3, 6, 10, 8, (189, 108, 74)), rect(c, 2, 8, 12, 5, (189, 108, 74))
    rect(c, 3, 13, 10, 1, (118, 59, 54)), rect(c, 4, 7, 2, 4, (234, 165, 108))
    rect(c, 5, 4, 6, 2, (118, 59, 54)), rect(c, 6, 1, 4, 1, (118, 59, 54))
    p(c, 5, 2, (118, 59, 54)), p(c, 10, 2, (118, 59, 54)), p(c, 5, 3, (118, 59, 54)), p(c, 10, 3, (118, 59, 54))
    rect(c, 7, 9, 2, 2, (253, 190, 83))
    return outline(c, OUTL)


def crop_style(c):
    return outline(c, OUTL)


BUILDINGS = kenney_buildings() + kenney_town_buildings()
PIX = [
    ("FIELD", field()), ("TILLED", tilled(TILL, TILL_D, TILL_L)), ("TILLED_WET", tilled(WET, WET_D, WET_L)),
    ("STALL", kenney_style(stall())), ("BIN", kenney_style(shipping_bin())),
    ("MAILBOX", kenney_style(mailbox(False))), ("MAILBOX_FLAG", kenney_style(mailbox(True))),
    ("SEEDS", seeds()), ("SPROUT", sprout()),
    ("CHILI2", crop_style(chili(2))), ("CHILI3", crop_style(chili(3))), ("CORN2", crop_style(corn(2))),
    ("CORN3", crop_style(corn(3))), ("TOMATO2", crop_style(tomato(2))), ("TOMATO3", crop_style(tomato(3))),
    ("MELON2", crop_style(melon(2))), ("MELON3", crop_style(melon(3))),
] + kenney_pix() + kenney_town_pix() + [(n, c) for n, c, _ in BUILDINGS] + interior_pix()
PIX += [(f"PORTRAIT_{n}", c) for n, c in portraits()]
PIX_WINDOWS = {n: w for n, _, w in BUILDINGS}
LOOKS = [n for n, _, _ in PEOPLE] + [n for n, _ in STILL_PEOPLE]

IMG = [
    ("PLAYER_DOWN0", player(FRONT, LEGS_A)), ("PLAYER_DOWN1", player(FRONT, LEGS_B)),
    ("PLAYER_UP0", player(BACK, LEGS_A)), ("PLAYER_UP1", player(BACK, LEGS_B)),
    ("PLAYER_RIGHT0", player(SIDE, SIDE_A)), ("PLAYER_RIGHT1", player(SIDE, SIDE_B)),
    ("PLAYER_LEFT0", mirror(player(SIDE, SIDE_A))), ("PLAYER_LEFT1", mirror(player(SIDE, SIDE_B))),
    ("HOE", icon_hoe(False)), ("HOE_GOLD", icon_hoe(True)), ("CAN", icon_can(False)), ("CAN_GOLD", icon_can(True)),
    ("BASKET", icon_basket()), ("SHOP", icon_shop()), ("COIN", icon_coin()), ("MAIL", icon_mail()),
    ("CHILI", produce("chili")), ("CORN", produce("corn")), ("TOMATO", produce("tomato")), ("MELON", produce("melon")),
    ("SEED_CHILI", seed_bag("chili")), ("SEED_CORN", seed_bag("corn")), ("SEED_TOMATO", seed_bag("tomato")),
    ("SEED_MELON", seed_bag("melon")), ("BAG", bag_icon()), ("HAND", battle(196)),
    ("STAMINA", icon_stamina()),
] + [(f"FOOD_{n}", food_icon(n)) for n in FOODS]
IMG = [(n, kenney_style(c)) for n, c in IMG]
APP_ICON_SCALE = 3


def rgb565(col):
    r, g, b = col[:3]
    v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
    return KEY - 1 if v == KEY else v       # never produce the transparent key by accident


def write_c():
    h = ["/*", " * Farm game pixel art, generated by tools/make_farm_art.py - do not edit.", " */",
         "#pragma once", "", "#include <stdint.h>", '#include "lvgl.h"', "",
         f"#define FARM_KEY 0x{KEY:04X}      // transparent pixel in farm_pix", "",
         "typedef struct {", "    uint8_t w;", "    uint8_t h;", "    const uint16_t *px;    // RGB565, w*h",
         "    int8_t win[4];         // buildings: centres of up to two windows (x, y at 1x), -1 = none",
         "} farm_pix_t;",
         "", "typedef enum {"]
    h += [f"    FARM_PIX_{n}," for n, _ in PIX] + ["    FARM_PIX_COUNT,", "} farm_pix_id_t;", "", "typedef enum {"]
    h += [f"    FARM_IMG_{n}," for n, _ in IMG] + ["    FARM_IMG_APP_ICON,", "    FARM_IMG_COUNT,", "} farm_img_id_t;", "",
          "// People: first picture of each look; walking looks have 9 (down, up, left x idle, step, step)",
          "typedef enum {"] + [f"    FARM_LOOK_{n}," for n in LOOKS] + ["    FARM_LOOK_COUNT,", "} farm_look_t;", "",
          "typedef struct {", "    uint16_t first;     // farm_pix_id_t", "    uint8_t walks;      // 1 = 9 walking frames, 0 = one picture", "} farm_look_info_t;", "",
          "// Animals: FARM_PIX_ANIMAL_<NAME>_0 / _1 (facing left, two frames)",
          "typedef enum {"] + [f"    FARM_ANIMAL_{n}," for n, _ in ANIMALS] + ["    FARM_ANIMAL_COUNT,", "} farm_animal_t;", "",
          "extern const farm_look_info_t farm_looks[FARM_LOOK_COUNT];",
          "extern const farm_pix_id_t farm_animal_pix[FARM_ANIMAL_COUNT];",
          "extern const farm_pix_t farm_pix[FARM_PIX_COUNT];",
          "extern const lv_image_dsc_t farm_img[FARM_IMG_COUNT];     // ARGB8888, 2x (app icon: 3x)", ""]
    c = ["/*", " * Farm game pixel art, generated by tools/make_farm_art.py - do not edit.", " */",
         '#include "farm_art.h"', ""]
    for name, pic in PIX:
        w, hh = size(pic)
        vals = [KEY if px is None else rgb565(px) for row in pic for px in row]
        c.append(f"static const uint16_t pix_{name.lower()}[{w * hh}] = {{")
        for i in range(0, len(vals), 16):
            c.append("    " + ", ".join(f"0x{v:04X}" for v in vals[i:i + 16]) + ",")
        c.append("};")
    c.append("")
    c.append("const farm_look_info_t farm_looks[FARM_LOOK_COUNT] = {")
    walkers = [n for n, _, _ in PEOPLE]
    for n in LOOKS:
        c.append(f"    [FARM_LOOK_{n}] = {{ FARM_PIX_PERSON_{n}_0, {1 if n in walkers else 0} }},")
    c.append("};")
    c.append("")
    c.append("const farm_pix_id_t farm_animal_pix[FARM_ANIMAL_COUNT] = {")
    for n, _ in ANIMALS:
        c.append(f"    [FARM_ANIMAL_{n}] = FARM_PIX_ANIMAL_{n}_0,")
    c.append("};")
    c.append("")
    c.append("const farm_pix_t farm_pix[FARM_PIX_COUNT] = {")
    for name, pic in PIX:
        w, hh = size(pic)
        assert w < 256 and hh < 256, name
        wins = (list(sum(PIX_WINDOWS.get(name, []), ())) + [-1] * 4)[:4]
        c.append(f"    [FARM_PIX_{name}] = {{ {w}, {hh}, pix_{name.lower()}, {{ {', '.join(map(str, wins))} }} }},")
    c.append("};")
    c.append("")
    imgs = [(n, scale(pic, 2)) for n, pic in IMG] + [("APP_ICON", scale(app_icon(), APP_ICON_SCALE))]
    for name, pic in imgs:
        w, hh = size(pic)
        data = []
        for row in pic:
            for px in row:
                data += [0, 0, 0, 0] if px is None else [px[2], px[1], px[0], 255]
        c.append(f"static const uint8_t img_{name.lower()}[{len(data)}] = {{")
        for i in range(0, len(data), 32):
            c.append("    " + ",".join(f"0x{v:02X}" for v in data[i:i + 32]) + ",")
        c.append("};")
    c.append("")
    c.append("#define IMG(name, w_, h_) { .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888, \\")
    c.append("    .w = (w_), .h = (h_), .stride = (w_) * 4 }, .data_size = sizeof(name), .data = name }")
    c.append("")
    c.append("const lv_image_dsc_t farm_img[FARM_IMG_COUNT] = {")
    for name, pic in imgs:
        w, hh = size(pic)
        c.append(f"    [FARM_IMG_{name}] = IMG(img_{name.lower()}, {w}, {hh}),")
    c.append("};")
    os.makedirs(OUT_DIR, exist_ok=True)
    with open(os.path.join(OUT_DIR, "farm_art.h"), "w", newline="\n") as f:
        f.write("\n".join(h) + "\n")
    with open(os.path.join(OUT_DIR, "farm_art.c"), "w", newline="\n") as f:
        f.write("\n".join(c) + "\n")
    return imgs


def write_preview(imgs):
    try:
        from PIL import Image
    except ImportError:
        print("Pillow not installed: no preview")
        return
    cell = 112
    originals = PIX + IMG + [("APP_ICON", app_icon())]
    items = [(n, scale(pic, max(1, min(4, (cell - 8) // size(pic)[0])))) for n, pic in originals]
    cols = 10
    rows = (len(items) + cols - 1) // cols
    im = Image.new("RGB", (cols * cell, rows * cell), (40, 40, 48))
    for i, (_, pic) in enumerate(items):
        w, hh = size(pic)
        ox, oy = (i % cols) * cell + (cell - w) // 2, (i // cols) * cell + (cell - hh) // 2
        for y in range(hh):
            for x in range(w):
                if pic[y][x] is not None:
                    im.putpixel((ox + x, oy + y), pic[y][x][:3])
    path = os.path.join(ROOT, "tools", "farm_art_preview.png")
    im.save(path)
    print("preview:", path)


if __name__ == "__main__":
    imgs = write_c()
    write_preview(imgs)
    print("written:", OUT_DIR)
