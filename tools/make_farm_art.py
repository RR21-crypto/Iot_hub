"""Draw the pixel art of the farm game (Tani Santuy) and write it as C arrays.

Usage: python make_farm_art.py   (needs Pillow only for the preview picture)
Writes main/apps/games/farm/farm_art.c/.h and tools/farm_art_preview.png.

Two kinds of pictures:
  pix  16x16 (or bigger) RGB565 at 1x, transparent pixels = FARM_KEY (magenta). The game copies
       them 2x enlarged into its background canvas (ground, buildings, crops).
  img  LVGL images, ARGB8888, already 2x enlarged (player, icons). Shown as lv_image objects.
Everything is original art drawn here with code.
"""
import os
import random
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "main", "apps", "games", "farm")
KEY = 0xF81F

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


# ---------------------------------------------------------------- output

PIX = [
    ("GRASS0", grass(1)), ("GRASS1", grass(2)), ("GRASS2", grass(3)), ("PATH", path()),
    ("FIELD", field()), ("TILLED", tilled(TILL, TILL_D, TILL_L)), ("TILLED_WET", tilled(WET, WET_D, WET_L)),
    ("WATER0", water(5)), ("WATER1", water(6)),
    ("TREE", tree()), ("HOUSE", house()), ("STALL", stall()), ("BIN", shipping_bin()),
    ("MAILBOX", mailbox(False)), ("MAILBOX_FLAG", mailbox(True)), ("ROCK", rock()),
    ("FLOWERS0", flowers(21)), ("FLOWERS1", flowers(22)),
    ("SEEDS", seeds()), ("SPROUT", sprout()),
    ("CHILI2", chili(2)), ("CHILI3", chili(3)), ("CORN2", corn(2)), ("CORN3", corn(3)),
    ("TOMATO2", tomato(2)), ("TOMATO3", tomato(3)), ("MELON2", melon(2)), ("MELON3", melon(3)),
]

IMG = [
    ("PLAYER_DOWN0", player(FRONT, LEGS_A)), ("PLAYER_DOWN1", player(FRONT, LEGS_B)),
    ("PLAYER_UP0", player(BACK, LEGS_A)), ("PLAYER_UP1", player(BACK, LEGS_B)),
    ("PLAYER_RIGHT0", player(SIDE, SIDE_A)), ("PLAYER_RIGHT1", player(SIDE, SIDE_B)),
    ("PLAYER_LEFT0", mirror(player(SIDE, SIDE_A))), ("PLAYER_LEFT1", mirror(player(SIDE, SIDE_B))),
    ("HOE", icon_hoe(False)), ("HOE_GOLD", icon_hoe(True)), ("CAN", icon_can(False)), ("CAN_GOLD", icon_can(True)),
    ("BASKET", icon_basket()), ("SHOP", icon_shop()), ("COIN", icon_coin()), ("MAIL", icon_mail()),
    ("CHILI", produce("chili")), ("CORN", produce("corn")), ("TOMATO", produce("tomato")), ("MELON", produce("melon")),
    ("SEED_CHILI", seed_bag("chili")), ("SEED_CORN", seed_bag("corn")), ("SEED_TOMATO", seed_bag("tomato")),
    ("SEED_MELON", seed_bag("melon")),
]
APP_ICON_SCALE = 3


def rgb565(col):
    r, g, b = col[:3]
    v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
    return KEY - 1 if v == KEY else v       # never produce the transparent key by accident


def write_c():
    h = ["/*", " * Farm game pixel art, generated by tools/make_farm_art.py - do not edit.", " */",
         "#pragma once", "", "#include <stdint.h>", '#include "lvgl.h"', "",
         f"#define FARM_KEY 0x{KEY:04X}      // transparent pixel in farm_pix", "",
         "typedef struct {", "    uint8_t w;", "    uint8_t h;", "    const uint16_t *px;    // RGB565, w*h", "} farm_pix_t;",
         "", "typedef enum {"]
    h += [f"    FARM_PIX_{n}," for n, _ in PIX] + ["    FARM_PIX_COUNT,", "} farm_pix_id_t;", "", "typedef enum {"]
    h += [f"    FARM_IMG_{n}," for n, _ in IMG] + ["    FARM_IMG_APP_ICON,", "    FARM_IMG_COUNT,", "} farm_img_id_t;", "",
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
    c.append("const farm_pix_t farm_pix[FARM_PIX_COUNT] = {")
    for name, pic in PIX:
        w, hh = size(pic)
        c.append(f"    [FARM_PIX_{name}] = {{ {w}, {hh}, pix_{name.lower()} }},")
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
